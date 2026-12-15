#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <time.h>
#include "AppConfig.h"
#include "Display.h"
#include "BuildInfo.h"
#include "WebPortal.h"
#include "HaSensors.h"
#include "HaMqtt.h"
#include "providers/CodexProvider.h"
#include "providers/CursorProvider.h"
#include "providers/ClaudeProvider.h"
#include "providers/BambuProvider.h"
#include "providers/ShellyProvider.h"
#include "providers/ShellyPowerProvider.h"
#include "providers/HttpJson.h"
#include "LoopWatch.h"
#include "UsageCache.h"
#include "providers/HaUsage.h"

// HTTPS + ArduinoJson need more than the default 8 KB loop stack; overflows
// were rebooting the panel every refresh cycle (~2 minutes).
// HTTPS + LVGL + MQTT on one task need headroom; 24 KB still panic'd when
// displayLoop ran re-entrantly from the TLS pump.
size_t getArduinoLoopTaskStackSize() { return 32768; }

static AppConfig config; static CodexProvider codex; static CursorProvider cursor; static ClaudeProvider claude; static BambuClient bambu; static ShellyClient shelly; static ShellyPowerClient power;
static UsageSnapshot cs,us,ls; static uint32_t lastPrintUiMs=0; static bool usageRefreshRequested=false;
static volatile bool mqttUsageDirty = false;
static bool cursorFetchInclude30m = true;
static uint32_t lastCursorFetchMs = 0, lastCodexFetchMs = 0, lastClaudeFetchMs = 0;
static uint32_t cursorFailBackoffUntilMs = 0, codexFailBackoffUntilMs = 0, claudeFailBackoffUntilMs = 0;
static uint8_t usageFetchRoundRobin = 0;
static constexpr uint16_t kMinRefreshSeconds = 5;
static constexpr uint32_t kProviderFailBackoffMs = 180000UL;

static bool isTransportFailStatus(const String &status) {
  return status.indexOf("transport") >= 0 || status.indexOf("refused") >= 0 ||
         status.indexOf("cooldown") >= 0;
}

static void noteProviderTransportResult(const String &status, uint32_t &backoffUntilMs) {
  // Per-provider only — never trip the global cool-down (that would stall the others).
  if (isTransportFailStatus(status)) {
    backoffUntilMs = millis() + kProviderFailBackoffMs;
  } else if (status.indexOf("online") >= 0 || status.indexOf("ok") >= 0) {
    backoffUntilMs = 0;
  }
}

static bool isRateLimitStatus(const String &status) {
  return status.indexOf("429") >= 0 || status.indexOf("rate limited") >= 0 ||
         (status.indexOf("cooldown") >= 0 && status.indexOf("deferred") < 0);
}

static bool isDeferredStatus(const String &status) {
  return status == "deferred" || status.startsWith("deferred");
}

static void keepLastSnapshot(UsageSnapshot &cached, const String &failStatus) {
  // Rate-limit is intentional wait — don't label it as generic "stale" error.
  cached.status = isRateLimitStatus(failStatus) ? ("429: " + failStatus) : ("stale: " + failStatus);
}
static uint8_t forcedUsageMask = 0; // bit0 cursor, bit1 codex, bit2 claude
static bool servicesReady = false;
static esp_reset_reason_t bootResetReason = ESP_RST_UNKNOWN;

static const char *resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    default: return "unknown";
  }
}
static volatile uint8_t lastDisconnectReason=0;
static volatile bool wifiLostEvent=false;
static bool wifiEverConnected=false;
static bool wifiWasConnected=false;
static uint32_t wifiNextReconnectMs=0;
static uint32_t wifiReconnectBackoffMs=2000;
static uint8_t wifiReconnectFailures=0;
static uint32_t wifiLastStatusLogMs=0;
static uint32_t wifiLastLivenessMs=0;
static uint8_t wifiLivenessFails=0;
static uint32_t wifiStableSinceMs=0;
static uint32_t wifiLostSinceMs=0;
static String startupNetworkText="STARTING"; static bool startupNetworkConnected=false;

// Heavy TLS (Bambu/Shelly) must not run while STA is down or freshly up —
// that was starving WiFi reconnect and leaving WIFI LOST for hours.
static bool wifiReadyForHeavyIo(){
  if(WiFi.status()!=WL_CONNECTED || WiFi.localIP()[0]==0) return false;
  if(!wifiStableSinceMs) return false;
  return (millis()-wifiStableSinceMs)>=8000UL;
}
static constexpr const char *DISPLAY_TIMEZONE = "CET-1CEST,M3.5.0/2,M10.5.0/3";
static bool displayScheduledOff = false, displayClockWarningLogged = false;
static uint32_t displayWakeUntilMs = 0;
static uint32_t nextAutomaticRebootMs = 0;

struct CodexPaceBucket { uint32_t slot = 0; float delta = 0; bool valid = false; };
static CodexPaceBucket codexPace[6], claudePace[6];
static bool codexLastValid = false, claudeLastValid = false;
static float codexLastWeekly = -1, claudeLastWeekly = -1;
static uint16_t codexSampleCount = 0, claudeSampleCount = 0;

static void ensureCleanPeripheralBoot() {
  bootResetReason = esp_reset_reason();
  Serial.printf("[boot] Reset reason: %d (%s)\n", (int)bootResetReason, resetReasonName(bootResetReason));
  if (bootResetReason != ESP_RST_SW) return;

  // After an OTA/configuration ESP.restart(), the S3 RGB/touch peripherals can
  // retain an unusable state. A short deep sleep produces the required hardware reset;
  // the following boot reports ESP_RST_DEEPSLEEP and continues normally.
  Serial.println("[boot] Software reset detected; forcing clean peripheral reset");
  Serial.flush();
  delay(20);
  esp_sleep_enable_timer_wakeup(100000ULL);
  esp_deep_sleep_start();
}

static void requestUsageRefresh() {
  usageRefreshRequested = true;
  Serial.println("[usage][webhook] Immediate refresh requested");
}

static void paintUsageFromCache() {
  bool rotateSecondary = config.codex.enabled && config.codex.token.length() > 0 &&
                         config.claude.enabled && config.claude.token.length() > 0;
  displayUpdate(cs, us, ls, rotateSecondary, config.warningPercent, config.criticalPercent, config.refreshSeconds);
  webUpdateUsage(cs, us, ls);
}

static void applyPowerToStatus(BambuStatus &status) {
  ShellyPowerStatus pw = power.snapshot();
  status.printerPowerW = pw.printer.ok ? pw.printer.watts : -1;
  status.dryerPowerW = pw.dryer.ok ? pw.dryer.watts : -1;
}

static void paintPrintFromCache() {
  BambuStatus status = bambu.snapshot();
  ShellyStatus ams = shelly.snapshot();
  status.amsOk = ams.ok;
  status.amsHumidity = ams.humidity;
  status.amsTemperatureC = ams.temperatureC;
  status.amsStatus = ams.status;
  applyPowerToStatus(status);
  displayUpdatePrint(status);
  webUpdatePrint(status);
}

static void handleBambuSessionApplied() {
  bambu.configure(config.bambu);
  Serial.printf("[bambu][session] Applied cloud session user=%s serial=%s token=%s\n",
                config.bambu.userId.c_str(), config.bambu.serial.c_str(),
                config.bambu.cloudToken.length() ? "stored" : "missing");
  bambu.setActive(config.bambu.enabled);
  shelly.configure(config.shelly);
  shelly.setActive(config.shelly.enabled);
  power.configure(config.power, config.shelly);
  power.setActive(config.power.enabled);
  paintPrintFromCache();
}

static void handleShellySessionApplied() {
  shelly.configure(config.shelly);
  Serial.printf("[shelly][session] Applied AMS sensor id=%s server=%s key=%s\n",
                config.shelly.deviceId.c_str(), config.shelly.server.c_str(),
                config.shelly.authKey.length() ? "stored" : "missing");
  shelly.setActive(config.shelly.enabled);
  if (config.shelly.enabled) shelly.refreshNow(config.verifyTls);
  webUpdateShelly(shelly.snapshot());
  power.configure(config.power, config.shelly);
  power.setActive(config.power.enabled);
  paintPrintFromCache();
}

static bool handleShellyRefresh() {
  bool ok = shelly.refreshNow(config.verifyTls);
  ShellyStatus ams = shelly.snapshot();
  webUpdateShelly(ams);
  if (displayGetScreen() == DisplayScreen::Print) {
    BambuStatus status = bambu.snapshot();
    status.amsOk = ams.ok; status.amsHumidity = ams.humidity; status.amsTemperatureC = ams.temperatureC; status.amsStatus = ams.status;
    applyPowerToStatus(status);
    displayUpdatePrint(status);
    webUpdatePrint(status);
  }
  return ok;
}

static bool handleViewChange(const char *screen) {
  DisplayScreen current = displayGetScreen();
  DisplayScreen target = current;
  String name = screen ? screen : "";
  name.toLowerCase();
  if (name == "toggle") target = current == DisplayScreen::Print ? DisplayScreen::Usage : DisplayScreen::Print;
  else if (name == "print") target = DisplayScreen::Print;
  else if (name == "usage") target = DisplayScreen::Usage;
  else return false;
  if (target == current) {
    if (target == DisplayScreen::Print) paintPrintFromCache();
    else paintUsageFromCache();
    return true;
  }

  if (target == DisplayScreen::Print) {
    if (!config.bambu.enabled) {
      Serial.println("[display][view] Print screen disabled in config");
      return false;
    }
    // Keep MQTT/Shelly warm in background; just show the latest cached snapshot.
    bambu.setActive(true);
    shelly.setActive(config.shelly.enabled);
    power.setActive(config.power.enabled);
    if (!displaySetScreen(DisplayScreen::Print)) return false;
    paintPrintFromCache();
    return true;
  }

  if (!displaySetScreen(DisplayScreen::Usage)) return false;
  paintUsageFromCache();
  return true;
}

static void updateAutomaticReboot() {
  if (!config.automaticRebootEnabled) { nextAutomaticRebootMs = 0; return; }
  uint32_t intervalMs = (uint32_t)config.automaticRebootHours * 3600000UL;
  if (!nextAutomaticRebootMs) {
    nextAutomaticRebootMs = millis() + intervalMs;
    Serial.printf("[system][timer] Automatic reboot scheduled every %u hour(s)\n", config.automaticRebootHours);
    return;
  }
  if ((int32_t)(millis() - nextAutomaticRebootMs) < 0) return;
  Serial.println("[system][timer] Automatic reboot interval reached");
  Serial.flush();
  delay(50);
  ESP.restart();
}

static void clearCodexPace() {
  for (CodexPaceBucket &bucket : codexPace) bucket = CodexPaceBucket();
}
static void clearClaudePace() {
  for (CodexPaceBucket &bucket : claudePace) bucket = CodexPaceBucket();
}

static bool isDisplayOffWindow(uint16_t minuteOfDay) {
  uint16_t from = config.displayOffFromMinutes, until = config.displayOffUntilMinutes;
  if (!config.displayOffEnabled || from == until) return false;
  return from < until ? minuteOfDay >= from && minuteOfDay < until
                      : minuteOfDay >= from || minuteOfDay < until;
}

static void updateDisplayPower() {
  bool touched = displayConsumeTouchActivity();
  if (!config.displayOffEnabled || config.displayOffFromMinutes == config.displayOffUntilMinutes) {
    displayWakeUntilMs = 0;
    if (displayScheduledOff) {
      displayScheduledOff = false;
      displaySetBrightness(config.brightness);
      Serial.println("[display][schedule] Schedule inactive; backlight on");
    }
    return;
  }

  time_t epoch = time(nullptr);
  if (epoch < 1700000000) {
    if (!displayClockWarningLogged) {
      displayClockWarningLogged = true;
      Serial.println("[display][schedule] Waiting for NTP time; backlight remains on");
    }
    return;
  }
  displayClockWarningLogged = false;
  setenv("TZ", DISPLAY_TIMEZONE, 1);
  tzset();
  struct tm localTime {};
  localtime_r(&epoch, &localTime);
  bool inOffWindow = isDisplayOffWindow(localTime.tm_hour * 60 + localTime.tm_min);
  uint32_t nowMs = millis();
  if (touched && inOffWindow) {
    displayWakeUntilMs = nowMs + 60000UL;
    Serial.println("[display][schedule] Touch wake: backlight on for 60 seconds");
  }
  bool wakeActive = displayWakeUntilMs != 0 && (int32_t)(displayWakeUntilMs - nowMs) > 0;
  if (!wakeActive) displayWakeUntilMs = 0;
  bool shouldBeOff = inOffWindow && !wakeActive;
  if (shouldBeOff != displayScheduledOff) {
    displayScheduledOff = shouldBeOff;
    displaySetBrightness(shouldBeOff ? 0 : config.brightness);
    Serial.printf("[display][schedule] %s at %02d:%02d (Europe/Berlin)\n",
                  shouldBeOff ? "Backlight off" : "Backlight on", localTime.tm_hour, localTime.tm_min);
  }
}

static void updateCodexPace(UsageSnapshot &snapshot) {
  RecentUsage30m &recent = snapshot.recent30m;
  time_t now = time(nullptr);
  if (now < 1700000000) { recent.status = "waiting for clock"; return; }
  float weekly = snapshot.secondary.usedPercent;
  if (weekly < 0) { recent.status = "weekly data missing"; return; }

  uint32_t slot = (uint32_t)now / 300U;
  CodexPaceBucket &current = codexPace[slot % 6];
  if (!current.valid || current.slot != slot) { current.slot = slot; current.delta = 0; current.valid = true; }
  bool resetDetected = codexLastValid && weekly + 0.05f < codexLastWeekly;
  if (resetDetected) {
    clearCodexPace();
    codexSampleCount = 1;
    CodexPaceBucket &resetBucket = codexPace[slot % 6];
    resetBucket.slot = slot; resetBucket.valid = true;
    Serial.printf("[usage][codex][30m] Weekly reset detected: %.1f -> %.1f\n", codexLastWeekly, weekly);
  } else {
    if (codexSampleCount < UINT16_MAX) codexSampleCount++;
    if (codexLastValid) {
      float delta = weekly - codexLastWeekly;
      if (delta > 0) codexPace[slot % 6].delta += delta;
    }
  }
  codexLastWeekly = weekly; codexLastValid = true;

  recent.available = true;
  uint8_t validCount = 0;
  uint32_t firstSlot = slot >= 5 ? slot - 5 : 0;
  for (uint8_t i = 0; i < 6; ++i) {
    uint32_t wanted = firstSlot + i;
    CodexPaceBucket &source = codexPace[wanted % 6];
    if (source.valid && source.slot == wanted) {
      recent.buckets[i].valid = true;
      recent.buckets[i].deltaPercent = source.delta;
      recent.deltaPercent += source.delta;
      validCount++;
    }
  }
  recent.samples = codexSampleCount;
  recent.ready = codexSampleCount >= 2;
  recent.status = resetDetected ? "reset detected; collecting baseline" : recent.ready
                    ? validCount == 6 ? "online" : "online; " + String(validCount) + "/6 buckets"
                    : "collecting baseline";
  Serial.printf("[usage][codex][30m] delta=%.2f pp, measurements=%u, buckets=%u/6, status=%s\n",
                recent.deltaPercent, recent.samples, validCount, recent.status.c_str());
}

static void updateClaudePace(UsageSnapshot &snapshot) {
  RecentUsage30m &recent = snapshot.recent30m;
  time_t now = time(nullptr);
  if (now < 1700000000) { recent.status = "waiting for clock"; return; }
  float weekly = snapshot.secondary.usedPercent;
  if (weekly < 0) { recent.status = "weekly data missing"; return; }

  uint32_t slot = (uint32_t)now / 300U;
  CodexPaceBucket &current = claudePace[slot % 6];
  if (!current.valid || current.slot != slot) { current.slot = slot; current.delta = 0; current.valid = true; }
  bool resetDetected = claudeLastValid && weekly + 0.05f < claudeLastWeekly;
  if (resetDetected) {
    clearClaudePace();
    claudeSampleCount = 1;
    CodexPaceBucket &resetBucket = claudePace[slot % 6];
    resetBucket.slot = slot; resetBucket.valid = true;
    Serial.printf("[usage][claude][30m] Weekly reset detected: %.1f -> %.1f\n", claudeLastWeekly, weekly);
  } else {
    if (claudeSampleCount < UINT16_MAX) claudeSampleCount++;
    if (claudeLastValid) {
      float delta = weekly - claudeLastWeekly;
      if (delta > 0) claudePace[slot % 6].delta += delta;
    }
  }
  claudeLastWeekly = weekly; claudeLastValid = true;

  recent.available = true;
  uint8_t validCount = 0;
  uint32_t firstSlot = slot >= 5 ? slot - 5 : 0;
  for (uint8_t i = 0; i < 6; ++i) {
    uint32_t wanted = firstSlot + i;
    CodexPaceBucket &source = claudePace[wanted % 6];
    if (source.valid && source.slot == wanted) {
      recent.buckets[i].valid = true;
      recent.buckets[i].deltaPercent = source.delta;
      recent.deltaPercent += source.delta;
      validCount++;
    }
  }
  recent.samples = claudeSampleCount;
  recent.ready = claudeSampleCount >= 2;
  recent.status = resetDetected ? "reset detected; collecting baseline" : recent.ready
                    ? validCount == 6 ? "online" : "online; " + String(validCount) + "/6 buckets"
                    : "collecting baseline";
  Serial.printf("[usage][claude][30m] delta=%.2f pp, measurements=%u, buckets=%u/6, status=%s\n",
                recent.deltaPercent, recent.samples, validCount, recent.status.c_str());
}

static void applyCodexCreditsFallback(UsageSnapshot &snapshot) {
  if (!config.codexCreditsFallback || snapshot.credits < 0) return;
  auto replaceExhaustedLimit = [&](UsageWindow &window) {
    if (window.usedPercent < 98.5f) return;
    String reset = window.resetText;
    window.label = "CREDITS";
    window.usedPercent = 0;
    window.elapsedPercent = -1;
    window.windowSeconds = 0;
    window.monetary = true;
    window.usedAmount = snapshot.credits;
    window.limitAmount = -1;
    window.currencySymbol = "";
    window.resetText = "balance";
    if (reset.length()) window.resetText += " - " + reset;
  };
  replaceExhaustedLimit(snapshot.primary);
  replaceExhaustedLimit(snapshot.secondary);
}

static void startRecoveryAp(const char *name){
  WiFi.disconnect(false,false);delay(150);WiFi.mode(WIFI_AP_STA);bool ok=WiFi.softAP(name);
  Serial.printf("[wifi][setup] AP '%s': %s\n",name,ok?"started":"FAILED");
  Serial.printf("[wifi][setup] Portal: http://%s/\n",WiFi.softAPIP().toString().c_str());
  startupNetworkText=String(name).indexOf("Setup")>=0?"SETUP 192.168.4.1":"RECOVERY 192.168.4.1";startupNetworkConnected=false;
}
static void onWifiConnected(){
  String ip=WiFi.localIP().toString();
  Serial.printf("[wifi][station] Connected. DHCP IP: %s, RSSI: %d dBm, channel: %d dns=%s\n",
                ip.c_str(),WiFi.RSSI(),WiFi.channel(),WiFi.dnsIP().toString().c_str());
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  MDNS.end();
  bool mdns=MDNS.begin(config.hostname);
  Serial.printf("[wifi] mDNS: http://%s.local/ (%s)\n",config.hostname.c_str(),mdns?"ready":"failed");
  configTime(0,0,"pool.ntp.org","time.cloudflare.com");
  setenv("TZ",DISPLAY_TIMEZONE,1);tzset();
  startupNetworkText=ip;startupNetworkConnected=true;
  wifiEverConnected=true;wifiWasConnected=true;wifiLostEvent=false;
  wifiReconnectBackoffMs=2000UL;wifiReconnectFailures=0;wifiNextReconnectMs=0;
  wifiLivenessFails=0;wifiLastLivenessMs=millis();
  wifiLostSinceMs=0;
  wifiStableSinceMs=millis();
  httpTransportClear();
  displaySetNetwork(ip,true);
  haMqttOnLinkUp();
}

static void maintainWifi(){
  if(!config.wifiProvisioned || !config.wifiSsid.length()) return;
  // Treat "associated but no DHCP" as down — common after roam/AP blips.
  const bool hasIp = WiFi.localIP()[0] != 0;
  const bool connected = WiFi.status()==WL_CONNECTED && hasIp;
  if(connected){
    if(!wifiWasConnected) onWifiConnected();
    else if(!wifiLastStatusLogMs || millis()-wifiLastStatusLogMs>=60000UL){
      wifiLastStatusLogMs=millis();
      Serial.printf("[wifi][station] OK ip=%s rssi=%d ch=%d\n",
                    WiFi.localIP().toString().c_str(),WiFi.RSSI(),WiFi.channel());
    }
    // Re-assert no modem sleep; some stacks re-enable it after roam/reconnect.
    static uint32_t lastSleepGuardMs=0;
    if(!lastSleepGuardMs || millis()-lastSleepGuardMs>=30000UL){
      lastSleepGuardMs=millis();
      WiFi.setSleep(false);
    }
    // Liveness: UniFi zombie STA — probe every 45s, need 3 fails (~2 min) before kick.
    if(config.mqtt.enabled && config.mqtt.host.length() &&
       (!wifiLastLivenessMs || millis()-wifiLastLivenessMs>=45000UL)){
      wifiLastLivenessMs=millis();
      bool alive=haMqttConnected();
      if(!alive){
        WiFiClient probe;
        probe.setTimeout(2);
        const uint16_t port=config.mqtt.port?config.mqtt.port:1883;
        alive=probe.connect(config.mqtt.host.c_str(),port);
        probe.stop();
      }
      if(alive){
        wifiLivenessFails=0;
      }else{
        wifiLivenessFails++;
        Serial.printf("[wifi][liveness] broker unreachable (fail=%u/3)\n",wifiLivenessFails);
        if(wifiLivenessFails>=3){
          Serial.println("[wifi][liveness] zombie STA — force recovery (no AutoReconnect fight)");
          wifiLivenessFails=0;
          haMqttOnLinkDown();
          wifiWasConnected=false;
          wifiLostEvent=false;
          if(!wifiLostSinceMs) wifiLostSinceMs=millis();
          wifiStableSinceMs=0;
          wifiReconnectBackoffMs=2000UL;
          wifiNextReconnectMs=millis(); // immediate scheduled attempt
          WiFi.setAutoReconnect(false);
          WiFi.disconnect(false,false);
        }
      }
    }
    return;
  }

  // --- STA down ---
  wifiStableSinceMs=0;
  if(!wifiLostSinceMs) wifiLostSinceMs=millis();

  // CRITICAL: disconnect storms (reason 8 ASSOC_LEAVE + 202 AUTH_FAIL) used to
  // re-enter this block every event, reset backoff, call WiFi.reconnect(), and
  // starve the hard radio-reset path for hours. Only the *first* drop does setup.
  const bool firstDrop=wifiWasConnected;
  if(firstDrop || wifiLostEvent){
    wifiWasConnected=false;
    wifiLostEvent=false;
    if(firstDrop){
      wifiLivenessFails=0;
      bambu.setActive(false);
      shelly.setActive(false);
      power.setActive(false);
      startupNetworkConnected=false;
      startupNetworkText="WIFI LOST";
      displaySetNetwork(startupNetworkText,false);
      haMqttOnLinkDown();
      if(!httpTransportCoolingDown()) httpTransportTrip("wifi-lost");
      wifiReconnectBackoffMs=3000UL;
      wifiReconnectFailures=0;
      wifiNextReconnectMs=millis()+500UL;
      // We own recovery — stack AutoReconnect + our begin() = thrash (reason 8 loop).
      WiFi.setAutoReconnect(false);
      Serial.printf("[wifi][station] Link down, reason=%u — pause Bambu/Shelly, controlled recovery\n",
                    lastDisconnectReason);
    }
    // Storm events while already recovering: ignore (reason already logged by onEvent).
  }

  const uint32_t downFor=millis()-wifiLostSinceMs;
  // Last resort: clean reboot recovers UniFi sticky/auth storms that soft reset never clears.
  if(downFor>=8UL*60UL*1000UL){
    Serial.printf("[wifi][station] Down %lus — ESP.restart() as last resort\n",
                  (unsigned long)(downFor/1000UL));
    delay(200);
    ESP.restart();
  }

  if(wifiNextReconnectMs && (int32_t)(millis()-wifiNextReconnectMs)<0) return;
  wifiNextReconnectMs=millis()+wifiReconnectBackoffMs;

  Serial.printf("[wifi][station] Reconnect attempt (backoff=%lus, fails=%u, down=%lus, reason=%u)\n",
                (unsigned long)(wifiReconnectBackoffMs/1000UL),wifiReconnectFailures,
                (unsigned long)(downFor/1000UL),lastDisconnectReason);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);

  // Escalate: begin → disconnect+begin → radio OFF. Never call WiFi.reconnect() here —
  // that raced AutoReconnect and caused endless reason=8 ASSOC_LEAVE storms.
  static uint32_t lastHardResetMs=0;
  const bool authFail=lastDisconnectReason==202 || lastDisconnectReason==15 ||
                      lastDisconnectReason==204 || lastDisconnectReason==201;
  const bool timedHard=downFor>=30000UL && (!lastHardResetMs || millis()-lastHardResetMs>=30000UL);
  const bool hardReset=(wifiReconnectFailures>0 && (wifiReconnectFailures%3)==0) || timedHard;
  if(hardReset){
    lastHardResetMs=millis();
    // AUTH_FAIL / handshake: longer radio quiet so UniFi drops the sticky client.
    const uint16_t offMs=authFail?2000:1000;
    Serial.printf("[wifi][station] Radio reset WIFI_OFF %ums (reason=%u down=%lus)\n",
                  offMs,lastDisconnectReason,(unsigned long)(downFor/1000UL));
    WiFi.disconnect(true,false);
    delay(50);
    WiFi.mode(WIFI_OFF);
    delay(offMs);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);
    WiFi.setTxPower(WIFI_POWER_19_5dBm);
    WiFi.setHostname(config.hostname.c_str());
    WiFi.begin(config.wifiSsid.c_str(),config.wifiPassword.c_str());
  }else{
    WiFi.disconnect(false,false);
    delay(50);
    WiFi.begin(config.wifiSsid.c_str(),config.wifiPassword.c_str());
  }
  if(wifiReconnectFailures<250) wifiReconnectFailures++;
  // 3s → 6s → 9s → cap 12s — calm enough for UniFi, fast enough to recover.
  if(wifiReconnectBackoffMs<12000UL){
    wifiReconnectBackoffMs+=3000UL;
    if(wifiReconnectBackoffMs>12000UL) wifiReconnectBackoffMs=12000UL;
  }
}

static bool connectWifi(){
  Serial.println("[wifi][nvs] Loading Wi-Fi credentials");
  if(!config.wifiProvisioned || !config.wifiSsid.length()){
    Serial.println("[wifi][nvs] No valid credentials stored");startRecoveryAp("ESPUsage-Setup");return false;
  }
  Serial.printf("[wifi][nvs] Credentials found for SSID '%s'\n",config.wifiSsid.c_str());
  WiFi.persistent(false);WiFi.mode(WIFI_STA);WiFi.setSleep(false);WiFi.setAutoReconnect(true);
  // Prefer a stronger TX budget on marginal AP links (~-75..-85 dBm).
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  WiFi.onEvent([](WiFiEvent_t event,WiFiEventInfo_t info){
    if(event==ARDUINO_EVENT_WIFI_STA_DISCONNECTED){
      lastDisconnectReason=info.wifi_sta_disconnected.reason;
      wifiLostEvent=true;
      // Rate-limit: disconnect storms previously flooded serial + starved the loop.
      static uint32_t lastLogMs=0;
      static uint16_t suppressed=0;
      uint32_t now=millis();
      if(!lastLogMs || now-lastLogMs>=2000UL){
        if(suppressed) Serial.printf("[wifi][station] Disconnected, reason=%u (+%u suppressed)\n",
                                     lastDisconnectReason,suppressed);
        else Serial.printf("[wifi][station] Disconnected, reason=%u\n",lastDisconnectReason);
        lastLogMs=now;suppressed=0;
      }else{
        suppressed++;
      }
    }else if(event==ARDUINO_EVENT_WIFI_STA_GOT_IP){
      Serial.println("[wifi][station] GOT_IP");
    }
  });
  WiFi.setHostname(config.hostname.c_str());
  for(uint8_t attempt=1;attempt<=3&&WiFi.status()!=WL_CONNECTED;attempt++){
    lastDisconnectReason=0;Serial.printf("[wifi][station] Connecting to '%s', attempt %u/3\n",config.wifiSsid.c_str(),attempt);WiFi.begin(config.wifiSsid.c_str(),config.wifiPassword.c_str());
    uint32_t start=millis();while(WiFi.status()!=WL_CONNECTED&&millis()-start<10000){delay(25);}
    if(WiFi.status()!=WL_CONNECTED){Serial.printf("[wifi][station] Attempt %u failed, status=%d, reason=%u\n",attempt,(int)WiFi.status(),lastDisconnectReason);WiFi.disconnect(false,false);delay(300);}
  }
  if(WiFi.status()==WL_CONNECTED){
    onWifiConnected();
    return true;
  }else{
    Serial.printf("[wifi][station] All attempts failed, status=%d, last reason=%u\n",(int)WiFi.status(),lastDisconnectReason);
    if(lastDisconnectReason==15)Serial.println("[wifi][station] reason=15: WPA 4-way handshake timeout; check password/security mode");
    if(lastDisconnectReason==2)Serial.println("[wifi][station] reason=2: authentication expired/timed out");
    Serial.println("[wifi][setup] Falling back to recovery portal");startRecoveryAp("ESPUsage-Setup");return false;
  }
}
static HaDeviceMeta buildDeviceMeta() {
  HaDeviceMeta meta;
  meta.ready = cs.ok || us.ok || ls.ok;
  meta.ip = WiFi.localIP().toString();
  meta.hostname = config.hostname;
  meta.uptimeMs = millis();
  meta.freeHeap = ESP.getFreeHeap();
  meta.rssi = WiFi.RSSI();
  meta.displayMode = displayGetTouchDiagnostics().remainingView ? "remaining" : "used";
  meta.displayOn = displayIsOn();
  meta.refreshSeconds = config.refreshSeconds;
  uint32_t newest = 0;
  if (us.receivedAtMs) newest = us.receivedAtMs;
  if (cs.receivedAtMs && cs.receivedAtMs > newest) newest = cs.receivedAtMs;
  if (ls.receivedAtMs && ls.receivedAtMs > newest) newest = ls.receivedAtMs;
  meta.usageAgeMs = newest ? millis() - newest : 0;
  meta.version = BUILD_VERSION;
  return meta;
}

void setup(){
  Serial.begin(115200);delay(300);Serial.println("\n[boot] ESP Usage starting");
  // 180s covers a slow ~1.5 MB OTA on a weak AP without tripping the loop WDT.
  loopWatchBegin(180);
  // Never call displayLoop/LVGL from the TLS pump — that nested on the same
  // task stack and panic-rebooted (reset_reason=panic) leaving NO DATA.
  loopWatchSetPump([]() {
    yield();
    // Only drain an *already armed* OTA session from the stall pump. Accepting
    // /api/ota/begin while Bambu/usage TLS is on-stack prevented the HTTP response
    // from flushing and looked like a begin hang.
    if (servicesReady && webOtaBusy()) webLoop();
    yield();
  });
  loopWatchTick("setup");
  ensureCleanPeripheralBoot();
  loadConfig(config);
  if(config.claudePlan.length())ClaudeProvider::seedPlanCache(config.claudePlan);
  Serial.printf("[config][nvs] Cursor: enabled=%s, token=%s\n",config.cursor.enabled?"yes":"no",config.cursor.token.length()?"stored":"missing");
  Serial.printf("[config][nvs] Codex: enabled=%s, access_token=%s, account_id=%s, mode=%s\n",config.codex.enabled?"yes":"no",config.codex.token.length()?"stored":"missing",config.codex.accountId.length()?"stored":"missing",config.codex.endpoint.length()?"adapter":"direct");
  Serial.printf("[config][nvs] Claude: enabled=%s, session=%s, org=%s, plan=%s\n",config.claude.enabled?"yes":"no",config.claude.token.length()?"stored":"missing",config.claude.accountId.length()?"stored":"missing",config.claudePlan.c_str());
  Serial.printf("[config][nvs] Bambu: enabled=%s, mode=%s, serial=%s\n",config.bambu.enabled?"yes":"no",config.bambu.mode==1?"cloud":"local",config.bambu.serial.c_str());
  Serial.printf("[config][nvs] Shelly AMS: enabled=%s, id=%s, server=%s\n",config.shelly.enabled?"yes":"no",config.shelly.deviceId.c_str(),config.shelly.server.c_str());
  Serial.printf("[config][nvs] Shelly Power: enabled=%s, a1=%s, dry=%s, poll=%us\n",config.power.enabled?"yes":"no",config.power.printerHost.c_str(),config.power.dryerHost.c_str(),config.power.pollSeconds);
  Serial.printf("[config][nvs] MQTT: enabled=%s, host=%s, port=%u\n",config.mqtt.enabled?"yes":"no",config.mqtt.host.c_str(),config.mqtt.port);
  Serial.printf("[config][nvs] HA usage: enabled=%s, url=%s, token=%s\n",config.ha.enabled?"yes":"no",config.ha.url.c_str(),config.ha.token.length()?"stored":"missing");
  Serial.printf("[config][nvs] Display off time: %s, %02u:%02u-%02u:%02u Europe/Berlin\n",config.displayOffEnabled?"enabled":"disabled",config.displayOffFromMinutes/60,config.displayOffFromMinutes%60,config.displayOffUntilMinutes/60,config.displayOffUntilMinutes%60);
  Serial.printf("[config][nvs] refresh=%us, auto_reboot=%s/%uh\n",config.refreshSeconds,config.automaticRebootEnabled?"on":"off",config.automaticRebootHours);
  bool connected=connectWifi();
  displayBegin(config);
  displaySetViewHandler([](const char *screen) { return handleViewChange(screen); });
  displaySetBrightness(config.brightness);
  displaySetNetwork(startupNetworkText,startupNetworkConnected);
  us.provider="Cursor"; us.status="loading";
  cs.provider="Codex"; cs.status=config.codex.enabled?"loading":"disabled";
  ls.provider="Claude"; ls.status=config.claude.enabled?"loading":"disabled";
  if (usageCacheLoad(us, cs, ls)) {
    if (!config.cursor.enabled) { us = UsageSnapshot(); us.provider = "Cursor"; us.status = "disabled"; }
    if (!config.codex.enabled) { cs = UsageSnapshot(); cs.provider = "Codex"; cs.status = "disabled"; }
    if (!config.claude.enabled) { ls = UsageSnapshot(); ls.provider = "Claude"; ls.status = "disabled"; }
    Serial.println("[usage][cache] Showing last-good snapshots until live refresh");
  }
  bool rotateSecondary=config.codex.enabled&&config.codex.token.length()>0&&config.claude.enabled&&config.claude.token.length()>0;
  displayUpdate(cs,us,ls,rotateSecondary,config.warningPercent,config.criticalPercent,config.refreshSeconds);
  // Defer Bambu cloud MQTT — a blocking TLS connect right after boot wedges HTTP :80.
  bambu.configure(config.bambu);bambu.setActive(false);
  shelly.configure(config.shelly);shelly.setActive(config.shelly.enabled);
  power.configure(config.power, config.shelly);power.setActive(config.power.enabled);
  // Defer Shelly AMS cloud TLS into loop() — a boot-time refresh previously
  // stacked with WiFi/MQTT bring-up and left sockets in connection-refused.
  if(config.bambu.enabled) paintPrintFromCache();
  haMqttBegin(config);
  webBegin(config,!connected,requestUsageRefresh,handleViewChange,handleBambuSessionApplied,handleShellySessionApplied,handleShellyRefresh,
           [](bool busy) {
             if (busy) {
               Serial.println("[ota] gate: pause bambu/shelly/power");
               bambu.setActive(false);
               shelly.setActive(false);
               power.setActive(false);
             } else {
               Serial.println("[ota] gate: restore services");
               bambu.setActive(config.bambu.enabled);
               shelly.setActive(config.shelly.enabled);
               power.setActive(config.power.enabled);
             }
           });
  if (us.ok || cs.ok || ls.ok) {
    webUpdateUsage(cs, us, ls);
    haMqttPublish(us, cs, ls, buildDeviceMeta());
  }
  webOnHaPush([](const UsageSnapshot &cursor, const UsageSnapshot &codex, const UsageSnapshot &claude) {
    if (config.cursor.enabled) { us = cursor; usageCacheSaveProvider('c', us); }
    if (config.codex.enabled) { cs = codex; usageCacheSaveProvider('x', cs); }
    if (config.claude.enabled) { ls = claude; usageCacheSaveProvider('l', ls); }
    lastCursorFetchMs = lastCodexFetchMs = lastClaudeFetchMs = millis();
    paintUsageFromCache();
  });
  if (config.mqtt.enabled) displaySetDataSource("MQTT");
  haMqttOnAiUsage([](char providerKey, const UsageSnapshot &snap) {
    // Called from haMqttLoop drain — update RAM only; one paint after haMqttLoop.
    if (providerKey == 'c' && config.cursor.enabled) {
      us = snap;
      lastCursorFetchMs = millis();
    } else if (providerKey == 'x' && config.codex.enabled) {
      cs = snap;
      updateCodexPace(cs);
      applyCodexCreditsFallback(cs);
      lastCodexFetchMs = millis();
    } else if (providerKey == 'l' && config.claude.enabled) {
      ls = snap;
      updateClaudePace(ls);
      lastClaudeFetchMs = millis();
    } else {
      return;
    }
    mqttUsageDirty = true;
  });
  servicesReady = true;
  Serial.println("[boot] Web portal ready");
}
void loop(){
  // During OTA, only drain the HTTP upload — HTTPS/MQTT/LVGL would stall WiFi RX.
  if (webOtaBusy()) {
    loopWatchTick("ota");
    webLoop();
    delay(1);
    return;
  }
  loopWatchTick("idle");
  maintainWifi();
  displayLoop(); webLoop(); updateDisplayPower(); updateAutomaticReboot();
  if (webOtaBusy()) return;
  {
    static bool bambuArmed = false;
    // Only arm Bambu after WiFi has been stable — never during recovery.
    if (!bambuArmed && config.bambu.enabled && millis() > 20000UL && wifiReadyForHeavyIo()) {
      bambuArmed = true;
      bambu.setActive(true);
      Serial.println("[bambu] Deferred activate after WiFi stable");
    }
    // Re-enable after a WiFi outage once link is healthy again.
    if (bambuArmed && config.bambu.enabled && wifiReadyForHeavyIo() && !bambu.isActive()) {
      bambu.setActive(true);
      shelly.setActive(config.shelly.enabled);
      power.setActive(config.power.enabled);
      Serial.println("[wifi] Restored Bambu/Shelly after stable link");
    }
  }
  haMqttLoop();
  displaySetMqttLink(config.mqtt.enabled && haMqttConnected());
  if (webOtaBusy()) return;
  if (mqttUsageDirty) {
    mqttUsageDirty = false;
    displaySetDataSource("MQTT");
    displayPulseDataSource();
    paintUsageFromCache();
    static uint32_t lastCacheSaveMs = 0;
    if (millis() - lastCacheSaveMs > 60000UL) {
      lastCacheSaveMs = millis();
      if (us.ok) usageCacheSaveProvider('c', us);
      if (cs.ok) usageCacheSaveProvider('x', cs);
      if (ls.ok) usageCacheSaveProvider('l', ls);
    }
  }

  // Stagger provider HTTPS: at most one provider per loop tick so the screen
  // cannot freeze for a full Cursor+Codex+Claude chain (previously 30–60s).
  // Run usage BEFORE blocking Bambu MQTT connect attempts so the panel is not stuck on NO DATA.
  bool didUsageFetch = false;
  if (usageRefreshRequested) {
    forcedUsageMask = 0x7;
    usageRefreshRequested = false;
  }
  if (webOtaBusy()) return;
  if (WiFi.status() == WL_CONNECTED) {
    // MQTT ingest always pulls retains every 10s (HA often keeps values unchanged).
    const uint16_t refreshSec = config.mqtt.enabled
                                    ? 10
                                    : (config.refreshSeconds < kMinRefreshSeconds ? kMinRefreshSeconds
                                                                                 : config.refreshSeconds);
    const uint32_t interval = (uint32_t)refreshSec * 1000UL;
    if (config.mqtt.enabled && config.refreshSeconds != 10) config.refreshSeconds = 10;
    auto backoffDone = [](uint32_t untilMs) {
      return !untilMs || (int32_t)(millis() - untilMs) >= 0;
    };
    // Independent per provider — a Cursor cool-down must not block Codex/Claude.
    const bool dueCursor = backoffDone(cursorFailBackoffUntilMs) &&
                           ((forcedUsageMask & 0x1) || !lastCursorFetchMs || millis() - lastCursorFetchMs > interval);
    const bool dueCodex = backoffDone(codexFailBackoffUntilMs) &&
                          ((forcedUsageMask & 0x2) || !lastCodexFetchMs || millis() - lastCodexFetchMs > interval);
    // MQTT-only AI usage: never hit HA HTTP or Cursor/Codex/Claude HTTPS.
    const bool mqttMode = config.mqtt.enabled && config.mqtt.host.length() > 0;
    const bool bootGrace = millis() < 12000UL;
    const bool claudeForced = (forcedUsageMask & 0x4) != 0;
    const bool dueClaude = backoffDone(claudeFailBackoffUntilMs) &&
                           (claudeForced || !ClaudeProvider::cooldownRemainingMs()) &&
                           (claudeForced || !lastClaudeFetchMs || millis() - lastClaudeFetchMs > interval);
    const bool usageDue = dueCursor || dueCodex || dueClaude || forcedUsageMask;
    if (mqttMode && usageDue && !bootGrace) {
      loopWatchTick("usage-mqtt");
      static bool loggedMqttOnly = false;
      if (!loggedMqttOnly) {
        loggedMqttOnly = true;
        Serial.println("[usage] MQTT-only: skip HA HTTP and provider HTTPS (ai-usage/+/json)");
      }
      // Light retain pull only (no 73-topic republish — that froze the UI).
      // HA often keeps values unchanged for minutes; resubscribe re-delivers retain.
      haMqttResubscribeAiUsage();
      auto markMqttWait = [](UsageSnapshot &cached, const char *providerName, bool enabled) {
        if (!enabled) {
          cached = UsageSnapshot();
          cached.provider = providerName;
          cached.status = "disabled";
          return;
        }
        if (cached.ok) return;
        cached.provider = providerName;
        cached.status = "waiting for MQTT";
      };
      markMqttWait(us, "Cursor", config.cursor.enabled);
      markMqttWait(cs, "Codex", config.codex.enabled);
      markMqttWait(ls, "Claude", config.claude.enabled);
      lastCursorFetchMs = lastCodexFetchMs = lastClaudeFetchMs = millis();
      forcedUsageMask = 0;
      // Soft repaint for elapsed/"noch …" timers — skip heavy MQTT discovery publish.
      paintUsageFromCache();
      didUsageFetch = true;
    } else if (!mqttMode && (dueCursor || dueCodex || dueClaude)) {
      auto afterProvider = [&]() {
        paintUsageFromCache();
        haMqttPublish(us, cs, ls, buildDeviceMeta());
        loopWatchPump();
      };
      for (uint8_t n = 0; n < 3; ++n) {
        uint8_t provider = (usageFetchRoundRobin + n) % 3;
        if (provider == 0 && dueCursor) {
          loopWatchTick("usage-cursor");
          Serial.printf("[usage] Refreshing Cursor, heap=%u\n", (unsigned)ESP.getFreeHeap());
          us.status = "loading";
          paintUsageFromCache();
          loopWatchPump();
          const bool want30m = cursorFetchInclude30m;
          cursorFetchInclude30m = !cursorFetchInclude30m;
          UsageSnapshot freshCursor = cursor.fetch(config.cursor, config.verifyTls, want30m);
          if (freshCursor.ok) {
            freshCursor.receivedAtMs = millis();
            if (!want30m && us.ok && us.recent30m.available) freshCursor.recent30m = us.recent30m;
            us = freshCursor;
            usageCacheSaveProvider('c', us);
          } else if (us.ok) {
            keepLastSnapshot(us, freshCursor.status);
            Serial.printf("[usage][cursor] Keeping last valid snapshot after %s\n", freshCursor.status.c_str());
          } else us = freshCursor;
          Serial.printf("[usage][cursor] %s (30m=%s)\n", us.status.c_str(), want30m ? "fetch" : "reuse");
          lastCursorFetchMs = millis();
          noteProviderTransportResult(freshCursor.status, cursorFailBackoffUntilMs);
          forcedUsageMask &= ~0x1;
          usageFetchRoundRobin = 1;
          afterProvider();
          didUsageFetch = true;
          break;
        }
        if (provider == 1 && dueCodex) {
          loopWatchTick("usage-codex");
          Serial.printf("[usage] Refreshing Codex, heap=%u\n", (unsigned)ESP.getFreeHeap());
          cs.status = "loading";
          paintUsageFromCache();
          loopWatchPump();
          UsageSnapshot freshCodex = codex.fetch(config.codex, config.verifyTls);
          if (freshCodex.ok) {
            freshCodex.receivedAtMs = millis();
            updateCodexPace(freshCodex);
            applyCodexCreditsFallback(freshCodex);
            cs = freshCodex;
            usageCacheSaveProvider('x', cs);
          } else if (cs.ok) {
            keepLastSnapshot(cs, freshCodex.status);
            Serial.printf("[usage][codex] Keeping last valid snapshot after %s\n", freshCodex.status.c_str());
          } else cs = freshCodex;
          Serial.printf("[usage][codex] %s\n", cs.status.c_str());
          lastCodexFetchMs = millis();
          noteProviderTransportResult(freshCodex.status, codexFailBackoffUntilMs);
          forcedUsageMask &= ~0x2;
          usageFetchRoundRobin = 2;
          afterProvider();
          didUsageFetch = true;
          break;
        }
        if (provider == 2 && dueClaude) {
          loopWatchTick("usage-claude");
          Serial.printf("[usage] Refreshing Claude, heap=%u\n", (unsigned)ESP.getFreeHeap());
          ls.status = "loading";
          paintUsageFromCache();
          loopWatchPump();
          if (claudeForced) ClaudeProvider::clearCooldown();
          UsageSnapshot freshClaude = claude.fetch(config.claude, config.verifyTls);
          if (freshClaude.ok) {
            freshClaude.receivedAtMs = millis();
            bool claudeCfgDirty = false;
            if (freshClaude.updated.length() && config.claude.accountId != freshClaude.updated) {
              config.claude.accountId = freshClaude.updated;
              claudeCfgDirty = true;
              Serial.printf("[usage][claude] Cached organization %s\n", config.claude.accountId.c_str());
            }
            if (freshClaude.plan.length() && config.claudePlan != freshClaude.plan) {
              config.claudePlan = freshClaude.plan;
              claudeCfgDirty = true;
              Serial.printf("[usage][claude] Cached plan badge %s\n", config.claudePlan.c_str());
            }
            if (claudeCfgDirty && saveConfig(config)) Serial.println("[usage][claude] NVS updated");
            freshClaude.updated = "";
            updateClaudePace(freshClaude);
            ls = freshClaude;
            usageCacheSaveProvider('l', ls);
          } else if (isDeferredStatus(freshClaude.status) && ls.ok) {
            // Soft throttle — leave bars/status alone (was wrongly shown as 429 COOLDOWN).
            Serial.printf("[usage][claude] Deferred; keeping last snapshot\n");
          } else if (ls.ok) {
            keepLastSnapshot(ls, freshClaude.status);
            Serial.printf("[usage][claude] Keeping last valid snapshot after %s\n", freshClaude.status.c_str());
          } else ls = freshClaude;
          Serial.printf("[usage][claude] %s\n", ls.status.c_str());
          lastClaudeFetchMs = millis();
          noteProviderTransportResult(freshClaude.status, claudeFailBackoffUntilMs);
          forcedUsageMask &= ~0x4;
          usageFetchRoundRobin = 0;
          afterProvider();
          didUsageFetch = true;
          break;
        }
      }
    }
  }

  // Keep printer MQTT warm, but NEVER while WiFi is down/recovering — Bambu TLS
  // connect was blocking STA recovery for >1h (WIFI LOST stuck).
  maintainWifi();
  if (!wifiReadyForHeavyIo()) {
    loopWatchTick("wifi-recover");
  } else if (!didUsageFetch) {
    // Prefer HA MQTT health: if broker link is down, skip Bambu this tick.
    if (haMqttConnected() || !config.mqtt.enabled) {
      loopWatchTick("bambu");
      bambu.loop();
      bambu.loop();
    }
    // Skip Shelly cloud TLS while WiFi is marginal or a global transport cool-down is active.
    if (!httpTransportCoolingDown() && (WiFi.RSSI() == 0 || WiFi.RSSI() >= -78)) {
      loopWatchTick("shelly");
      shelly.loop(config.verifyTls);
    }
    loopWatchTick("power");
    power.loop();
    if (haMqttConnected() || !config.mqtt.enabled) {
      loopWatchTick("bambu");
      bambu.loop();
      bambu.loop();
    }
  } else if (haMqttConnected() || !config.mqtt.enabled) {
    loopWatchTick("bambu-light");
    if (bambu.isActive()) {
      for (uint8_t i = 0; i < 6; ++i) bambu.loop();
    }
  }
  {
    static uint32_t lastShellyUiMs = 0;
    ShellyStatus ams = shelly.snapshot();
    if (!lastShellyUiMs || millis() - lastShellyUiMs >= 1000UL) {
      lastShellyUiMs = millis();
      webUpdateShelly(ams);
    }
  }
  if (bambu.isActive() && millis() - lastPrintUiMs >= 500) {
    lastPrintUiMs = millis();
    if (bambu.takeAuthDirty()) {
      config.bambu = bambu.currentConfig();
      if (saveConfig(config)) Serial.println("[bambu][nvs] Cached cloud token/user/serial");
    }
    BambuStatus status = bambu.snapshot();
    ShellyStatus ams = shelly.snapshot();
    status.amsOk = ams.ok;
    status.amsHumidity = ams.humidity;
    status.amsTemperatureC = ams.temperatureC;
    status.amsStatus = ams.status;
    applyPowerToStatus(status);
    displayUpdatePrint(status);
    webUpdatePrint(status);
  }

  loopWatchTick("idle");
  delay(5);
}
