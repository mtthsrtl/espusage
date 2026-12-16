#include "Display.h"
#include "ProviderIcons.h"
#include "LoopWatch.h"
#include "providers/HttpJson.h"
#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <WiFi.h>
#include <Wire.h>
#include <lvgl.h>
#include <math.h>
#include <time.h>

static Arduino_DataBus *bus = new Arduino_SWSPI(GFX_NOT_DEFINED, 39, 48, 47, GFX_NOT_DEFINED);
static Arduino_ESP32RGBPanel *rgb = new Arduino_ESP32RGBPanel(18,17,16,21,11,12,13,14,0,8,20,3,46,9,10,4,5,6,7,15,1,10,8,50,1,10,8,20,0,10000000,false,0,0,0);
static Arduino_RGB_Display *gfx = new Arduino_RGB_Display(480,480,rgb,2,true,bus,GFX_NOT_DEFINED,st7701_type9_init_operations,sizeof(st7701_type9_init_operations));
static lv_disp_draw_buf_t drawBuf;
static lv_color_t *drawMemory;

static constexpr uint8_t TOUCH_SDA = 19;
static constexpr uint8_t TOUCH_SCL = 45;
static constexpr uint8_t kBacklightPin = 38;
static constexpr uint8_t kBacklightPwmChannel = 0;
// 150 Hz @ 8-bit fails LEDC on this S3 (div_param overflow) → black panel.
static constexpr uint32_t kBacklightPwmFreqHz = 5000;
static constexpr uint8_t kBacklightPwmBits = 8;
static bool backlightUsePwm = false;
static uint8_t lastOnBrightness = 85;
static bool backlightPwmReady = false;
static constexpr uint8_t GT911_PRIMARY_ADDRESS = 0x5D;
static constexpr uint8_t GT911_SECONDARY_ADDRESS = 0x14;
static constexpr uint16_t GT911_SWITCHES = 0x804D;
static constexpr uint16_t GT911_MAX_VALUES = 0x8048;
static constexpr uint16_t GT911_TOUCH_STATE = 0x814E;
static constexpr uint16_t GT911_FIRST_POINT = 0x814F;
static uint8_t touchAddress = 0;
static uint32_t touchLastPollMs = 0, touchLastFrameMs = 0, touchLastProbeMs = 0;
static uint8_t touchReadErrors = 0;
static bool touchPressed = false;
static int touchX = 0, touchY = 0;
static bool touchWasPressed = false, touchPendingToggle = false, touchActivityPending = false;
static bool touchWakeOnlyGesture = false, displayBacklightOn = true;
static uint32_t touchDownMs = 0;
static String touchBusDevices = "not scanned", touchLastError = "not initialized", touchLastEvent = "none";
static bool touchPossibleGsl3680 = false;
static uint8_t touchLastState = 0, touchLastCount = 0;
static uint16_t touchRawWidth = 0, touchRawHeight = 0, touchRawX = 0, touchRawY = 0;
static uint32_t touchCallbackCalls = 0, touchProbeAttempts = 0, touchPolls = 0, touchStateReads = 0;
static uint32_t touchStateReadErrors = 0, touchReadyFrames = 0, touchPointFrames = 0, touchAcknowledgeErrors = 0;
static uint32_t touchDownEvents = 0, touchUpEvents = 0, touchTapEvents = 0, touchToggleEvents = 0, touchLastEventMs = 0;
static uint32_t touchLastCallbackMs = 0, touchFallbackReads = 0;
static lv_indev_t *touchInputDevice = nullptr;

static constexpr uint8_t METRIC_COUNT = 6;
static constexpr uint8_t PROVIDER_COUNT = 3;
static lv_obj_t *networkLabel, *mqttLinkBadge, *mqttStatusDot, *modeLabel;
static lv_obj_t *providerStatusLabels[PROVIDER_COUNT], *providerPlanLabels[PROVIDER_COUNT];
static lv_obj_t *providerTitleLabels[PROVIDER_COUNT], *providerIcons[PROVIDER_COUNT];
static lv_obj_t *creditsRing[PROVIDER_COUNT], *creditsLabels[PROVIDER_COUNT];
static lv_obj_t *nameLabels[METRIC_COUNT], *statusLabels[METRIC_COUNT], *values[METRIC_COUNT], *bars[METRIC_COUNT];
static lv_obj_t *paceMarkers[METRIC_COUNT], *paceMarkerPads[METRIC_COUNT], *resetLabels[METRIC_COUNT], *rows[METRIC_COUNT];
static lv_obj_t *paceRows[2], *paceValues[2], *paceMeta[2], *paceColumns[2][6];
static int barWidths[METRIC_COUNT], barHeights[METRIC_COUNT], barOffsets[METRIC_COUNT], barTops[METRIC_COUNT], markerY[METRIC_COUNT];
static int paceChartBaseline[2], paceChartMaxHeight[2];
static String rowNames[METRIC_COUNT] = {
  "5H", "WEEK",
  "5H", "WEEK",
  "CUR", "OTH"
};
static constexpr uint32_t kBarClaude = 0xE07B54;
static constexpr uint32_t kBarCodex = 0x52C7A3;
static constexpr uint32_t kBarCursor = 0x8FA8E6;
static constexpr uint32_t kBarCursorOther = 0xDD8189;
static constexpr uint32_t kPctYellow = 0xFFD54A;
static constexpr uint32_t kPctRed = 0xFF5C5C;
static constexpr uint32_t kStatusGreen = 0x3DDC97;
static constexpr uint32_t kStatusRed = 0xFF5C5C;
static constexpr uint32_t kMutedGrey = 0x6A7280;
static uint32_t lastLiveWindowMs = 0;
static const char *columnNames[METRIC_COUNT] = {"5H", "WK", "5H", "WK", "CUR", "OTH"};
static UsageWindow rowData[METRIC_COUNT];
static String rowStatus[METRIC_COUNT], networkAddress;
static String networkIpText;
static String dataSourceText;
static bool networkConnected = false;
static bool mqttLinkConnected = false;
static uint32_t sourcePulseUntilMs = 0;
static uint32_t latestUsageAtMs = 0;
static UsageSnapshot latestCodex, latestCursor, latestClaude;
static bool availableView = false;
static DisplayScreen activeScreen = DisplayScreen::Usage;
static lv_obj_t *usageScreen = nullptr, *printScreen = nullptr;
static lv_obj_t *printStateLabel = nullptr, *printPercentLabel = nullptr, *printEtaLabel = nullptr;
static lv_obj_t *printStageLabel = nullptr, *printLayerLabel = nullptr;
static lv_obj_t *printNozzleLabel = nullptr, *printBedLabel = nullptr;
static lv_obj_t *printSpeedLabel = nullptr, *printPartFanLabel = nullptr, *printAuxFanLabel = nullptr;
static lv_obj_t *printPercentBar = nullptr, *printLayerBar = nullptr;  // legacy aliases → flow tracks
static lv_obj_t *printProgressTrack = nullptr, *printProgressFill = nullptr, *printProgressFlow = nullptr;
static lv_obj_t *printLayerTrack = nullptr, *printLayerFill = nullptr, *printLayerFlow = nullptr;
static lv_obj_t *printProgressCapLabel = nullptr;
static lv_obj_t *printNozzleBar = nullptr, *printBedBar = nullptr, *printNozzleTargetMarker = nullptr;
static BambuStatus printAnimStatus;
static bool printAnimHasStatus = false;
static bool printAnimPrinting = false;
static float printSmoothPct = 0.0f;
static float printSmoothLayerPct = 0.0f;
static int printReportedPct = -1;
static int printReportedEtaMin = -1;
static int printReportedLayer = -1;
static int printReportedTotalLayers = -1;
static uint32_t printReportMs = 0;
static uint32_t printFlowPhaseMs = 0;
static uint32_t printAnimLastMs = 0;
static constexpr int PRINT_PROGRESS_X = 20, PRINT_PROGRESS_Y = 172, PRINT_PROGRESS_W = 440, PRINT_PROGRESS_H = 18;
static constexpr int PRINT_LAYER_X = 20, PRINT_LAYER_Y = 228, PRINT_LAYER_W = 440, PRINT_LAYER_H = 14;
static lv_obj_t *printPartFanBar = nullptr, *printAuxFanBar = nullptr;
static lv_obj_t *printModeLabel = nullptr, *printNetworkLabel = nullptr;
static lv_obj_t *printWifiLabel = nullptr, *printRefreshLabel = nullptr;
static lv_obj_t *printLinkBars[5] = {};
static constexpr int PRINT_LINK_BAR_COUNT = 5;
static constexpr int PRINT_LINK_BAR_W = 4;
static constexpr int PRINT_LINK_BAR_GAP = 3;
static constexpr int PRINT_LINK_BAR_HEIGHTS[5] = {6, 9, 12, 15, 18};
static lv_obj_t *printAmsHumidityLabel = nullptr, *printAmsTempLabel = nullptr, *printAmsBar = nullptr;
static lv_obj_t *printPrinterPowerLabel = nullptr, *printDryerPowerLabel = nullptr;
static lv_obj_t *printPrinterPowerBar = nullptr, *printDryerPowerBar = nullptr;
static uint8_t printAmsOkMax = 32, printAmsGoodMax = 40, printAmsWarnMax = 45;
static constexpr int PRINT_NOZZLE_BAR_X = 20, PRINT_NOZZLE_BAR_Y = 272, PRINT_NOZZLE_BAR_W = 200, PRINT_NOZZLE_BAR_H = 12;
static constexpr int PRINT_NOZZLE_TEMP_MAX = 250;
static constexpr int PRINT_PRINTER_POWER_MAX_W = 1300;
static constexpr int PRINT_DRYER_POWER_MAX_W = 300;
static uint8_t warningLevel = 70, criticalLevel = 90;
static uint32_t backgroundColorValue = 0;
static uint32_t overpaceColor = 0xDDF542, warningColor = 0xF0A020;
static uint32_t paceIndicatorColor = 0xFFFFFF;
static uint32_t paceIndicatorGlowColor = 0xFFFFFF;
static bool paceIndicatorGlow = false;
static bool telemetryDesign = false;
static bool matrixDesign = false;
static bool columnDesign = false;
static uint32_t staleAfterSeconds = 390, lastStatusRefreshMs = 0;

static lv_color_t C(uint32_t value) { return lv_color_hex(value); }
static void refreshNetworkLabels();

static String dataAge(uint32_t seconds, bool compact) {
  if (seconds < 60) return String(seconds) + "S";
  if (seconds < 3600) {
    uint32_t minutes = seconds / 60;
    return compact ? String(minutes) + "M" : String(minutes) + "M " + String(seconds % 60) + "S";
  }
  uint32_t hours = seconds / 3600, minutes = (seconds % 3600) / 60;
  return compact ? String(hours) + "H " + String(minutes) + "M"
                 : String(hours) + "H " + String(minutes) + "M " + String(seconds % 60) + "S";
}

static bool statusIsRateLimit(const String &status) {
  return status.startsWith("429:") || status.indexOf("429") >= 0 ||
         status.indexOf("cooldown") >= 0 || status.indexOf("rate limited") >= 0;
}

static bool statusIsWaiting(const String &status) {
  return status == "loading" || status.startsWith("loading") ||
         status.startsWith("stale:") || statusIsRateLimit(status);
}

static String rateLimitRemainLabel(const String &status) {
  // Pull "15m" / "5m" out of "... retry in 15m" or "cooldown (5m)".
  int open = status.indexOf("cooldown (");
  if (open >= 0) {
    open += 10;
    int close = status.indexOf(')', open);
    if (close > open) return status.substring(open, close);
  }
  int retry = status.indexOf("retry in ");
  if (retry >= 0) {
    retry += 9;
    int end = retry;
    while (end < (int)status.length() &&
           ((status[end] >= '0' && status[end] <= '9') || status[end] == 'm' || status[end] == 'M')) {
      ++end;
    }
    if (end > retry) return status.substring(retry, end);
  }
  return "";
}

static void updateProviderStatus(uint8_t provider, const UsageSnapshot &snapshot) {
  // New AI Usage layout has no per-provider ONLINE/STALE labels.
  if (!providerStatusLabels[provider]) return;
  if (snapshot.status == "loading" || snapshot.status.startsWith("loading")) {
    lv_label_set_recolor(providerStatusLabels[provider], false);
    const char *text = snapshot.ok ? "WAITING" : "LOADING";
    lv_label_set_text(providerStatusLabels[provider], text);
    lv_obj_set_style_text_color(providerStatusLabels[provider], C(0xF2A93B), 0);
    return;
  }
  if (!snapshot.ok) {
    lv_label_set_recolor(providerStatusLabels[provider], false);
    if (statusIsRateLimit(snapshot.status)) {
      String remain = rateLimitRemainLabel(snapshot.status);
      String text = remain.length() ? ("429 COOLDOWN - " + remain) : "429 COOLDOWN";
      lv_label_set_text(providerStatusLabels[provider], text.c_str());
      lv_obj_set_style_text_color(providerStatusLabels[provider], C(0xF2A93B), 0);
      return;
    }
    const char *text = "NO DATA";
    if (snapshot.status == "disabled") text = "DISABLED";
    lv_label_set_text(providerStatusLabels[provider], text);
    lv_obj_set_style_text_color(providerStatusLabels[provider], C(0x888888), 0);
    return;
  }
  if (statusIsRateLimit(snapshot.status)) {
    String remain = rateLimitRemainLabel(snapshot.status);
    String text = remain.length()
      ? "#F0A020 429 COOLDOWN - " + remain + "#"
      : "#F0A020 429 COOLDOWN#";
    lv_label_set_recolor(providerStatusLabels[provider], true);
    lv_label_set_text(providerStatusLabels[provider], text.c_str());
    return;
  }
  uint32_t ageSeconds = snapshot.receivedAtMs ? (millis() - snapshot.receivedAtMs) / 1000 : 0;
  // MQTT retain feeds stay valid until the next message — no age-based STALE.
  // Data age is shown once in the top network line (before MQTT), not per provider.
  const bool mqttLive = snapshot.status.indexOf("MQTT") >= 0 || snapshot.status.startsWith("online");
  bool stale = snapshot.status.startsWith("stale:") ||
               (!mqttLive && !snapshot.status.equals("cached") && ageSeconds >= staleAfterSeconds);
  String text = stale ? "#F0A020 STALE#" : "#45D597 ONLINE#";
  lv_label_set_recolor(providerStatusLabels[provider], true);
  lv_label_set_text(providerStatusLabels[provider], text.c_str());
}

static String formatPlanBadge(String plan);

static void layoutPlanBadgeAfterTitle(uint8_t provider) {
  if (provider >= PROVIDER_COUNT || !providerTitleLabels[provider] || !providerPlanLabels[provider]) return;
  lv_obj_update_layout(providerTitleLabels[provider]);
  lv_coord_t titleX = lv_obj_get_x(providerTitleLabels[provider]);
  lv_coord_t titleY = lv_obj_get_y(providerTitleLabels[provider]);
  lv_coord_t titleW = lv_obj_get_width(providerTitleLabels[provider]);
  // Vertically center badge with ~28px title; 10px gap after name.
  const lv_coord_t badgeY = titleY + 6;
  if (!lv_obj_has_flag(providerPlanLabels[provider], LV_OBJ_FLAG_HIDDEN)) {
    lv_obj_set_pos(providerPlanLabels[provider], titleX + titleW + 10, badgeY);
  }
  if (creditsRing[provider] && !lv_obj_has_flag(creditsRing[provider], LV_OBJ_FLAG_HIDDEN)) {
    lv_obj_update_layout(providerPlanLabels[provider]);
    lv_coord_t planX = lv_obj_get_x(providerPlanLabels[provider]);
    lv_coord_t planW = lv_obj_get_width(providerPlanLabels[provider]);
    lv_obj_set_pos(creditsRing[provider], planX + planW + 8, titleY + 3);
    if (creditsLabels[provider]) {
      // Child of ring — keep digit optically centered in the 24px circle.
      lv_obj_align(creditsLabels[provider], LV_ALIGN_CENTER, 0, 0);
    }
  }
}

static void applyProviderPlanBadge(uint8_t provider, const UsageSnapshot &snapshot) {
  if (provider >= PROVIDER_COUNT || !providerPlanLabels[provider]) return;
  String plan = formatPlanBadge(snapshot.plan);
  // Always show a tariff pill — MQTT/cache often omit plan for Codex/Cursor.
  if (!plan.length()) {
    if (provider == 0) plan = "Pro";
    else if (provider == 1) plan = "Plus";
    else plan = "Pro";
  }
  lv_label_set_text(providerPlanLabels[provider], plan.c_str());
  lv_obj_clear_flag(providerPlanLabels[provider], LV_OBJ_FLAG_HIDDEN);
  layoutPlanBadgeAfterTitle(provider);
}

static void updateProviderStatuses() {
  updateProviderStatus(0, latestClaude);
  updateProviderStatus(1, latestCodex);
  updateProviderStatus(2, latestCursor);
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_color_t color) {
  lv_obj_t *object = lv_label_create(parent);
  lv_label_set_text(object, text);
  lv_obj_set_style_text_font(object, font, 0);
  lv_obj_set_style_text_color(object, color, 0);
  return object;
}

static void flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels) {
  gfx->draw16bitRGBBitmap(area->x1, area->y1, (uint16_t *)&pixels->full,
                          area->x2 - area->x1 + 1, area->y2 - area->y1 + 1);
  lv_disp_flush_ready(driver);
}

static bool touchReadRegister(uint16_t reg, uint8_t *data, size_t length) {
  if (!touchAddress) return false;
  Wire.beginTransmission(touchAddress);
  Wire.write((uint8_t)(reg >> 8));
  Wire.write((uint8_t)(reg & 0xFF));
  // Finish the register-pointer write before starting the read. Some board
  // revisions do not answer reliably to a repeated-start transaction.
  if (Wire.endTransmission(true) != 0) return false;
  if (Wire.requestFrom(touchAddress, (uint8_t)length, (uint8_t)true) != length) return false;
  for (size_t i = 0; i < length; ++i) data[i] = Wire.read();
  return true;
}

static bool touchWriteRegister(uint16_t reg, uint8_t value) {
  if (!touchAddress) return false;
  Wire.beginTransmission(touchAddress);
  Wire.write((uint8_t)(reg >> 8));
  Wire.write((uint8_t)(reg & 0xFF));
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

static void touchScanBus() {
  String found;
  touchPossibleGsl3680 = false;
  for (uint8_t address = 1; address < 127; ++address) {
    Wire.beginTransmission(address);
    if (Wire.endTransmission(true) == 0) {
      if (address == 0x40) touchPossibleGsl3680 = true;
      if (found.length()) found += ", ";
      char item[8]; snprintf(item, sizeof(item), "0x%02X", address); found += item;
    }
  }
  touchBusDevices = found.length() ? found : "none";
  Serial.printf("[touch][i2c] Bus scan on SDA=%u/SCL=%u: %s\n", TOUCH_SDA, TOUCH_SCL,
                touchBusDevices.c_str());
}

static bool touchProbe() {
  touchProbeAttempts++;
  uint8_t switches = 0;
  const uint8_t addresses[] = {GT911_PRIMARY_ADDRESS, GT911_SECONDARY_ADDRESS};
  for (uint8_t address : addresses) {
    touchAddress = address;
    if (!touchReadRegister(GT911_SWITCHES, &switches, 1)) continue;
    uint8_t limits[4] = {};
    uint16_t rawWidth = 0, rawHeight = 0;
    if (touchReadRegister(GT911_MAX_VALUES, limits, sizeof(limits))) {
      rawWidth = (uint16_t)limits[0] | ((uint16_t)limits[1] << 8);
      rawHeight = (uint16_t)limits[2] | ((uint16_t)limits[3] << 8);
    }
    touchRawWidth = rawWidth; touchRawHeight = rawHeight;
    touchReadErrors = 0;
    touchLastError = "none";
    Serial.printf("[touch][gt911] Detected at 0x%02X, raw=%ux%u, poll=16ms, transform=none (gfx rot=180)\n",
                  touchAddress, rawWidth, rawHeight);
    return true;
  }
  touchAddress = 0;
  touchLastError = touchPossibleGsl3680
                     ? "GT911 missing; I2C device 0x40 may be a GSL3680 variant"
                     : "GT911 not found at 0x5D or 0x14";
  Serial.println("[touch][gt911] Not found at 0x5D or 0x14; retrying in 2s");
  return false;
}

static void touchBegin() {
  // Reset/interrupt remain unassigned. GPIO41/42 are SD-card pins on this
  // board and must never be toggled for touch setup.
  pinMode(TOUCH_SDA, INPUT_PULLUP);
  pinMode(TOUCH_SCL, INPUT_PULLUP);
  Wire.begin(TOUCH_SDA, TOUCH_SCL);
  Wire.setClock(50000);
  Wire.setTimeOut(50);
  touchLastProbeMs = millis();
  touchScanBus();
  touchProbe();
  Serial.println("[touch][gesture] Raw tap detection enabled (35-650ms)");
}

static void readTouch(lv_indev_drv_t *, lv_indev_data_t *data) {
  touchCallbackCalls++;
  uint32_t now = millis();
  touchLastCallbackMs = now;
  if (!touchAddress && now - touchLastProbeMs >= 2000) {
    touchLastProbeMs = now;
    touchProbe();
  }
  if (touchAddress && now - touchLastPollMs >= 16) {
    touchLastPollMs = now;
    touchPolls++;
    uint8_t state = 0;
    if (!touchReadRegister(GT911_TOUCH_STATE, &state, 1)) {
      touchStateReadErrors++;
      touchLastError = "GT911 touch-state read failed";
      if (++touchReadErrors == 8) {
        Serial.printf("[touch][gt911] Repeated I2C errors at 0x%02X; probing both addresses again\n", touchAddress);
        touchAddress = 0;
        touchPressed = false;
        touchLastProbeMs = now;
      }
    } else {
      touchStateReads++;
      touchReadErrors = 0;
      uint8_t count = state & 0x07;
      touchLastState = state; touchLastCount = count;
      if (state & 0x80) {
        touchReadyFrames++;
        // Clear the ready flag immediately, then fetch the current point buffer.
        if (!touchWriteRegister(GT911_TOUCH_STATE, 0)) {
          touchAcknowledgeErrors++;
          touchLastError = "GT911 frame acknowledgement failed";
          Serial.println("[touch][gt911] Could not acknowledge touch frame");
        }
        touchLastFrameMs = now;
        if (count > 0 && count <= 5) {
          uint8_t points[41] = {};
          uint8_t readLength = count * 8 + 1;  // all touches plus key byte
          if (touchReadRegister(GT911_FIRST_POINT, points, readLength)) {
            uint16_t rawX = (uint16_t)points[1] | ((uint16_t)points[2] << 8);
            uint16_t rawY = (uint16_t)points[3] | ((uint16_t)points[4] << 8);
            touchRawX = rawX; touchRawY = rawY; touchPointFrames++;
            touchLastError = "none";
            // Display is mounted/drawn at 180° (Arduino_RGB_Display rotation=2).
            // Touch raw coords already match the rotated LVGL space — no mirror.
            touchX = constrain((int)rawX, 0, 479);
            touchY = constrain((int)rawY, 0, 479);
            touchPressed = true;
          } else touchLastError = "GT911 point-buffer read failed";
        } else touchPressed = false;
      } else if (touchPressed && now - touchLastFrameMs > 120) touchPressed = false;
    }
  }
  if (touchPressed && !touchWasPressed) {
    touchDownMs = now;
    touchActivityPending = true;
    touchWakeOnlyGesture = !displayBacklightOn;
    touchDownEvents++; touchLastEventMs = now; touchLastEvent = "down";
    Serial.printf("[touch][gesture] down x=%d y=%d\n", touchX, touchY);
  }
  if (!touchPressed && touchWasPressed) {
    uint32_t duration = now - touchDownMs;
    touchUpEvents++; touchLastEventMs = now; touchLastEvent = "up";
    const bool validTap = !touchWakeOnlyGesture && duration >= 35 && duration <= 650;
    if (validTap) {
      touchPendingToggle = true; touchTapEvents++; touchLastEvent = "toggle queued";
    }
    Serial.printf("[touch][gesture] up x=%d y=%d, duration=%lums -> %s\n",
                  touchX, touchY, (unsigned long)duration,
                  touchWakeOnlyGesture ? "wake only"
                                       : (validTap ? "toggle queued" : "ignored"));
    touchWakeOnlyGesture = false;
  }
  data->state = touchPressed && !touchWakeOnlyGesture ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
  data->point.x = touchX;
  data->point.y = touchY;
  touchWasPressed = touchPressed;
}

static void panelStyle(lv_obj_t *object) {
  // Soft Glass: slightly lifted panels on a deep charcoal canvas.
  lv_obj_set_style_bg_color(object, C(0x161A20), 0);
  lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(object, 1, 0);
  lv_obj_set_style_border_color(object, C(0x2A323C), 0);
  lv_obj_set_style_radius(object, 16, 0);
  lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}

static uint64_t totalTokens(const RecentUsage30m &recent) {
  return recent.inputTokens + recent.outputTokens + recent.cacheWriteTokens + recent.cacheReadTokens;
}

static String formatUnsigned(uint64_t value) {
  char buffer[24];
  snprintf(buffer, sizeof(buffer), "%llu", (unsigned long long)value);
  return String(buffer);
}

static String formatTokens(uint64_t value) {
  if (value >= 1000000000ULL) return String((double)value / 1000000000.0, 2) + "B";
  if (value >= 1000000ULL) return String((double)value / 1000000.0, 2) + "M";
  if (value >= 1000ULL) return String((double)value / 1000.0, 1) + "K";
  return formatUnsigned(value);
}

static String formatPlanBadge(String plan) {
  plan.trim();
  plan.replace("_", " ");
  plan.replace("-", " ");
  if (!plan.length()) return "";
  // Keep readable casing from MQTT (Pro / Plus / …).
  if (plan.equalsIgnoreCase("pro plus") || plan.equalsIgnoreCase("proplus")) return "Pro+";
  if (plan.equalsIgnoreCase("claude pro") || plan.equalsIgnoreCase("pro")) return "Pro";
  if (plan.equalsIgnoreCase("claude max") || plan.equalsIgnoreCase("max")) return "Max";
  if (plan.equalsIgnoreCase("plus") || plan.equalsIgnoreCase("chatgpt plus") ||
      plan.equalsIgnoreCase("codex plus")) return "Plus";
  if (plan.equalsIgnoreCase("team") || plan.equalsIgnoreCase("business") ||
      plan.equalsIgnoreCase("enterprise")) {
    plan.setCharAt(0, (char)toupper((unsigned char)plan.charAt(0)));
    return plan;
  }
  if (plan.length() > 12) plan = plan.substring(0, 12);
  return plan;
}

static uint32_t barFillColor(uint8_t index) {
  if (index <= 1) return kBarClaude;
  if (index <= 3) return kBarCodex;
  if (index == 4) return kBarCursor;
  return kBarCursorOther;
}

static uint32_t percentTextColor(float used, float elapsed) {
  if (used < 0) return 0xFFFFFF;
  if (used >= 90.0f) return kPctRed;
  if (used >= 70.0f) return kPctYellow;
  if (elapsed >= 0 && used >= elapsed + 5.0f) return kPctYellow;
  return 0xFFFFFF;
}

static bool usageDegraded() { return !networkConnected || !mqttLinkConnected; }

static String formatRemainingLive(time_t end, time_t now) {
  if (end <= 0 || now <= 0) return "";
  if (end <= now) return "jetzt";
  uint32_t sec = (uint32_t)(end - now);
  uint32_t days = sec / 86400UL;
  sec %= 86400UL;
  uint32_t hours = sec / 3600UL;
  uint32_t mins = (sec % 3600UL) / 60UL;
  char buf[48];
  if (days >= 10) {
    snprintf(buf, sizeof(buf), "noch %u T %u h", (unsigned)days, (unsigned)hours);
  } else if (days > 0) {
    snprintf(buf, sizeof(buf), "noch %u T %u h %u min", (unsigned)days, (unsigned)hours, (unsigned)mins);
  } else if (hours > 0) {
    snprintf(buf, sizeof(buf), "noch %u h %u min", (unsigned)hours, (unsigned)mins);
  } else {
    snprintf(buf, sizeof(buf), "noch %u min", (unsigned)mins);
  }
  return String(buf);
}

static void refreshLiveWindowTimes() {
  time_t now = time(nullptr);
  if (now < 1700000000) return;
  for (uint8_t i = 0; i < METRIC_COUNT; ++i) {
    UsageWindow &w = rowData[i];
    if (!w.resetEpoch || !w.windowSeconds) continue;
    w.resetText = formatRemainingLive(w.resetEpoch, now);
    float rem = (float)(w.resetEpoch - now);
    if (rem < 0) rem = 0;
    float elapsed = 100.0f * (1.0f - rem / (float)w.windowSeconds);
    w.elapsedPercent = constrain(elapsed, 0.0f, 100.0f);
  }
}

enum class UsageLevel : uint8_t { NoData, Ok, Overpace, Warning, Critical };

static UsageLevel usageLevel(const UsageWindow &window) {
  if (window.usedPercent < 0) return UsageLevel::NoData;
  if (window.usedPercent >= criticalLevel) return UsageLevel::Critical;
  if (window.usedPercent >= warningLevel) return UsageLevel::Warning;
  if (window.elapsedPercent >= 0 && window.usedPercent > window.elapsedPercent) return UsageLevel::Overpace;
  return UsageLevel::Ok;
}

static uint32_t usageColorValue(UsageLevel level) {
  if (level == UsageLevel::Critical) return 0xFF5050;
  if (level == UsageLevel::Warning) return warningColor;
  if (level == UsageLevel::Overpace) return overpaceColor;
  if (level == UsageLevel::Ok) return 0x35D078;
  return 0x7D7D7D;
}

static uint32_t gradientEndColor(uint32_t color) {
  uint8_t red = (color >> 16) & 0xFF;
  uint8_t green = (color >> 8) & 0xFF;
  uint8_t blue = color & 0xFF;
  red = (red * 7) / 10;
  green = (green * 7) / 10;
  blue = (blue * 7) / 10;
  return ((uint32_t)red << 16) | ((uint32_t)green << 8) | blue;
}

static const char *usageState(UsageLevel level) {
  if (level == UsageLevel::Critical) return "CRITICAL";
  if (level == UsageLevel::Warning) return "WARNING";
  if (level == UsageLevel::Overpace) return "OVERPACE";
  if (level == UsageLevel::Ok) return "OK";
  return "NO DATA";
}

static String paceWaitText(const UsageWindow &window) {
  if (!window.windowSeconds || window.usedPercent < 0 || window.elapsedPercent < 0 ||
      window.usedPercent <= window.elapsedPercent) return "";
  uint32_t seconds = (uint32_t)(((window.usedPercent - window.elapsedPercent) * window.windowSeconds / 100.0f) + 0.5f);
  uint32_t days = seconds / 86400; seconds %= 86400;
  uint32_t hours = seconds / 3600, minutes = (seconds % 3600) / 60;
  if (days) return "pace in " + String(days) + "d " + String(hours) + "h";
  return "pace in " + String(hours) + "h " + String(minutes) + "m";
}

static void renderCreditsRing(uint8_t provider) {
  if (!creditsRing[provider] || !creditsLabels[provider]) return;
  if (provider != 1) {
    lv_obj_add_flag(creditsRing[provider], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(creditsLabels[provider], LV_OBJ_FLAG_HIDDEN);
    return;
  }
  int credits = (int)lroundf(latestCodex.credits);
  if (latestCodex.credits < 0.5f || credits <= 0) {
    lv_obj_add_flag(creditsRing[provider], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(creditsLabels[provider], LV_OBJ_FLAG_HIDDEN);
    return;
  }
  lv_label_set_text(creditsLabels[provider], String(credits).c_str());
  lv_obj_clear_flag(creditsRing[provider], LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(creditsLabels[provider], LV_OBJ_FLAG_HIDDEN);
  layoutPlanBadgeAfterTitle(provider);
}

static void renderMetric(uint8_t index) {
  if (!bars[index] || !values[index]) return;
  const UsageWindow &window = rowData[index];
  const bool degraded = usageDegraded();
  float used = window.usedPercent;
  int shown = used < 0 ? -1 : (int)lroundf(constrain(used, 0.0f, 100.0f));
  if (nameLabels[index]) {
    // Fixed UI labels (5H/WEEK/CUR/OTH) — ignore snapshot/cache strings like "5 h"/"Woche".
    lv_label_set_text(nameLabels[index], rowNames[index].c_str());
    lv_obj_set_style_text_color(nameLabels[index], C(degraded ? kMutedGrey : 0xA3ABB5), 0);
  }
  String valueText = shown < 0 ? "- %" : (String(shown) + " %");
  uint32_t pctColor = degraded ? kMutedGrey : percentTextColor(used, window.elapsedPercent);
  lv_label_set_text(values[index], valueText.c_str());
  lv_obj_set_style_text_color(values[index], C(pctColor), 0);
  // Right-align percent to x=460.
  lv_obj_update_layout(values[index]);
  lv_coord_t vw = lv_obj_get_width(values[index]);
  lv_obj_set_pos(values[index], 460 - vw, lv_obj_get_y(values[index]));

  uint32_t fill = degraded ? kMutedGrey : barFillColor(index);
  lv_obj_set_style_bg_color(bars[index], C(fill), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_dir(bars[index], LV_GRAD_DIR_NONE, LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(bars[index], LV_OPA_COVER, LV_PART_INDICATOR);
  lv_bar_set_value(bars[index], shown < 0 ? 0 : shown, LV_ANIM_OFF);

  if (window.elapsedPercent >= 0 && shown >= 0) {
    float elapsed = constrain(window.elapsedPercent, 0.0f, 100.0f);
    int markerX = barOffsets[index] + (int)lroundf(elapsed * (barWidths[index] - 4) / 100.0f);
    if (paceMarkerPads[index]) {
      lv_obj_set_pos(paceMarkerPads[index], markerX - 2, markerY[index]);
      lv_obj_clear_flag(paceMarkerPads[index], LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(paceMarkerPads[index]);
    }
    if (paceMarkers[index]) {
      lv_obj_set_pos(paceMarkers[index], markerX, markerY[index]);
      lv_obj_set_style_bg_color(paceMarkers[index], C(degraded ? kMutedGrey : 0x8FD0FF), 0);
      lv_obj_clear_flag(paceMarkers[index], LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(paceMarkers[index]);
    }
  } else {
    if (paceMarkers[index]) lv_obj_add_flag(paceMarkers[index], LV_OBJ_FLAG_HIDDEN);
    if (paceMarkerPads[index]) lv_obj_add_flag(paceMarkerPads[index], LV_OBJ_FLAG_HIDDEN);
  }

  if (resetLabels[index]) {
    String bottom = window.resetText;
    lv_label_set_text(resetLabels[index], bottom.c_str());
    lv_obj_set_style_text_color(resetLabels[index], C(degraded ? kMutedGrey : 0xA3ABB5), 0);
    lv_obj_update_layout(resetLabels[index]);
    lv_coord_t rw = lv_obj_get_width(resetLabels[index]);
    // Right-align under bar end (x=382).
    lv_obj_set_pos(resetLabels[index], 382 - rw, lv_obj_get_y(resetLabels[index]));
  }
}

static void renderAll() {
  if (activeScreen != DisplayScreen::Usage) return;
  for (uint8_t i = 0; i < METRIC_COUNT; ++i) if (bars[i]) renderMetric(i);
  for (uint8_t p = 0; p < PROVIDER_COUNT; ++p) renderCreditsRing(p);
  lv_obj_invalidate(usageScreen ? usageScreen : lv_scr_act());
  lv_refr_now(nullptr);
}

static lv_obj_t *makePrintBar(lv_obj_t *parent, int x, int y, int width, int height, uint32_t color) {
  lv_obj_t *bar = lv_bar_create(parent);
  lv_obj_set_size(bar, width, height);
  lv_obj_set_pos(bar, x, y);
  lv_bar_set_range(bar, 0, 100);
  lv_obj_set_style_radius(bar, 6, LV_PART_MAIN);
  lv_obj_set_style_radius(bar, 6, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(bar, C(0x1A222C), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(bar, C(color), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_bar_set_value(bar, 0, LV_ANIM_OFF);
  return bar;
}

static void styleFlowTrack(lv_obj_t *track, int x, int y, int w, int h) {
  lv_obj_set_size(track, w, h);
  lv_obj_set_pos(track, x, y);
  lv_obj_set_style_radius(track, 7, 0);
  lv_obj_set_style_bg_color(track, C(0x1A222C), 0);
  lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(track, 0, 0);
  lv_obj_set_style_pad_all(track, 0, 0);
  lv_obj_set_style_clip_corner(track, true, 0);
  lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

static uint32_t lightenRgb(uint32_t color, uint8_t amount) {
  auto bump = [&](uint32_t channel) -> uint32_t {
    uint32_t v = channel + amount;
    return v > 255u ? 255u : v;
  };
  return (bump((color >> 16) & 0xFF) << 16) | (bump((color >> 8) & 0xFF) << 8) | bump(color & 0xFF);
}

static void makeFlowProgress(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color,
                             lv_obj_t **trackOut, lv_obj_t **fillOut, lv_obj_t **flowOut) {
  lv_obj_t *track = lv_obj_create(parent);
  styleFlowTrack(track, x, y, w, h);
  lv_obj_t *fill = lv_obj_create(track);
  lv_obj_set_size(fill, 0, h);
  lv_obj_set_pos(fill, 0, 0);
  lv_obj_set_style_radius(fill, 7, 0);
  lv_obj_set_style_bg_color(fill, C(color), 0);
  lv_obj_set_style_bg_grad_color(fill, C(lightenRgb(color, 48)), 0);
  lv_obj_set_style_bg_grad_dir(fill, LV_GRAD_DIR_HOR, 0);
  lv_obj_set_style_bg_main_stop(fill, 40, 0);
  lv_obj_set_style_bg_grad_stop(fill, 255, 0);
  lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(fill, 0, 0);
  lv_obj_set_style_pad_all(fill, 0, 0);
  lv_obj_clear_flag(fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  // Keep a tiny tip highlight for "alive" while printing — no big sweep.
  lv_obj_t *flow = lv_obj_create(fill);
  lv_obj_set_size(flow, 10, h);
  lv_obj_set_pos(flow, -10, 0);
  lv_obj_set_style_radius(flow, 7, 0);
  lv_obj_set_style_bg_color(flow, C(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(flow, LV_OPA_30, 0);
  lv_obj_set_style_border_width(flow, 0, 0);
  lv_obj_set_style_pad_all(flow, 0, 0);
  lv_obj_clear_flag(flow, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(flow, LV_OBJ_FLAG_HIDDEN);

  *trackOut = track;
  *fillOut = fill;
  *flowOut = flow;
}

static void setFlowProgress(lv_obj_t *track, lv_obj_t *fill, lv_obj_t *flow, int trackW, int trackH,
                            float percent, bool flowing, uint32_t color, uint32_t phaseMs) {
  (void)phaseMs;
  if (!track || !fill) return;
  float pct = constrain(percent, 0.0f, 100.0f);
  int fillW = (int)lroundf(trackW * pct / 100.0f);
  if (fillW < 0) fillW = 0;
  if (fillW > trackW) fillW = trackW;
  lv_obj_set_width(fill, fillW);
  lv_obj_set_style_bg_color(fill, C(color), 0);
  lv_obj_set_style_bg_grad_color(fill, C(lightenRgb(color, 48)), 0);
  lv_obj_set_style_bg_grad_dir(fill, LV_GRAD_DIR_HOR, 0);
  lv_obj_set_style_bg_main_stop(fill, 40, 0);
  lv_obj_set_style_bg_grad_stop(fill, 255, 0);
  lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);

  if (flow && flowing && fillW > 12) {
    lv_obj_clear_flag(flow, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(flow, 10, trackH);
    lv_obj_set_pos(flow, max(0, fillW - 10), 0);
    lv_obj_set_style_bg_opa(flow, LV_OPA_30, 0);
  } else if (flow) {
    lv_obj_add_flag(flow, LV_OBJ_FLAG_HIDDEN);
  }
}

// Finish clock in local TZ (Europe/Berlin via setenv TZ in main).
static String printFinishClockText(int remainingSeconds) {
  if (remainingSeconds < 0) return "";
  time_t now = time(nullptr);
  if (now < 1700000000) return "";  // NTP not ready yet
  time_t finish = now + (time_t)remainingSeconds;
  struct tm nowTm = {}, finTm = {};
  localtime_r(&now, &nowTm);
  localtime_r(&finish, &finTm);
  char buf[24];
  if (nowTm.tm_yday != finTm.tm_yday || nowTm.tm_year != finTm.tm_year) {
    snprintf(buf, sizeof(buf), "%02d.%02d. %02d:%02d",
             finTm.tm_mday, finTm.tm_mon + 1, finTm.tm_hour, finTm.tm_min);
  } else {
    snprintf(buf, sizeof(buf), "%02d:%02d", finTm.tm_hour, finTm.tm_min);
  }
  return String(buf);
}

static float blendPrintProgress(const BambuStatus &status) {
  float pct = status.percent >= 0 ? (float)status.percent : -1.0f;
  float layerPct = -1.0f;
  if (status.layer >= 0 && status.totalLayers > 0) {
    // Mid-layer estimate: completed layers + half of current when only discrete layer index exists.
    float layer = (float)status.layer;
    float total = (float)status.totalLayers;
    layerPct = constrain(100.0f * layer / total, 0.0f, 100.0f);
    float floorPct = constrain(100.0f * max(0.0f, layer - 1.0f) / total, 0.0f, 100.0f);
    if (pct >= 0) {
      // Prefer mc_percent, but pull toward layer band so progress moves with layers too.
      float hi = max(layerPct, pct);
      float lo = min(floorPct, pct);
      pct = constrain(0.62f * pct + 0.38f * layerPct, lo, hi);
    } else {
      pct = layerPct;
    }
  }
  return pct;
}

static float layerProgressPercent(const BambuStatus &status) {
  if (status.layer >= 0 && status.totalLayers > 0)
    return constrain(100.0f * (float)status.layer / (float)status.totalLayers, 0.0f, 100.0f);
  if (status.percent >= 0) return (float)constrain(status.percent, 0, 100);
  return -1.0f;
}

static bool printStateIsActive(const String &state) {
  return state == "RUNNING" || state == "PREPARE" || state == "PAUSE" || state == "SLICING";
}

static bool printStateIsPrinting(const String &state) {
  return state == "RUNNING" || state == "PREPARE";
}

static void tickPrintProgressAnim() {
  if (activeScreen != DisplayScreen::Print || !printAnimHasStatus) return;
  uint32_t now = millis();
  if (printAnimLastMs && (int32_t)(now - printAnimLastMs) < 40) return;
  printAnimLastMs = now;

  float targetPct = blendPrintProgress(printAnimStatus);
  float targetLayer = layerProgressPercent(printAnimStatus);
  if (targetPct < 0) targetPct = printSmoothPct;
  if (targetLayer < 0) targetLayer = printSmoothLayerPct;

  // Between MQTT frames, ease progress forward using remaining time while printing.
  if (printAnimPrinting && printReportedPct >= 0 && printReportedEtaMin > 0) {
    float elapsedMin = (now - printReportMs) / 60000.0f;
    float rate = (100.0f - (float)printReportedPct) / (float)max(printReportedEtaMin, 1);
    float crept = (float)printReportedPct + rate * elapsedMin;
    // Don't race more than ~1.2pp ahead of last report before the next MQTT tick.
    crept = min(crept, (float)printReportedPct + 1.2f);
    if (printReportedLayer >= 0 && printReportedTotalLayers > 0) {
      float layerCeil = 100.0f * (float)printReportedLayer / (float)printReportedTotalLayers;
      crept = min(crept, layerCeil + 0.8f);
    }
    targetPct = max(targetPct, min(crept, 99.5f));
  }

  // Snappy ease — previous 0.18 felt sluggish on the panel.
  printSmoothPct += (targetPct - printSmoothPct) * 0.45f;
  if (targetLayer >= 0) printSmoothLayerPct += (targetLayer - printSmoothLayerPct) * 0.45f;

  uint32_t color = printAnimPrinting ? 0x35D078 : (printAnimStatus.state == "PAUSE" ? 0xF0A020 : 0x5B9BD5);
  if (printAnimStatus.state == "FAILED") color = 0xE06C75;
  printFlowPhaseMs = now;
  setFlowProgress(printProgressTrack, printProgressFill, printProgressFlow,
                  PRINT_PROGRESS_W, PRINT_PROGRESS_H, printSmoothPct, printAnimPrinting, color, now);
  setFlowProgress(printLayerTrack, printLayerFill, printLayerFlow,
                  PRINT_LAYER_W, PRINT_LAYER_H, printSmoothLayerPct,
                  printAnimPrinting, 0x5B9BD5, now + 400);

  if (printPercentLabel && printSmoothPct >= 0) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%.1f%%", printSmoothPct);
    lv_label_set_text(printPercentLabel, buf);
  }

  if (printEtaLabel && printReportedEtaMin >= 0) {
    int remSec = printReportedEtaMin * 60 - (int)((now - printReportMs) / 1000);
    if (remSec < 0) remSec = 0;
    if (!printAnimPrinting && printAnimStatus.state != "PAUSE") {
      // Keep static ETA text from last update path for idle/finish.
    } else {
      int mins = remSec / 60, secs = remSec % 60;
      String text;
      if (mins < 60) text = "ETA " + String(mins) + "m " + String(secs) + "s";
      else {
        int hours = mins / 60;
        mins = mins % 60;
        text = "ETA " + String(hours) + "h " + String(mins) + "m";
      }
      String finish = printFinishClockText(remSec);
      if (finish.length()) text += " | " + finish;
      lv_label_set_text(printEtaLabel, text.c_str());
    }
  }

  if (printProgressCapLabel && printAnimPrinting) {
    // Subtle caption pulse via layer hint.
    if (printReportedLayer >= 0 && printReportedTotalLayers > 0) {
      String cap = "PROGRESS | LAYER " + String(printReportedLayer) + "/" + String(printReportedTotalLayers);
      lv_label_set_text(printProgressCapLabel, cap.c_str());
    } else {
      lv_label_set_text(printProgressCapLabel, "PROGRESS | PRINTING");
    }
  }
}

static void buildPrintScreen(uint32_t bg) {
  printScreen = lv_obj_create(nullptr);
  lv_obj_set_size(printScreen, 480, 480);
  lv_obj_set_style_bg_color(printScreen, C(bg), 0);
  lv_obj_set_style_bg_opa(printScreen, LV_OPA_COVER, 0);
  lv_obj_clear_flag(printScreen, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = label(printScreen, "BAMBU A1", &lv_font_montserrat_20, C(0xFFFFFF));
  lv_obj_set_pos(title, 16, 8);
  printModeLabel = label(printScreen, "CLOUD", &lv_font_montserrat_12, C(0xA0A8B4));
  lv_obj_align(printModeLabel, LV_ALIGN_TOP_MID, 0, 14);
  printNetworkLabel = label(printScreen, "STARTING", &lv_font_montserrat_12, C(0xF2A93B));
  lv_obj_align(printNetworkLabel, LV_ALIGN_TOP_RIGHT, -16, 14);

  printStateLabel = label(printScreen, "IDLE", &lv_font_montserrat_32, C(0xFFFFFF));
  lv_obj_set_pos(printStateLabel, 20, 42);
  printPercentLabel = label(printScreen, "--%", &lv_font_montserrat_32, C(0x7EE6BD));
  lv_obj_align(printPercentLabel, LV_ALIGN_TOP_RIGHT, -20, 42);
  printStageLabel = label(printScreen, "WAITING", &lv_font_montserrat_16, C(0xA0A8B4));
  lv_obj_set_pos(printStageLabel, 20, 84);
  printEtaLabel = label(printScreen, "ETA --", &lv_font_montserrat_20, C(0xD7FBEF));
  lv_obj_set_pos(printEtaLabel, 20, 112);
  printSpeedLabel = label(printScreen, "SPEED --", &lv_font_montserrat_16, C(0xA0A8B4));
  lv_obj_align(printSpeedLabel, LV_ALIGN_TOP_RIGHT, -20, 116);

  printProgressCapLabel = label(printScreen, "PROGRESS", &lv_font_montserrat_14, C(0x929292));
  lv_obj_set_pos(printProgressCapLabel, 20, 150);
  makeFlowProgress(printScreen, PRINT_PROGRESS_X, PRINT_PROGRESS_Y, PRINT_PROGRESS_W, PRINT_PROGRESS_H, 0x35D078,
                   &printProgressTrack, &printProgressFill, &printProgressFlow);
  printPercentBar = printProgressTrack;

  printLayerLabel = label(printScreen, "LAYER -- / --", &lv_font_montserrat_16, C(0xF2F2F2));
  lv_obj_set_pos(printLayerLabel, 20, 204);
  makeFlowProgress(printScreen, PRINT_LAYER_X, PRINT_LAYER_Y, PRINT_LAYER_W, PRINT_LAYER_H, 0x5B9BD5,
                   &printLayerTrack, &printLayerFill, &printLayerFlow);
  printLayerBar = printLayerTrack;

  // Nozzle / bed first (print-critical), AMS humidity lower on the screen.
  lv_obj_t *nozzleCap = label(printScreen, "NOZZLE", &lv_font_montserrat_12, C(0x929292));
  lv_obj_set_pos(nozzleCap, 20, 252);
  printNozzleLabel = label(printScreen, "-- C", &lv_font_montserrat_14, C(0xF2F2F2));
  lv_obj_set_pos(printNozzleLabel, 90, 252);
  printNozzleBar = makePrintBar(printScreen, PRINT_NOZZLE_BAR_X, PRINT_NOZZLE_BAR_Y, PRINT_NOZZLE_BAR_W, PRINT_NOZZLE_BAR_H, 0xF0A020);
  lv_bar_set_range(printNozzleBar, 0, PRINT_NOZZLE_TEMP_MAX);
  printNozzleTargetMarker = lv_obj_create(printScreen);
  lv_obj_set_size(printNozzleTargetMarker, 3, PRINT_NOZZLE_BAR_H + 6);
  lv_obj_set_pos(printNozzleTargetMarker, PRINT_NOZZLE_BAR_X, PRINT_NOZZLE_BAR_Y - 3);
  lv_obj_set_style_bg_color(printNozzleTargetMarker, C(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(printNozzleTargetMarker, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(printNozzleTargetMarker, 0, 0);
  lv_obj_set_style_radius(printNozzleTargetMarker, 1, 0);
  lv_obj_set_style_pad_all(printNozzleTargetMarker, 0, 0);
  lv_obj_clear_flag(printNozzleTargetMarker, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(printNozzleTargetMarker, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t *bedCap = label(printScreen, "BED", &lv_font_montserrat_12, C(0x929292));
  lv_obj_set_pos(bedCap, 250, 252);
  printBedLabel = label(printScreen, "-- C", &lv_font_montserrat_14, C(0xF2F2F2));
  lv_obj_set_pos(printBedLabel, 300, 252);
  printBedBar = makePrintBar(printScreen, 250, 272, 210, 12, 0xE06C75);

  printPartFanLabel = label(printScreen, "PART --%", &lv_font_montserrat_14, C(0xA0A8B4));
  lv_obj_set_pos(printPartFanLabel, 20, 296);
  printPartFanBar = nullptr;
  printAuxFanLabel = label(printScreen, "AUX --%", &lv_font_montserrat_14, C(0xA0A8B4));
  lv_obj_set_pos(printAuxFanLabel, 250, 296);
  printAuxFanBar = nullptr;

  lv_obj_t *amsCap = label(printScreen, "AMS HUMIDITY", &lv_font_montserrat_14, C(0x929292));
  lv_obj_set_pos(amsCap, 20, 328);
  printAmsHumidityLabel = label(printScreen, "--%", &lv_font_montserrat_32, C(0xA0A8B4));
  lv_obj_set_pos(printAmsHumidityLabel, 20, 348);
  printAmsTempLabel = label(printScreen, "-- C", &lv_font_montserrat_20, C(0xA0A8B4));
  lv_obj_align(printAmsTempLabel, LV_ALIGN_TOP_RIGHT, -20, 360);
  printAmsBar = makePrintBar(printScreen, 20, 400, 440, 22, 0x35D078);
  lv_bar_set_range(printAmsBar, 0, 100);

  printPrinterPowerLabel = label(printScreen, "A1 --W", &lv_font_montserrat_12, C(0x6A7280));
  lv_obj_set_pos(printPrinterPowerLabel, 20, 424);
  printPrinterPowerBar = makePrintBar(printScreen, 20, 440, 200, 6, 0x5B9BD5);
  lv_bar_set_range(printPrinterPowerBar, 0, PRINT_PRINTER_POWER_MAX_W);

  printDryerPowerLabel = label(printScreen, "DRY --W", &lv_font_montserrat_12, C(0x6A7280));
  lv_obj_set_pos(printDryerPowerLabel, 250, 424);
  printDryerPowerBar = makePrintBar(printScreen, 250, 440, 210, 6, 0xF0A020);
  lv_bar_set_range(printDryerPowerBar, 0, PRINT_DRYER_POWER_MAX_W);

  printWifiLabel = label(printScreen, "WIFI --", &lv_font_montserrat_12, C(0xA0A8B4));
  lv_obj_set_pos(printWifiLabel, 20, 454);
  {
    const int totalW = PRINT_LINK_BAR_COUNT * PRINT_LINK_BAR_W + (PRINT_LINK_BAR_COUNT - 1) * PRINT_LINK_BAR_GAP;
    const int maxH = PRINT_LINK_BAR_HEIGHTS[PRINT_LINK_BAR_COUNT - 1];
    const int baseX = (480 - totalW) / 2;
    const int baseY = 480 - 16 - maxH;
    for (int i = 0; i < PRINT_LINK_BAR_COUNT; ++i) {
      lv_obj_t *bar = lv_obj_create(printScreen);
      printLinkBars[i] = bar;
      lv_obj_set_size(bar, PRINT_LINK_BAR_W, PRINT_LINK_BAR_HEIGHTS[i]);
      lv_obj_set_pos(bar, baseX + i * (PRINT_LINK_BAR_W + PRINT_LINK_BAR_GAP), baseY + (maxH - PRINT_LINK_BAR_HEIGHTS[i]));
      lv_obj_set_style_bg_color(bar, C(0x3A424C), 0);
      lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
      lv_obj_set_style_border_width(bar, 0, 0);
      lv_obj_set_style_radius(bar, 1, 0);
      lv_obj_set_style_pad_all(bar, 0, 0);
      lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }
  }
  printRefreshLabel = label(printScreen, "REF --", &lv_font_montserrat_12, C(0xA0A8B4));
  lv_obj_align(printRefreshLabel, LV_ALIGN_BOTTOM_RIGHT, -20, -16);
}

static DisplayViewHandler viewHandler = nullptr;

void displaySetViewHandler(DisplayViewHandler handler) {
  viewHandler = handler;
}

static void toggleView() {
  // Short tap switches AI usage <-> Bambu print. Used/remaining stays in the web UI.
  if (!viewHandler) {
    Serial.println("[touch][gesture] tap ignored (no view handler)");
    return;
  }
  bool ok = viewHandler("toggle");
  Serial.printf("[touch][gesture] tap -> screen toggle %s (now=%s)\n",
                ok ? "ok" : "failed",
                displayGetScreen() == DisplayScreen::Print ? "print" : "usage");
}

bool displaySetRemainingView(bool remaining) {
  availableView = remaining;
  Serial.printf("[display][api] view=%s\n", availableView ? "remaining" : "used");
  renderAll();
  return availableView;
}

bool displayToggleRemainingView() {
  return displaySetRemainingView(!availableView);
}

static void makeUsageRow(lv_obj_t *parent, uint8_t index, int x, int y, int width, int height) {
  lv_obj_t *row = lv_obj_create(parent);
  int rowHeight = matrixDesign ? max(70, height - 6) : telemetryDesign ? max(42, height - 2) : height;
  int contentX = (telemetryDesign || matrixDesign) ? 8 : 0;
  int contentWidth = width - contentX * 2;
  lv_obj_set_size(row, width, rowHeight); lv_obj_set_pos(row, x, y);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(row, 0, 0);
  lv_obj_set_style_pad_all(row, 0, 0); lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  const bool cursorRow = index < 2;
  const bool claudeRow = index >= 4;
  if (matrixDesign) {
    lv_obj_set_style_bg_color(row, C(cursorRow ? 0x0B1713 : claudeRow ? 0x140C0A : 0x0D1420), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, C(cursorRow ? 0x244D3F : claudeRow ? 0x8A4E3A : 0x2C405A), 0);
    lv_obj_set_style_radius(row, 10, 0);
  } else if (telemetryDesign) {
    lv_obj_set_style_bg_color(row, C(cursorRow ? 0x0B2119 : claudeRow ? 0x1A100C : 0x0D1725), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_40, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, C(cursorRow ? 0x1F5B46 : claudeRow ? 0x8A4E3A : 0x284563), 0);
    lv_obj_set_style_radius(row, 8, 0);
  }
  rows[index] = row;
  nameLabels[index] = label(row, rowNames[index].c_str(), &lv_font_montserrat_14, C(0xF5F7FA)); lv_obj_set_pos(nameLabels[index], contentX, matrixDesign ? 7 : telemetryDesign ? 1 : 0);
  statusLabels[index] = label(row, "WAITING", &lv_font_montserrat_12, C(0x8B939E));
  if (matrixDesign) lv_obj_set_pos(statusLabels[index], contentX, 26);
  else lv_obj_align(statusLabels[index], LV_ALIGN_TOP_RIGHT, -(78 + contentX), telemetryDesign ? 2 : 1);
  values[index] = label(row, "--%", &lv_font_montserrat_20, C(0xF5F7FA)); lv_obj_align(values[index], LV_ALIGN_TOP_RIGHT, -contentX, matrixDesign ? 5 : telemetryDesign ? -2 : -3);
  const int barH = matrixDesign ? 10 : telemetryDesign ? 9 : 9;
  bars[index] = lv_bar_create(row); lv_obj_set_size(bars[index], contentWidth, barH); lv_obj_set_pos(bars[index], contentX, matrixDesign ? 45 : telemetryDesign ? 20 : 18);
  lv_bar_set_range(bars[index], 0, 100); lv_obj_set_style_bg_color(bars[index], C(0x1C222A), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(bars[index], LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(bars[index], matrixDesign || telemetryDesign ? 3 : 5, LV_PART_MAIN);
  lv_obj_set_style_radius(bars[index], matrixDesign || telemetryDesign ? 3 : 5, LV_PART_INDICATOR);
  lv_obj_clear_flag(bars[index], LV_OBJ_FLAG_CLICKABLE);
  barWidths[index] = contentWidth; barOffsets[index] = contentX; markerY[index] = matrixDesign ? 43 : telemetryDesign ? 18 : 16;
  paceMarkers[index] = lv_obj_create(row); lv_obj_set_size(paceMarkers[index], 2, barH + 4); lv_obj_set_pos(paceMarkers[index], 0, markerY[index]);
  lv_obj_set_style_bg_color(paceMarkers[index], C(paceIndicatorColor), 0); lv_obj_set_style_bg_opa(paceMarkers[index], LV_OPA_COVER, 0);
  lv_obj_set_style_shadow_color(paceMarkers[index], C(paceIndicatorGlowColor), 0);
  lv_obj_set_style_shadow_width(paceMarkers[index], paceIndicatorGlow ? 8 : 0, 0);
  lv_obj_set_style_shadow_spread(paceMarkers[index], paceIndicatorGlow ? 2 : 0, 0);
  lv_obj_set_style_shadow_opa(paceMarkers[index], paceIndicatorGlow ? LV_OPA_70 : LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(paceMarkers[index], 0, 0); lv_obj_set_style_radius(paceMarkers[index], 1, 0); lv_obj_set_style_pad_all(paceMarkers[index], 0, 0);
  lv_obj_clear_flag(paceMarkers[index], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE); lv_obj_add_flag(paceMarkers[index], LV_OBJ_FLAG_HIDDEN);
  resetLabels[index] = label(row, "Waiting for usage data", &lv_font_montserrat_12, C(0x7A8490));
  if (matrixDesign) {
    lv_obj_set_width(resetLabels[index], contentWidth);
    lv_label_set_long_mode(resetLabels[index], LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(resetLabels[index], contentX, 60);
  } else lv_obj_set_pos(resetLabels[index], contentX, telemetryDesign ? max(31, rowHeight - 29) : max(30, height - 29));
}

static void makePaceRow(lv_obj_t *parent, uint8_t provider, int x, int y, int width, int height) {
  lv_obj_t *row = lv_obj_create(parent);
  int rowHeight = matrixDesign ? max(70, height - 6) : telemetryDesign ? max(42, height - 2) : height;
  lv_obj_set_size(row, width, rowHeight); lv_obj_set_pos(row, x, y);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(row, 0, 0); lv_obj_set_style_pad_all(row, 0, 0);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE); paceRows[provider] = row;
  if (matrixDesign) {
    lv_obj_set_style_bg_color(row, C(provider == 0 ? 0x0B1713 : 0x0D1420), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, C(provider == 0 ? 0x244D3F : 0x2C405A), 0);
    lv_obj_set_style_radius(row, 10, 0);
  } else if (telemetryDesign) {
    lv_obj_set_style_bg_color(row, C(provider == 0 ? 0x0B2119 : 0x0D1725), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_40, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, C(provider == 0 ? 0x1F5B46 : 0x284563), 0);
    lv_obj_set_style_radius(row, 8, 0);
  }
  lv_obj_t *topLine = lv_obj_create(row); lv_obj_set_size(topLine, width, 1); lv_obj_set_pos(topLine, 0, 0);
  lv_obj_set_style_bg_color(topLine, C((telemetryDesign || matrixDesign) ? (provider == 0 ? 0x35D078 : 0x7198C7) : 0x2A323C), 0); lv_obj_set_style_bg_opa(topLine, LV_OPA_COVER, 0); lv_obj_set_style_border_width(topLine, 0, 0); lv_obj_set_style_pad_all(topLine, 0, 0);
  lv_obj_clear_flag(topLine, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t *title = label(row, "LAST 30 MIN", &lv_font_montserrat_14, C(0xF5F7FA)); lv_obj_set_pos(title, (telemetryDesign || matrixDesign) ? 8 : 0, matrixDesign ? 9 : 5);
  paceValues[provider] = label(row, "WAITING", &lv_font_montserrat_14, C(0xF5F7FA)); lv_obj_align(paceValues[provider], LV_ALIGN_TOP_RIGHT, (telemetryDesign || matrixDesign) ? -8 : 0, matrixDesign ? 9 : 5);
  paceMeta[provider] = label(row, provider == 0 ? "TOKENS / 6 x 5 MIN" : "WEEKLY CHANGE / 6 x 5 MIN", &lv_font_montserrat_12, C(0x7A8490));
  lv_obj_set_pos(paceMeta[provider], (telemetryDesign || matrixDesign) ? 8 : 0, matrixDesign ? 32 : rowHeight - 18);
  int chartWidth = matrixDesign ? width - 16 : 142, gap = 4, columnWidth = (chartWidth - gap * 5) / 6;
  int chartX = matrixDesign ? 8 : width - chartWidth;
  paceChartBaseline[provider] = rowHeight - (matrixDesign ? 8 : 6);
  paceChartMaxHeight[provider] = constrain(rowHeight - (matrixDesign ? 58 : 32), 16, 46);
  for (uint8_t i = 0; i < 6; ++i) {
    paceColumns[provider][i] = lv_obj_create(row);
    lv_obj_set_size(paceColumns[provider][i], columnWidth, 2); lv_obj_set_pos(paceColumns[provider][i], chartX + i * (columnWidth + gap), paceChartBaseline[provider] - 2);
    lv_obj_set_style_bg_color(paceColumns[provider][i], C(provider == 0 ? 0x35D078 : 0x8295A8), 0);
    lv_obj_set_style_bg_opa(paceColumns[provider][i], LV_OPA_20, 0); lv_obj_set_style_border_width(paceColumns[provider][i], 0, 0);
    lv_obj_set_style_radius(paceColumns[provider][i], 3, 0); lv_obj_set_style_pad_all(paceColumns[provider][i], 0, 0);
    lv_obj_clear_flag(paceColumns[provider][i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  }
}

static void makeColumnMetric(lv_obj_t *parent, uint8_t index, int x, int y, int width, int height) {
  lv_obj_t *row = lv_obj_create(parent);
  lv_obj_set_size(row, width, height); lv_obj_set_pos(row, x, y);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(row, 0, 0); lv_obj_set_style_pad_all(row, 0, 0);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE); rows[index] = row;
  values[index] = label(row, "--%", &lv_font_montserrat_20, C(0xF2F2F2)); lv_obj_align(values[index], LV_ALIGN_TOP_MID, 0, 0);
  statusLabels[index] = label(row, "WAITING", &lv_font_montserrat_12, C(0x888888)); lv_obj_align(statusLabels[index], LV_ALIGN_TOP_MID, 0, 25);
  int columnWidth = min(42, max(24, width - 18));
  int columnHeight = max(110, height - 105);
  int columnX = (width - columnWidth) / 2, columnY = 45;
  bars[index] = lv_bar_create(row); lv_obj_set_size(bars[index], columnWidth, columnHeight); lv_obj_set_pos(bars[index], columnX, columnY);
  lv_bar_set_range(bars[index], 0, 100); lv_obj_set_style_bg_color(bars[index], C(0x20282A), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(bars[index], LV_OPA_COVER, LV_PART_MAIN); lv_obj_set_style_radius(bars[index], 7, LV_PART_MAIN); lv_obj_set_style_radius(bars[index], 7, LV_PART_INDICATOR);
  lv_obj_clear_flag(bars[index], LV_OBJ_FLAG_CLICKABLE);
  barWidths[index] = columnWidth; barHeights[index] = columnHeight; barOffsets[index] = columnX; barTops[index] = columnY; markerY[index] = 0;
  paceMarkers[index] = lv_obj_create(row); lv_obj_set_size(paceMarkers[index], columnWidth + 8, 3); lv_obj_set_pos(paceMarkers[index], columnX - 4, columnY);
  lv_obj_set_style_bg_color(paceMarkers[index], C(paceIndicatorColor), 0); lv_obj_set_style_bg_opa(paceMarkers[index], LV_OPA_COVER, 0);
  lv_obj_set_style_shadow_color(paceMarkers[index], C(paceIndicatorGlowColor), 0);
  lv_obj_set_style_shadow_width(paceMarkers[index], paceIndicatorGlow ? 8 : 0, 0); lv_obj_set_style_shadow_spread(paceMarkers[index], paceIndicatorGlow ? 2 : 0, 0);
  lv_obj_set_style_shadow_opa(paceMarkers[index], paceIndicatorGlow ? LV_OPA_70 : LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(paceMarkers[index], 0, 0); lv_obj_set_style_radius(paceMarkers[index], 1, 0); lv_obj_set_style_pad_all(paceMarkers[index], 0, 0);
  lv_obj_clear_flag(paceMarkers[index], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE); lv_obj_add_flag(paceMarkers[index], LV_OBJ_FLAG_HIDDEN);
  resetLabels[index] = label(row, "Waiting", &lv_font_montserrat_12, C(0x929292));
  lv_obj_set_width(resetLabels[index], max(30, width - 6)); lv_label_set_long_mode(resetLabels[index], LV_LABEL_LONG_WRAP);
  lv_obj_align(resetLabels[index], LV_ALIGN_TOP_MID, 0, columnY + columnHeight + 5);
  lv_obj_t *name = label(row, columnNames[index], &lv_font_montserrat_20, C(index < 3 ? 0x7EE6BD : 0x91B8E2));
  lv_obj_align(name, LV_ALIGN_BOTTOM_MID, 0, -2);
}

static void makeColumnPace(lv_obj_t *parent, uint8_t provider, int x, int y, int width, int height) {
  lv_obj_t *row = lv_obj_create(parent); lv_obj_set_size(row, width, height); lv_obj_set_pos(row, x, y);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(row, 0, 0); lv_obj_set_style_pad_all(row, 0, 0);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE); paceRows[provider] = row;
  lv_obj_t *title = label(row, "30M", &lv_font_montserrat_14, C(provider == 0 ? 0x7EE6BD : 0x91B8E2)); lv_obj_set_pos(title, 4, 1);
  paceValues[provider] = label(row, "WAITING", &lv_font_montserrat_12, C(0xF2F2F2)); lv_obj_align(paceValues[provider], LV_ALIGN_TOP_RIGHT, -4, 2);
  paceMeta[provider] = label(row, provider == 0 ? "TOKENS / 6 x 5 MIN" : "WEEKLY CHANGE / 6 x 5 MIN", &lv_font_montserrat_12, C(0x929292)); lv_obj_set_pos(paceMeta[provider], 4, 20);
  int chartWidth = width - 8, gap = 4, columnWidth = (chartWidth - gap * 5) / 6, chartX = 4;
  paceChartBaseline[provider] = height - 3; paceChartMaxHeight[provider] = max(8, height - 42);
  for (uint8_t i = 0; i < 6; ++i) {
    paceColumns[provider][i] = lv_obj_create(row);
    lv_obj_set_size(paceColumns[provider][i], columnWidth, 2); lv_obj_set_pos(paceColumns[provider][i], chartX + i * (columnWidth + gap), paceChartBaseline[provider] - 2);
    lv_obj_set_style_bg_color(paceColumns[provider][i], C(provider == 0 ? 0x35D078 : 0x7198C7), 0);
    lv_obj_set_style_bg_opa(paceColumns[provider][i], LV_OPA_20, 0); lv_obj_set_style_border_width(paceColumns[provider][i], 0, 0);
    lv_obj_set_style_radius(paceColumns[provider][i], 1, 0); lv_obj_set_style_pad_all(paceColumns[provider][i], 0, 0);
    lv_obj_clear_flag(paceColumns[provider][i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  }
}

static uint32_t providerAccent(uint8_t provider) {
  if (provider == 0) return 0xD97757;  // Claude
  if (provider == 1) return 0x7198C7;  // Codex
  return 0x35D078;                    // Cursor
}

static lv_obj_t *makeProviderPanel(const char *title, uint8_t provider, int y, int height, bool flat, int &innerX, int &innerWidth) {
  int panelX = telemetryDesign ? 8 : flat ? 4 : 8;
  int panelWidth = telemetryDesign ? 464 : flat ? 472 : 464;
  innerX = (flat || telemetryDesign) ? 8 : 14; innerWidth = panelWidth - innerX * 2;
  lv_obj_t *panel = lv_obj_create(lv_scr_act()); lv_obj_set_size(panel, panelWidth, height); lv_obj_set_pos(panel, panelX, y);
  lv_obj_set_style_pad_all(panel, 0, 0); lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE); lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE);
  if (telemetryDesign) {
    uint32_t bg = provider == 0 ? 0x140C0A : provider == 1 ? 0x070D16 : 0x06120E;
    uint32_t border = provider == 0 ? 0x8A4E3A : provider == 1 ? 0x355D86 : 0x28765A;
    lv_obj_set_style_bg_color(panel, C(bg), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_80, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, C(border), 0);
    lv_obj_set_style_radius(panel, 12, 0);
  } else if (flat) { lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(panel, 0, 0); }
  else panelStyle(panel);
  providerIcons[provider] = lv_img_create(panel);
  // Order: 0=Claude, 1=Codex, 2=Cursor (Claude reuses Codex glyph + orange tint).
  lv_img_set_src(providerIcons[provider], provider == 2 ? &cursorProviderIcon : &codexProviderIcon);
  lv_obj_set_pos(providerIcons[provider], innerX, 5);
  lv_obj_clear_flag(providerIcons[provider], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  if (provider == 2) {
    // Cursor artwork is very dark — partial white recolor keeps it visible.
    lv_obj_set_style_img_recolor(providerIcons[provider], C(0xFFFFFF), 0);
    lv_obj_set_style_img_recolor_opa(providerIcons[provider], 180, 0);
  } else if (provider == 0) {
    lv_obj_set_style_img_recolor(providerIcons[provider], C(0xD97757), 0);
    lv_obj_set_style_img_recolor_opa(providerIcons[provider], LV_OPA_COVER, 0);
  }
  providerTitleLabels[provider] = label(panel, title, &lv_font_montserrat_20, C(0xF5F7FA));
  lv_obj_set_pos(providerTitleLabels[provider], innerX + 25, 2);
  providerPlanLabels[provider] = label(panel, "", &lv_font_montserrat_12, C(0xC8F5E6));
  lv_obj_set_pos(providerPlanLabels[provider], innerX + 25 + (provider == 0 ? 96 : provider == 1 ? 84 : 98), 3);
  lv_obj_set_style_bg_color(providerPlanLabels[provider], C(provider == 0 ? 0x2E1C16 : 0x1A2E28), 0); lv_obj_set_style_bg_opa(providerPlanLabels[provider], LV_OPA_COVER, 0);
  lv_obj_set_style_pad_left(providerPlanLabels[provider], 8, 0); lv_obj_set_style_pad_right(providerPlanLabels[provider], 8, 0);
  lv_obj_set_style_pad_top(providerPlanLabels[provider], 3, 0); lv_obj_set_style_pad_bottom(providerPlanLabels[provider], 3, 0);
  lv_obj_set_style_radius(providerPlanLabels[provider], 10, 0); lv_obj_add_flag(providerPlanLabels[provider], LV_OBJ_FLAG_HIDDEN);
  providerStatusLabels[provider] = label(panel, "WAITING", &lv_font_montserrat_12, C(0x8B939E)); lv_obj_align(providerStatusLabels[provider], LV_ALIGN_TOP_RIGHT, -innerX, 6);
  lv_obj_t *divider = lv_obj_create(panel); lv_obj_set_size(divider, innerWidth, telemetryDesign ? 2 : 1); lv_obj_set_pos(divider, innerX, 28);
  lv_obj_set_style_bg_color(divider, C(telemetryDesign ? providerAccent(provider) : 0x2E3640), 0); lv_obj_set_style_bg_opa(divider, telemetryDesign ? LV_OPA_70 : LV_OPA_COVER, 0); lv_obj_set_style_border_width(divider, 0, 0); lv_obj_set_style_pad_all(divider, 0, 0);
  lv_obj_clear_flag(divider, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  return panel;
}

static lv_obj_t *makeMatrixPanel(const char *title, uint8_t provider, int x, int y, int width, int height, int &innerX, int &innerWidth) {
  lv_obj_t *panel = lv_obj_create(lv_scr_act());
  lv_obj_set_size(panel, width, height); lv_obj_set_pos(panel, x, y);
  lv_obj_set_style_bg_color(panel, C(provider == 0 ? 0x050B08 : 0x060912), 0);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(panel, 0, 0); lv_obj_set_style_radius(panel, 12, 0); lv_obj_set_style_pad_all(panel, 0, 0);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  innerX = 7; innerWidth = width - 14;
  lv_obj_t *rail = lv_obj_create(panel); lv_obj_set_size(rail, 4, 24); lv_obj_set_pos(rail, 0, 5);
  lv_obj_set_style_bg_color(rail, C(provider == 0 ? 0x35D078 : 0x7198C7), 0); lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(rail, 0, 0); lv_obj_set_style_radius(rail, 2, 0); lv_obj_set_style_pad_all(rail, 0, 0);
  lv_obj_clear_flag(rail, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  providerIcons[provider] = lv_img_create(panel);
  lv_img_set_src(providerIcons[provider], provider == 0 ? &cursorProviderIcon : &codexProviderIcon);
  lv_obj_set_pos(providerIcons[provider], 10, 8);
  lv_obj_clear_flag(providerIcons[provider], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  if (provider == 0) {
    lv_obj_set_style_img_recolor(providerIcons[provider], C(0xFFFFFF), 0);
    lv_obj_set_style_img_recolor_opa(providerIcons[provider], 180, 0);
  }
  providerTitleLabels[provider] = label(panel, title, &lv_font_montserrat_20, C(0xFFFFFF));
  lv_obj_set_pos(providerTitleLabels[provider], 35, 5);
  providerPlanLabels[provider] = label(panel, "", &lv_font_montserrat_12, C(0xD7FBEF));
  lv_obj_set_pos(providerPlanLabels[provider], provider == 0 ? 120 : 111, 7);
  lv_obj_set_style_bg_color(providerPlanLabels[provider], C(provider == 0 ? 0x173D33 : 0x1A3047), 0); lv_obj_set_style_bg_opa(providerPlanLabels[provider], LV_OPA_COVER, 0);
  lv_obj_set_style_pad_left(providerPlanLabels[provider], 5, 0); lv_obj_set_style_pad_right(providerPlanLabels[provider], 5, 0);
  lv_obj_set_style_pad_top(providerPlanLabels[provider], 2, 0); lv_obj_set_style_pad_bottom(providerPlanLabels[provider], 2, 0);
  lv_obj_set_style_radius(providerPlanLabels[provider], 7, 0); lv_obj_add_flag(providerPlanLabels[provider], LV_OBJ_FLAG_HIDDEN);
  providerStatusLabels[provider] = label(panel, "WAITING", &lv_font_montserrat_12, C(0x888888));
  lv_obj_set_pos(providerStatusLabels[provider], 10, 30);
  lv_obj_t *divider = lv_obj_create(panel); lv_obj_set_size(divider, width - 20, 1); lv_obj_set_pos(divider, 10, 47);
  lv_obj_set_style_bg_color(divider, C(provider == 0 ? 0x244D3F : 0x2C405A), 0); lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(divider, 0, 0); lv_obj_set_style_pad_all(divider, 0, 0);
  lv_obj_clear_flag(divider, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  return panel;
}

static lv_obj_t *makeColumnPanel(const char *title, uint8_t provider, int x, int y, int width, int height, int &innerX, int &innerWidth) {
  lv_obj_t *panel = lv_obj_create(lv_scr_act()); lv_obj_set_size(panel, width, height); lv_obj_set_pos(panel, x, y);
  lv_obj_set_style_bg_color(panel, C(provider == 0 ? 0x07140F : 0x08111D), 0); lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(panel, 0, 0); lv_obj_set_style_radius(panel, 0, 0); lv_obj_set_style_pad_all(panel, 0, 0);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  innerX = 6; innerWidth = width - 12;
  providerIcons[provider] = lv_img_create(panel);
  lv_img_set_src(providerIcons[provider], provider == 0 ? &cursorProviderIcon : &codexProviderIcon);
  lv_obj_set_pos(providerIcons[provider], 8, 7);
  lv_obj_clear_flag(providerIcons[provider], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  if (provider == 0) {
    lv_obj_set_style_img_recolor(providerIcons[provider], C(0xFFFFFF), 0);
    lv_obj_set_style_img_recolor_opa(providerIcons[provider], 180, 0);
  }
  providerTitleLabels[provider] = label(panel, title, &lv_font_montserrat_20, C(0xFFFFFF));
  lv_obj_set_pos(providerTitleLabels[provider], 33, 4);
  providerPlanLabels[provider] = label(panel, "", &lv_font_montserrat_12, C(0xD7FBEF));
  lv_obj_set_pos(providerPlanLabels[provider], provider == 0 ? 120 : 111, 6);
  lv_obj_set_style_bg_color(providerPlanLabels[provider], C(provider == 0 ? 0x173D33 : 0x1A3047), 0); lv_obj_set_style_bg_opa(providerPlanLabels[provider], LV_OPA_COVER, 0);
  lv_obj_set_style_pad_left(providerPlanLabels[provider], 5, 0); lv_obj_set_style_pad_right(providerPlanLabels[provider], 5, 0);
  lv_obj_set_style_pad_top(providerPlanLabels[provider], 2, 0); lv_obj_set_style_pad_bottom(providerPlanLabels[provider], 2, 0);
  lv_obj_set_style_radius(providerPlanLabels[provider], 7, 0); lv_obj_add_flag(providerPlanLabels[provider], LV_OBJ_FLAG_HIDDEN);
  providerStatusLabels[provider] = label(panel, "WAITING", &lv_font_montserrat_12, C(0x888888)); lv_obj_set_pos(providerStatusLabels[provider], 8, 29);
  return panel;
}

void displayBegin(const AppConfig &config) {
  availableView = config.displayAvailable;
  activeScreen = DisplayScreen::Usage;
  backgroundColorValue = config.backgroundColor;
  telemetryDesign = config.displayStyle == 2;
  matrixDesign = config.displayStyle == 3;
  columnDesign = config.displayStyle == 4;
  overpaceColor = config.overpaceColor;
  warningColor = config.warningColor;
  paceIndicatorColor = config.paceIndicatorColor;
  paceIndicatorGlowColor = config.paceIndicatorGlowColor;
  paceIndicatorGlow = config.paceIndicatorGlow;
  printAmsOkMax = config.shelly.okMax ? config.shelly.okMax : 32;
  printAmsGoodMax = config.shelly.goodMax ? config.shelly.goodMax : 40;
  printAmsWarnMax = config.shelly.warnMax ? config.shelly.warnMax : 45;
  // Bring up the board's independent GT911 bus before the RGB peripheral.
  // This also gives a useful boot-time probe even if LVGL never sees a press.
  touchBegin();
  // PWM backlight on GPIO 38 (5 kHz / 8-bit — 150 Hz was rejected by LEDC on S3).
  displaySetBrightness(config.brightness ? config.brightness : 85);
  gfx->begin(10000000); gfx->fillScreen(BLACK);
  lv_init(); drawMemory = (lv_color_t *)heap_caps_malloc(480 * 32 * sizeof(lv_color_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  lv_disp_draw_buf_init(&drawBuf, drawMemory, nullptr, 480 * 32);
  static lv_disp_drv_t displayDriver; lv_disp_drv_init(&displayDriver); displayDriver.hor_res = 480; displayDriver.ver_res = 480;
  displayDriver.flush_cb = flush; displayDriver.draw_buf = &drawBuf; lv_disp_drv_register(&displayDriver);
  static lv_indev_drv_t inputDriver; lv_indev_drv_init(&inputDriver); inputDriver.type = LV_INDEV_TYPE_POINTER;
  inputDriver.read_cb = readTouch; inputDriver.long_press_time = 900;
  touchInputDevice = lv_indev_drv_register(&inputDriver);
  touchLastCallbackMs = millis();
  Serial.printf("[touch][lvgl] Input device registration: %s\n", touchInputDevice ? "ready" : "FAILED");

  // Spec: pure black canvas, Montserrat stand-in for Barlow (same LVGL font family sizes).
  backgroundColorValue = 0x000000;
  lv_obj_set_style_bg_color(lv_scr_act(), C(0x000000), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);
  lv_obj_add_flag(lv_scr_act(), LV_OBJ_FLAG_CLICKABLE);
  columnDesign = false;
  matrixDesign = false;
  telemetryDesign = false;
  modeLabel = nullptr;  // no USED/REMAINING header in the new layout

  constexpr int kBlockY[3] = {12, 159, 305};
  constexpr int kDividerY[3] = {149, 295, 442};
  const char *titles[PROVIDER_COUNT] = {"Claude", "Codex", "Cursor"};
  lv_obj_t *scr = lv_scr_act();

  for (uint8_t p = 0; p < PROVIDER_COUNT; ++p) {
    const int by = kBlockY[p];
    // Logo slot 30×30 at x=20. Source is 18×18 — zoom from top-left so it does not
    // expand into the title (default pivot is center → overlap).
    providerIcons[p] = lv_img_create(scr);
    lv_img_set_src(providerIcons[p], p == 2 ? &cursorProviderIcon : &codexProviderIcon);
    lv_obj_set_pos(providerIcons[p], 20, by);
    lv_img_set_pivot(providerIcons[p], 0, 0);
    lv_img_set_zoom(providerIcons[p], 426);  // 18 → ~30
    lv_obj_clear_flag(providerIcons[p], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    if (p == 0) {
      lv_obj_set_style_img_recolor(providerIcons[p], C(kBarClaude), 0);
      lv_obj_set_style_img_recolor_opa(providerIcons[p], LV_OPA_COVER, 0);
    } else if (p == 2) {
      lv_obj_set_style_img_recolor(providerIcons[p], C(0xFFFFFF), 0);
      lv_obj_set_style_img_recolor_opa(providerIcons[p], 180, 0);
    }

    // Name: Montserrat 24 (28 overflows DRAM on this board). 6 px after 30 px logo → x=56.
    providerTitleLabels[p] = label(scr, titles[p], &lv_font_montserrat_24, C(0xFFFFFF));
    lv_obj_set_pos(providerTitleLabels[p], 56, by);

    providerPlanLabels[p] = label(scr, "", &lv_font_montserrat_14, C(0xE8ECF0));
    lv_obj_set_style_bg_color(providerPlanLabels[p], C(0x2A2F36), 0);
    lv_obj_set_style_bg_opa(providerPlanLabels[p], LV_OPA_COVER, 0);
    lv_obj_set_style_pad_left(providerPlanLabels[p], 8, 0);
    lv_obj_set_style_pad_right(providerPlanLabels[p], 8, 0);
    lv_obj_set_style_pad_top(providerPlanLabels[p], 3, 0);
    lv_obj_set_style_pad_bottom(providerPlanLabels[p], 3, 0);
    lv_obj_set_style_radius(providerPlanLabels[p], 8, 0);
    lv_obj_set_pos(providerPlanLabels[p], 200, by + 6);
    lv_obj_add_flag(providerPlanLabels[p], LV_OBJ_FLAG_HIDDEN);
    providerStatusLabels[p] = nullptr;

    creditsRing[p] = lv_obj_create(scr);
    lv_obj_remove_style_all(creditsRing[p]);
    lv_obj_set_size(creditsRing[p], 24, 24);
    lv_obj_set_pos(creditsRing[p], 280, by + 3);
    lv_obj_set_style_radius(creditsRing[p], LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(creditsRing[p], LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(creditsRing[p], 2, 0);
    lv_obj_set_style_border_color(creditsRing[p], C(kPctYellow), 0);
    lv_obj_set_style_pad_all(creditsRing[p], 0, 0);
    lv_obj_clear_flag(creditsRing[p], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(creditsRing[p], LV_OBJ_FLAG_HIDDEN);
    // Digit is a child of the ring so LV_ALIGN_CENTER keeps it truly centered.
    creditsLabels[p] = label(creditsRing[p], "0", &lv_font_montserrat_14, C(kPctYellow));
    lv_obj_set_style_pad_all(creditsLabels[p], 0, 0);
    lv_obj_align(creditsLabels[p], LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(creditsLabels[p], LV_OBJ_FLAG_HIDDEN);

    // Header uses ~30 px; first bar at +50 so it never clips the title/badge.
    // Second bar +44 per spec. Reset (barY+16) stays clear of next row (barY+44).
    const int row0Y = by + 50;
    const int row1Y = row0Y + 44;
    const int rowYs[2] = {row0Y, row1Y};
    for (uint8_t r = 0; r < 2; ++r) {
      uint8_t index = p * 2 + r;
      const int ry = rowYs[r];
      rows[index] = scr;
      // Label left of bar (x20); short labels (5H/WEEK/CUR/OTH) fit before bar x86.
      nameLabels[index] = label(scr, rowNames[index].c_str(), &lv_font_montserrat_16, C(0xA3ABB5));
      lv_obj_set_pos(nameLabels[index], 20, ry - 4);
      statusLabels[index] = nullptr;

      bars[index] = lv_bar_create(scr);
      lv_obj_set_size(bars[index], 296, 10);  // x 86..382
      lv_obj_set_pos(bars[index], 86, ry);
      lv_bar_set_range(bars[index], 0, 100);
      lv_obj_set_style_bg_color(bars[index], C(0x15181C), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(bars[index], LV_OPA_COVER, LV_PART_MAIN);
      lv_obj_set_style_border_width(bars[index], 1, LV_PART_MAIN);
      lv_obj_set_style_border_color(bars[index], C(0x4A515B), LV_PART_MAIN);
      lv_obj_set_style_radius(bars[index], 5, LV_PART_MAIN);
      lv_obj_set_style_radius(bars[index], 5, LV_PART_INDICATOR);
      lv_obj_set_style_bg_color(bars[index], C(barFillColor(index)), LV_PART_INDICATOR);
      lv_obj_clear_flag(bars[index], LV_OBJ_FLAG_CLICKABLE);
      barWidths[index] = 296;
      barOffsets[index] = 86;
      barHeights[index] = 10;
      barTops[index] = ry;
      markerY[index] = ry - 4;  // 18px marker, 4px overhang above/below 10px bar

      paceMarkerPads[index] = lv_obj_create(scr);
      lv_obj_set_size(paceMarkerPads[index], 8, 18);  // 2px black each side of 4px blue
      lv_obj_set_style_bg_color(paceMarkerPads[index], C(0x000000), 0);
      lv_obj_set_style_bg_opa(paceMarkerPads[index], LV_OPA_COVER, 0);
      lv_obj_set_style_border_width(paceMarkerPads[index], 0, 0);
      lv_obj_set_style_radius(paceMarkerPads[index], 0, 0);
      lv_obj_set_style_pad_all(paceMarkerPads[index], 0, 0);
      lv_obj_clear_flag(paceMarkerPads[index], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_flag(paceMarkerPads[index], LV_OBJ_FLAG_HIDDEN);

      paceMarkers[index] = lv_obj_create(scr);
      lv_obj_set_size(paceMarkers[index], 4, 18);
      lv_obj_set_style_bg_color(paceMarkers[index], C(0x8FD0FF), 0);
      lv_obj_set_style_bg_opa(paceMarkers[index], LV_OPA_COVER, 0);
      lv_obj_set_style_border_width(paceMarkers[index], 0, 0);
      lv_obj_set_style_radius(paceMarkers[index], 1, 0);
      lv_obj_set_style_pad_all(paceMarkers[index], 0, 0);
      lv_obj_clear_flag(paceMarkers[index], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_flag(paceMarkers[index], LV_OBJ_FLAG_HIDDEN);

      // Spec 26 px → Montserrat 24 (no 26 in build). Gap bar-end(382)→pct must stay free.
      values[index] = label(scr, "- %", &lv_font_montserrat_24, C(0xFFFFFF));
      lv_obj_set_pos(values[index], 390, ry - 10);

      resetLabels[index] = label(scr, "", &lv_font_montserrat_14, C(0xA3ABB5));
      lv_obj_set_pos(resetLabels[index], 250, ry + 16);
    }

    // Full-width hairline after each block (spec y 149/295/442).
    lv_obj_t *div = lv_obj_create(scr);
    lv_obj_set_size(div, 440, 1);
    lv_obj_set_pos(div, 20, kDividerY[p]);
    lv_obj_set_style_bg_color(div, C(0x2A2F36), 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(div, 0, 0);
    lv_obj_set_style_pad_all(div, 0, 0);
    lv_obj_clear_flag(div, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  }

  // Status footer below last divider (442) — keep clear of divider + last reset.
  networkLabel = label(scr, "…", &lv_font_montserrat_14, C(0xA3ABB5));
  lv_obj_set_pos(networkLabel, 20, 454);
  mqttStatusDot = lv_obj_create(scr);
  lv_obj_set_size(mqttStatusDot, 9, 9);
  lv_obj_set_style_radius(mqttStatusDot, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(mqttStatusDot, C(kStatusGreen), 0);
  lv_obj_set_style_bg_opa(mqttStatusDot, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(mqttStatusDot, 0, 0);
  lv_obj_set_style_pad_all(mqttStatusDot, 0, 0);
  lv_obj_clear_flag(mqttStatusDot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_pos(mqttStatusDot, 300, 458);
  mqttLinkBadge = label(scr, "MQTT OK, gerade eben", &lv_font_montserrat_14, C(kStatusGreen));
  lv_obj_set_style_bg_opa(mqttLinkBadge, LV_OPA_TRANSP, 0);
  lv_obj_set_style_pad_all(mqttLinkBadge, 0, 0);
  lv_obj_set_pos(mqttLinkBadge, 314, 454);

  Serial.println("[display] Layout: AI Usage v2 (Claude/Codex/Cursor blocks)");
  usageScreen = lv_scr_act();
  buildPrintScreen(0x000000);
  renderAll();
  refreshNetworkLabels();
}

static void touchHealAfterStall() {
  static uint32_t lastHealMs = 0;
  static uint32_t lastSeenStallCount = 0;
  static bool needHealAfterWifi = false;
  static bool wifiWasUp = true;
  uint32_t now = millis();
  const bool wifiUp = WiFi.status() == WL_CONNECTED && WiFi.localIP()[0] != 0;

  // While STA is down: remember that we must heal once after recovery.
  // Do NOT advance lastSeenStallCount here — that ate stalls and left touch dead.
  if (!wifiUp) {
    needHealAfterWifi = true;
    wifiWasUp = false;
    return;
  }
  if (!wifiWasUp) {
    needHealAfterWifi = true;
    wifiWasUp = true;
  }

  if (now - lastHealMs < 8000UL) return;

  const bool longNoFrame = touchPointFrames == 0
                             ? (now > 45000UL)
                             : (touchLastFrameMs && (now - touchLastFrameMs) > 30000UL);
  // I2C wedged with address still set: polls run but never get a ready frame.
  const bool silentBus = touchAddress && touchPolls > 200 &&
                         touchLastFrameMs && (now - touchLastFrameMs) > 45000UL;
  const bool newStall = loopWatchStallCount() > lastSeenStallCount;
  if (newStall) lastSeenStallCount = loopWatchStallCount();
  const bool forceAfterWifi = needHealAfterWifi;
  // Heal on long silence alone — requiring stall∧silence ate stalls during MQTT
  // reconnect storms and left GT911 dead until reboot.
  if (!forceAfterWifi && !silentBus && !longNoFrame && !newStall) return;

  needHealAfterWifi = false;
  lastHealMs = now;
  Serial.printf("[touch][gt911] Reprobe (%s)\n",
                forceAfterWifi ? "after wifi recovery"
                               : silentBus ? "silent bus"
                                           : longNoFrame ? "no touch frames"
                                                         : "after stall");
  touchAddress = 0;
  touchPressed = false;
  touchWasPressed = false;
  touchReadErrors = 0;
  touchLastProbeMs = now;
  // Full I2C bus reopen — GT911 often sticks after long WiFi/radio stalls.
  Wire.end();
  delay(20);
  pinMode(TOUCH_SDA, INPUT_PULLUP);
  pinMode(TOUCH_SCL, INPUT_PULLUP);
  Wire.begin(TOUCH_SDA, TOUCH_SCL);
  Wire.setClock(50000);
  Wire.setTimeOut(50);
  touchScanBus();
  if (touchProbe()) {
    touchWriteRegister(GT911_TOUCH_STATE, 0);
  }
}

void displayLoop() {
  lv_timer_handler();
  // Some LVGL builds register the input timer successfully but never schedule
  // its callback. Keep LVGL's complete pointer-event processing intact by
  // invoking that same public timer callback when it has been idle too long.
  uint32_t now = millis();
  if (touchInputDevice && now - touchLastCallbackMs >= 40) {
    touchFallbackReads++;
    lv_indev_read_timer_cb(touchInputDevice->driver->read_timer);
  }
  touchHealAfterStall();
  // Process the raw gesture only after LVGL has finished its input callback.
  // This avoids relying on object hit-testing and avoids changing the object
  // tree while LVGL is still reading the GT911 input device.
  if (touchPendingToggle) {
    touchPendingToggle = false;
    touchToggleEvents++; touchLastEventMs = millis(); touchLastEvent = "view toggled";
    toggleView();
  }
  tickPrintProgressAnim();
  // Gentle opacity pulse on waiting/stale usage bars (blur stand-in).
  {
    static uint32_t lastWaitPulseMs = 0;
    if (now - lastWaitPulseMs >= 80) {
      lastWaitPulseMs = now;
      const uint8_t phase = (now / 40) % 100;
      const lv_opa_t pulseOpa = phase < 50
        ? (lv_opa_t)(40 + phase)
        : (lv_opa_t)(140 - phase);
      for (uint8_t i = 0; i < METRIC_COUNT; ++i) {
        if (!bars[i] || lv_obj_has_flag(bars[i], LV_OBJ_FLAG_HIDDEN)) continue;
        if (!statusIsWaiting(rowStatus[i])) continue;
        lv_obj_set_style_bg_opa(bars[i], pulseOpa, LV_PART_INDICATOR);
      }
    }
  }
  if (sourcePulseUntilMs && (int32_t)(millis() - sourcePulseUntilMs) >= 0) {
    sourcePulseUntilMs = 0;
    refreshNetworkLabels();
  }
  if (millis() - lastStatusRefreshMs >= 1000) {
    lastStatusRefreshMs = millis();
    refreshNetworkLabels();
  }
  // Restzeit + Pace-Strich laufen weiter ohne neue MQTT-Nachricht.
  if (!lastLiveWindowMs || millis() - lastLiveWindowMs >= 30000UL) {
    lastLiveWindowMs = millis();
    if (activeScreen == DisplayScreen::Usage) {
      refreshLiveWindowTimes();
      for (uint8_t i = 0; i < METRIC_COUNT; ++i) if (bars[i]) renderMetric(i);
    }
  }
}
void displaySetBrightness(uint8_t value) {
  // Guition BL on GPIO38 is a simple enable: digital HIGH is full bright.
  // LEDC PWM (even at 100% duty) looked much dimmer on this panel.
  if (!backlightPwmReady) {
    pinMode(kBacklightPin, OUTPUT);
    backlightUsePwm = false;
    backlightPwmReady = true;
    Serial.println("[display] backlight digital GPIO38");
  }
  if (value > 0) {
    lastOnBrightness = constrain(value, 1, 100);
    displayBacklightOn = true;
    digitalWrite(kBacklightPin, HIGH);
  } else {
    displayBacklightOn = false;
    digitalWrite(kBacklightPin, LOW);
  }
}

bool displayTogglePower() {
  displaySetBrightness(displayBacklightOn ? 0 : lastOnBrightness);
  return displayBacklightOn;
}

bool displayIsOn() {
  return displayBacklightOn;
}

bool displayConsumeTouchActivity() {
  bool activity = touchActivityPending;
  touchActivityPending = false;
  return activity;
}

static lv_coord_t headerTextWidth(const char *text) {
  if (!text || !text[0]) return 0;
  return lv_txt_get_width(text, strlen(text), &lv_font_montserrat_12, 0, LV_TEXT_FLAG_NONE);
}

static String statusAgePhrase() {
  if (!latestUsageAtMs) return "gerade eben";
  uint32_t sec = (millis() - latestUsageAtMs) / 1000UL;
  if (sec < 60) return "gerade eben";
  uint32_t min = sec / 60UL;
  if (min < 60) return String("vor ") + String(min) + " min";
  uint32_t hours = min / 60UL;
  return String("vor ") + String(hours) + " h";
}

static void refreshMqttLinkBadge() {
  if (!mqttLinkBadge) return;
  String text;
  uint32_t color = kStatusGreen;
  if (!networkConnected) {
    text = String("Cache, ") + statusAgePhrase();
    color = kStatusRed;
  } else if (!mqttLinkConnected) {
    text = String("MQTT DOWN, ") + statusAgePhrase();
    color = kStatusRed;
  } else {
    text = String("MQTT OK, ") + statusAgePhrase();
    color = kStatusGreen;
  }
  lv_label_set_text(mqttLinkBadge, text.c_str());
  lv_obj_set_style_text_color(mqttLinkBadge, C(color), 0);
  lv_obj_set_style_bg_opa(mqttLinkBadge, LV_OPA_TRANSP, 0);
  lv_obj_update_layout(mqttLinkBadge);
  lv_coord_t tw = lv_obj_get_width(mqttLinkBadge);
  lv_obj_set_pos(mqttLinkBadge, 460 - tw, 454);
  if (mqttStatusDot) {
    lv_obj_set_style_bg_color(mqttStatusDot, C(color), 0);
    lv_obj_set_pos(mqttStatusDot, 460 - tw - 14, 458);
    lv_obj_clear_flag(mqttStatusDot, LV_OBJ_FLAG_HIDDEN);
  }
}

static void refreshNetworkLabels() {
  const String ipShown = !networkConnected ? String("WIFI LOST")
                       : (networkIpText.length() ? networkIpText : String("…"));
  networkAddress = networkConnected ? networkIpText : "";
  if (networkLabel) {
    lv_label_set_recolor(networkLabel, false);
    lv_label_set_text(networkLabel, ipShown.c_str());
    lv_obj_set_style_text_color(networkLabel, C(!networkConnected ? kStatusRed : 0xA3ABB5), 0);
    lv_obj_set_pos(networkLabel, 20, 454);
  }
  if (printNetworkLabel) {
    String printShown = networkIpText.length() ? networkIpText : ipShown;
    if (dataSourceText.length()) printShown = dataSourceText + " " + printShown;
    lv_label_set_recolor(printNetworkLabel, false);
    lv_label_set_text(printNetworkLabel, printShown.c_str());
    lv_obj_set_style_text_color(printNetworkLabel, C(!networkConnected ? kStatusRed : 0x45D597), 0);
  }
  refreshMqttLinkBadge();
  // Greyscale bars/values when link is bad — keep last numbers.
  if (activeScreen == DisplayScreen::Usage) {
    for (uint8_t i = 0; i < METRIC_COUNT; ++i) if (bars[i]) renderMetric(i);
  }
}

void displaySetNetwork(const String &text, bool connected) {
  networkIpText = text;
  networkConnected = connected;
  refreshNetworkLabels();
}

void displaySetDataSource(const char *source) {
  dataSourceText = source && source[0] ? String(source) : String();
  refreshNetworkLabels();
}

void displaySetMqttLink(bool connected) {
  if (mqttLinkConnected == connected) return;
  mqttLinkConnected = connected;
  refreshNetworkLabels();
}

void displayPulseDataSource() {
  sourcePulseUntilMs = millis() + 380;
  refreshNetworkLabels();
}

bool displaySetScreen(DisplayScreen screen) {
  if (screen == DisplayScreen::Print && !printScreen) return false;
  if (screen == DisplayScreen::Usage && !usageScreen) return false;
  lv_obj_t *target = screen == DisplayScreen::Print ? printScreen : usageScreen;
  activeScreen = screen;
  lv_scr_load(target);
  // RGB panel keeps the previous framebuffer until LVGL fully redraws the new
  // screen. Force a complete refresh so /api/view visually switches.
  lv_obj_invalidate(target);
  lv_refr_now(nullptr);
  Serial.printf("[display][screen] %s (act=%s)\n", screen == DisplayScreen::Print ? "print" : "usage",
                lv_scr_act() == printScreen ? "print" : lv_scr_act() == usageScreen ? "usage" : "other");
  if (screen == DisplayScreen::Usage) renderAll();
  return true;
}

DisplayScreen displayGetScreen() { return activeScreen; }

void displayUpdatePrint(const BambuStatus &status) {
  if (!printScreen) return;
  auto tempText = [](float current, float target) -> String {
    if (current < 0) return "-- C";
    String text = String(current, 0) + " C";
    if (target > 0) text += " / " + String(target, 0) + " C";
    return text;
  };
  auto etaText = [](int minutes) -> String {
    if (minutes < 0) return "ETA --";
    if (minutes < 60) return "ETA " + String(minutes) + "m 00s";
    int hours = minutes / 60, mins = minutes % 60;
    if (hours < 48) return "ETA " + String(hours) + "h " + String(mins) + "m";
    return "ETA " + String(hours / 24) + "d " + String(hours % 24) + "h";
  };
  auto tempBar = [](float current, float target) -> int {
    if (current < 0) return 0;
    float limit = target > 0 ? target : 100.0f;
    return constrain((int)lroundf(current * 100.0f / limit), 0, 100);
  };
  String state = status.state.length() ? status.state : "IDLE";
  uint32_t stateColor = 0xFFFFFF;
  if (state == "RUNNING" || state == "PREPARE") stateColor = 0x35D078;
  else if (state == "PAUSE" || state == "SLICING") stateColor = 0xF0A020;
  else if (state == "FAILED" || state == "FINISH") stateColor = state == "FAILED" ? 0xE06C75 : 0x5B9BD5;

  printAnimStatus = status;
  printAnimHasStatus = true;
  printAnimPrinting = printStateIsPrinting(state);
  printReportedPct = status.percent;
  printReportedEtaMin = status.remainingMinutes;
  printReportedLayer = status.layer;
  printReportedTotalLayers = status.totalLayers;
  printReportMs = millis();
  float blended = blendPrintProgress(status);
  float layerPctF = layerProgressPercent(status);
  if (blended >= 0) printSmoothPct = blended;
  if (layerPctF >= 0) printSmoothLayerPct = layerPctF;

  if (printModeLabel) lv_label_set_text(printModeLabel, status.mode == "cloud" ? "CLOUD" : "LOCAL");
  if (printStateLabel) {
    lv_label_set_text(printStateLabel, state.c_str());
    lv_obj_set_style_text_color(printStateLabel, C(stateColor), 0);
  }
  if (printPercentLabel) {
    if (blended >= 0) {
      char buf[16];
      snprintf(buf, sizeof(buf), "%.1f%%", blended);
      lv_label_set_text(printPercentLabel, buf);
    } else {
      lv_label_set_text(printPercentLabel, "--%");
    }
  }
  if (printStageLabel) {
    String stageText = "WAITING";
    if (!status.connected && status.active) stageText = status.status.length() ? status.status : "CONNECTING";
    else if (state == "RUNNING" || state == "PAUSE" || state == "PREPARE") {
      if (status.stage.length()) stageText = status.stage;
      else if (state == "RUNNING") stageText = "PRINTING";
      else stageText = state;
    } else if (state == "IDLE") stageText = "IDLE";
    else if (state == "FINISH") stageText = "FINISHED";
    else if (state == "FAILED") stageText = "FAILED";
    else if (status.stage.length()) stageText = status.stage;
    else stageText = state;
    lv_label_set_text(printStageLabel, stageText.c_str());
    lv_obj_set_style_text_color(printStageLabel, C(stateColor), 0);
  }
  if (printEtaLabel) {
    String eta = etaText(status.remainingMinutes);
    if (status.remainingMinutes >= 0) {
      String finish = printFinishClockText(status.remainingMinutes * 60);
      if (finish.length()) eta += " | " + finish;
    }
    lv_label_set_text(printEtaLabel, eta.c_str());
  }
  if (printSpeedLabel) {
    String speed = status.speedPercent >= 0 ? ("SPEED " + String(status.speedPercent) + "%") : "SPEED --";
    lv_label_set_text(printSpeedLabel, speed.c_str());
  }
  if (printProgressCapLabel) {
    // ASCII only — Montserrat on LVGL has no middle-dot glyph (showed as □).
    if (printAnimPrinting && status.layer >= 0 && status.totalLayers > 0)
      lv_label_set_text(printProgressCapLabel,
                        ("PROGRESS | LAYER " + String(status.layer) + "/" + String(status.totalLayers)).c_str());
    else if (printAnimPrinting)
      lv_label_set_text(printProgressCapLabel, "PROGRESS | PRINTING");
    else
      lv_label_set_text(printProgressCapLabel, "PROGRESS");
  }
  {
    uint32_t color = printAnimPrinting ? 0x35D078 : (state == "PAUSE" ? 0xF0A020 : 0x5B9BD5);
    if (state == "FAILED") color = 0xE06C75;
    setFlowProgress(printProgressTrack, printProgressFill, printProgressFlow,
                    PRINT_PROGRESS_W, PRINT_PROGRESS_H, printSmoothPct, printAnimPrinting, color, millis());
    setFlowProgress(printLayerTrack, printLayerFill, printLayerFlow,
                    PRINT_LAYER_W, PRINT_LAYER_H, printSmoothLayerPct, printAnimPrinting, 0x5B9BD5, millis() + 400);
  }
  if (printLayerLabel) {
    String layer = "LAYER -- / --";
    if (status.layer >= 0 && status.totalLayers >= 0) {
      layer = "LAYER " + String(status.layer) + " / " + String(status.totalLayers);
      if (status.totalLayers > 0) {
        float lp = 100.0f * (float)status.layer / (float)status.totalLayers;
        char buf[48];
        snprintf(buf, sizeof(buf), "LAYER %d / %d  (%.1f%%)", status.layer, status.totalLayers, lp);
        layer = buf;
      }
    } else if (status.layer >= 0) layer = "LAYER " + String(status.layer);
    lv_label_set_text(printLayerLabel, layer.c_str());
  }
  if (printNozzleLabel) lv_label_set_text(printNozzleLabel, tempText(status.nozzleTemp, status.nozzleTarget).c_str());
  if (printBedLabel) lv_label_set_text(printBedLabel, tempText(status.bedTemp, status.bedTarget).c_str());
  if (printNozzleBar) {
    int actual = status.nozzleTemp >= 0 ? constrain((int)lroundf(status.nozzleTemp), 0, PRINT_NOZZLE_TEMP_MAX) : 0;
    lv_bar_set_value(printNozzleBar, actual, LV_ANIM_OFF);
  }
  if (printNozzleTargetMarker) {
    if (status.nozzleTarget > 0) {
      int target = constrain((int)lroundf(status.nozzleTarget), 0, PRINT_NOZZLE_TEMP_MAX);
      int markerX = PRINT_NOZZLE_BAR_X + (target * PRINT_NOZZLE_BAR_W) / PRINT_NOZZLE_TEMP_MAX - 1;
      markerX = constrain(markerX, PRINT_NOZZLE_BAR_X, PRINT_NOZZLE_BAR_X + PRINT_NOZZLE_BAR_W - 3);
      lv_obj_set_pos(printNozzleTargetMarker, markerX, PRINT_NOZZLE_BAR_Y - 3);
      lv_obj_clear_flag(printNozzleTargetMarker, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(printNozzleTargetMarker, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (printBedBar) lv_bar_set_value(printBedBar, tempBar(status.bedTemp, status.bedTarget), LV_ANIM_OFF);
  if (printPartFanLabel) {
    String text = status.partFanPercent >= 0 ? ("PART " + String(status.partFanPercent) + "%") : "PART --%";
    lv_label_set_text(printPartFanLabel, text.c_str());
  }
  if (printAuxFanLabel) {
    String text = status.auxFanPercent >= 0 ? ("AUX " + String(status.auxFanPercent) + "%") : "AUX --%";
    lv_label_set_text(printAuxFanLabel, text.c_str());
  }
  if (printPartFanBar) lv_bar_set_value(printPartFanBar, status.partFanPercent >= 0 ? status.partFanPercent : 0, LV_ANIM_OFF);
  if (printAuxFanBar) lv_bar_set_value(printAuxFanBar, status.auxFanPercent >= 0 ? status.auxFanPercent : 0, LV_ANIM_OFF);
  {
    uint32_t color = 0xA0A8B4;
    int humidity = status.amsHumidity >= 0 ? constrain((int)lroundf(status.amsHumidity), 0, 100) : 0;
    if (status.amsHumidity >= 0) {
      if (status.amsHumidity < printAmsOkMax) color = 0x35D078;
      else if (status.amsHumidity < printAmsGoodMax) color = 0x9BE15D;
      else if (status.amsHumidity < printAmsWarnMax) color = 0xF0A020;
      else color = 0xE06C75;
    }
    if (printAmsHumidityLabel) {
      String text = status.amsHumidity >= 0 ? (String(status.amsHumidity, 0) + "%")
                                            : (status.amsStatus.length() ? status.amsStatus.substring(0, 12) : "--%");
      lv_label_set_text(printAmsHumidityLabel, text.c_str());
      lv_obj_set_style_text_color(printAmsHumidityLabel, C(color), 0);
    }
    if (printAmsTempLabel) {
      String text = status.amsTemperatureC >= -40 ? (String(status.amsTemperatureC, 1) + " C") : "-- C";
      lv_label_set_text(printAmsTempLabel, text.c_str());
      lv_obj_set_style_text_color(printAmsTempLabel, C(status.amsOk ? 0xF2F2F2 : 0xA0A8B4), 0);
    }
    if (printAmsBar) {
      lv_obj_set_style_bg_color(printAmsBar, C(color), LV_PART_INDICATOR);
      lv_bar_set_value(printAmsBar, status.amsHumidity >= 0 ? humidity : 0, LV_ANIM_OFF);
    }
  }
  {
    auto wattsText = [](float w) -> String {
      if (w < 0) return "--";
      if (w < 10.0f) return String(w, 1);
      return String((int)lroundf(w));
    };
    auto barValue = [](float w, int maxW) -> int {
      if (w < 0) return 0;
      return constrain((int)lroundf(w), 0, maxW);
    };
    auto barColor = [](float w, int maxW) -> uint32_t {
      if (w < 0) return 0x3A424C;
      float pct = w / (float)maxW;
      if (pct < 0.55f) return 0x5B9BD5;
      if (pct < 0.80f) return 0xF0A020;
      return 0xE06C75;
    };
    if (printPrinterPowerLabel) {
      lv_label_set_text(printPrinterPowerLabel, ("A1 " + wattsText(status.printerPowerW) + "W").c_str());
    }
    if (printPrinterPowerBar) {
      lv_obj_set_style_bg_color(printPrinterPowerBar, C(barColor(status.printerPowerW, PRINT_PRINTER_POWER_MAX_W)), LV_PART_INDICATOR);
      lv_bar_set_value(printPrinterPowerBar, barValue(status.printerPowerW, PRINT_PRINTER_POWER_MAX_W), LV_ANIM_OFF);
    }
    if (printDryerPowerLabel) {
      lv_label_set_text(printDryerPowerLabel, ("DRY " + wattsText(status.dryerPowerW) + "W").c_str());
    }
    if (printDryerPowerBar) {
      lv_obj_set_style_bg_color(printDryerPowerBar, C(barColor(status.dryerPowerW, PRINT_DRYER_POWER_MAX_W)), LV_PART_INDICATOR);
      lv_bar_set_value(printDryerPowerBar, barValue(status.dryerPowerW, PRINT_DRYER_POWER_MAX_W), LV_ANIM_OFF);
    }
  }
  if (printWifiLabel) {
    String wifi = "WIFI --";
    if (status.wifiSignalValid) {
      if (status.wifiSignal.length()) wifi = "WIFI " + status.wifiSignal;
      else wifi = "WIFI " + String(status.wifiRssi) + "dBm";
    }
    lv_label_set_text(printWifiLabel, wifi.c_str());
  }
  {
    int filled = 0;
    uint32_t color = 0xA0A8B4;
    if (status.linkQuality == "EXCELLENT") { filled = 5; color = 0x35D078; }
    else if (status.linkQuality == "GOOD") { filled = 4; color = 0x35D078; }
    else if (status.linkQuality == "FAIR") { filled = 3; color = 0xF0A020; }
    else if (status.linkQuality == "WEAK") { filled = 2; color = 0xE06C75; }
    else if (status.linkQuality == "POOR") { filled = 1; color = 0xE06C75; }
    else if (status.wifiSignalValid) {
      // Fallback from RSSI if label missing.
      if (status.wifiRssi >= -50) { filled = 5; color = 0x35D078; }
      else if (status.wifiRssi >= -60) { filled = 4; color = 0x35D078; }
      else if (status.wifiRssi >= -70) { filled = 3; color = 0xF0A020; }
      else if (status.wifiRssi >= -80) { filled = 2; color = 0xE06C75; }
      else { filled = 1; color = 0xE06C75; }
    }
    for (int i = 0; i < PRINT_LINK_BAR_COUNT; ++i) {
      if (!printLinkBars[i]) continue;
      lv_obj_set_style_bg_color(printLinkBars[i], C(i < filled ? color : 0x3A424C), 0);
    }
  }
  if (printRefreshLabel) {
    String refresh = "REF --";
    if (status.refreshIntervalMs > 0) {
      if (status.refreshHz >= 1.0f) refresh = "REF " + String(status.refreshHz, 1) + " Hz";
      else refresh = "REF " + String(status.refreshIntervalMs / 1000.0f, 1) + "s";
    } else if (status.connected) {
      refresh = "REF WAIT";
    }
    lv_label_set_text(printRefreshLabel, refresh.c_str());
  }
  if (activeScreen == DisplayScreen::Print) {
    lv_obj_invalidate(printScreen);
    lv_refr_now(nullptr);
  }
}

TouchDiagnostics displayGetTouchDiagnostics() {
  TouchDiagnostics diagnostics;
  diagnostics.controller = touchAddress ? "GT911" : touchPossibleGsl3680 ? "possible GSL3680" : "none";
  if (touchAddress) {
    if (touchStateReadErrors > 0 && touchStateReads == 0) diagnostics.status = "GT911 detected, but state reads fail";
    else if (touchPointFrames > 0) diagnostics.status = touchFallbackReads > 0 ? "Touch data received via LVGL fallback" : "Touch data received";
    else if (touchReadyFrames > 0) diagnostics.status = "Ready frames received, but no point data";
    else if (touchFallbackReads > 0) diagnostics.status = "GT911 polling active; no touch frame received yet";
    else diagnostics.status = "GT911 detected; no touch frame received yet";
  } else if (touchPossibleGsl3680) diagnostics.status = "No GT911; possible GSL3680 detected at 0x40";
  else if (touchBusDevices == "none") diagnostics.status = "No I2C device detected on touch bus";
  else diagnostics.status = "I2C device found, but no GT911 at 0x5D/0x14";
  diagnostics.busDevices = touchBusDevices;
  diagnostics.lastError = touchLastError;
  diagnostics.lastEvent = touchLastEvent;
  diagnostics.address = touchAddress;
  diagnostics.lastState = touchLastState;
  diagnostics.lastTouchCount = touchLastCount;
  diagnostics.rawWidth = touchRawWidth; diagnostics.rawHeight = touchRawHeight;
  diagnostics.rawX = touchRawX; diagnostics.rawY = touchRawY;
  diagnostics.displayX = touchX; diagnostics.displayY = touchY;
  diagnostics.callbackCalls = touchCallbackCalls;
  diagnostics.fallbackReads = touchFallbackReads;
  diagnostics.probeAttempts = touchProbeAttempts;
  diagnostics.polls = touchPolls;
  diagnostics.stateReads = touchStateReads;
  diagnostics.stateReadErrors = touchStateReadErrors;
  diagnostics.readyFrames = touchReadyFrames;
  diagnostics.pointFrames = touchPointFrames;
  diagnostics.acknowledgeErrors = touchAcknowledgeErrors;
  diagnostics.downEvents = touchDownEvents; diagnostics.upEvents = touchUpEvents;
  diagnostics.tapEvents = touchTapEvents; diagnostics.toggleEvents = touchToggleEvents;
  diagnostics.lastEventMs = touchLastEventMs;
  diagnostics.pressed = touchPressed;
  diagnostics.possibleGsl3680 = touchPossibleGsl3680;
  diagnostics.remainingView = availableView;
  return diagnostics;
}

const uint16_t *displayGetFramebuffer() {
  return gfx ? gfx->getFramebuffer() : nullptr;
}

void displayUpdate(const UsageSnapshot &codex, const UsageSnapshot &cursor, const UsageSnapshot &claude,
                   bool rotateSecondary, uint8_t warningPercent, uint8_t criticalPercent, uint16_t refreshSeconds) {
  (void)rotateSecondary;
  latestCodex = codex; latestCursor = cursor; latestClaude = claude;
  warningLevel = warningPercent; criticalLevel = criticalPercent;
  staleAfterSeconds = max((uint32_t)120, (uint32_t)refreshSeconds + 90);
  {
    uint32_t newest = 0;
    if (claude.receivedAtMs > newest) newest = claude.receivedAtMs;
    if (codex.receivedAtMs > newest) newest = codex.receivedAtMs;
    if (cursor.receivedAtMs > newest) newest = cursor.receivedAtMs;
    if (newest) latestUsageAtMs = newest;
  }
  refreshNetworkLabels();
  rowData[0] = claude.primary; rowData[1] = claude.secondary;
  rowStatus[0] = claude.status; rowStatus[1] = claude.status;
  rowData[2] = codex.primary; rowData[3] = codex.secondary;
  rowStatus[2] = codex.status; rowStatus[3] = codex.status;
  rowData[4] = cursor.primary; rowData[5] = cursor.secondary;
  rowStatus[4] = cursor.status; rowStatus[5] = cursor.status;
  refreshLiveWindowTimes();
  applyProviderPlanBadge(0, claude);
  applyProviderPlanBadge(1, codex);
  applyProviderPlanBadge(2, cursor);
  renderAll();
  refreshNetworkLabels();
  Serial.printf("[display] view=%s, Claude %.1f/%.1f, Codex %.1f/%.1f, Cursor %.1f/%.1f\n",
                availableView ? "remaining" : "used",
                claude.primary.usedPercent, claude.secondary.usedPercent,
                codex.primary.usedPercent, codex.secondary.usedPercent,
                cursor.primary.usedPercent, cursor.secondary.usedPercent);
}
