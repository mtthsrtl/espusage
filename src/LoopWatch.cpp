#include "LoopWatch.h"
#include <esp_task_wdt.h>
#include <string.h>

static void (*pumpFn)() = nullptr;
static uint32_t lastTickMs = 0;
static uint32_t maxGapMs = 0;
static uint32_t stallCount = 0;
static uint32_t tickCount = 0;
static uint32_t phaseSinceMs = 0;
static char phase[40] = "boot";
static bool wdtEnabled = false;

void loopWatchBegin(uint32_t wdtSeconds) {
  lastTickMs = millis();
  phaseSinceMs = lastTickMs;
  strncpy(phase, "boot", sizeof(phase) - 1);
  if (wdtSeconds < 20) wdtSeconds = 20;
  // Panic-reboot if the Arduino loop task stops feeding the watchdog.
  // Re-init is safe if Arduino already installed a longer loop WDT.
  esp_task_wdt_init(wdtSeconds, true);
  esp_task_wdt_add(NULL);
  wdtEnabled = true;
  Serial.printf("[watch] Loop WDT enabled (%us)\n", (unsigned)wdtSeconds);
}

void loopWatchSetPump(void (*fn)()) { pumpFn = fn; }

void loopWatchPump() {
  if (pumpFn) pumpFn();
  else {
    yield();
    delay(1);
    yield();
  }
  if (wdtEnabled) esp_task_wdt_reset();
}

void loopWatchTick(const char *nextPhase) {
  uint32_t now = millis();
  if (lastTickMs) {
    uint32_t gap = now - lastTickMs;
    if (gap > maxGapMs) maxGapMs = gap;
    // Anything over 5s without a tick is a soft stall (UI may look frozen).
    if (gap >= 5000UL) {
      stallCount++;
      Serial.printf("[watch] Soft stall %ums during '%s'\n", (unsigned)gap, phase);
    }
  }
  lastTickMs = now;
  tickCount++;
  if (nextPhase && nextPhase[0]) {
    strncpy(phase, nextPhase, sizeof(phase) - 1);
    phase[sizeof(phase) - 1] = 0;
    phaseSinceMs = now;
  }
  if (wdtEnabled) esp_task_wdt_reset();
}

void loopWatchFill(JsonObject out) {
  uint32_t now = millis();
  out["loop_age_ms"] = lastTickMs ? (now - lastTickMs) : 0;
  out["loop_max_gap_ms"] = maxGapMs;
  out["loop_stalls"] = stallCount;
  out["loop_ticks"] = tickCount;
  out["loop_phase"] = phase;
  out["loop_phase_age_ms"] = phaseSinceMs ? (now - phaseSinceMs) : 0;
  out["wdt"] = wdtEnabled;
}

uint32_t loopWatchMaxGapMs() { return maxGapMs; }
uint32_t loopWatchStallCount() { return stallCount; }
