#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Tracks main-loop liveness and provides a shared "pump" callback so long
// HTTPS/TLS work can keep LVGL + the web server alive.
void loopWatchBegin(uint32_t wdtSeconds = 90);
void loopWatchSetPump(void (*fn)());
void loopWatchPump();
void loopWatchTick(const char *phase);
void loopWatchFill(JsonObject out);
uint32_t loopWatchMaxGapMs();
uint32_t loopWatchStallCount();
