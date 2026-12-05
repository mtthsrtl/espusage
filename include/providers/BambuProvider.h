#pragma once
#include <Arduino.h>
#include "AppConfig.h"

struct BambuStatus {
  bool ok = false;
  bool connected = false;
  bool active = false;
  bool authDirty = false;
  bool needsVerifyCode = false;
  String status = "idle";
  String state;
  int percent = -1;
  int remainingMinutes = -1;
  float nozzleTemp = -1;
  float bedTemp = -1;
  float nozzleTarget = -1;
  float bedTarget = -1;
  int layer = -1;
  int totalLayers = -1;
  int speedPercent = -1;
  int stageId = -1;
  int partFanPercent = -1;
  int auxFanPercent = -1;
  int wifiRssi = 0;
  bool wifiSignalValid = false;
  float refreshHz = -1;
  uint32_t refreshIntervalMs = 0;
  uint32_t lastMessageMs = 0;
  String wifiSignal;
  String linkQuality;
  String stage;
  String fileName;
  String filament;
  String mode;
  // Optional AMS climate from Shelly BLU H&T (filled by main, not Bambu MQTT).
  bool amsOk = false;
  float amsHumidity = -1;
  float amsTemperatureC = -1;
  String amsStatus;
  // Optional local Shelly plug power (filled by main).
  float printerPowerW = -1;
  float dryerPowerW = -1;
};

class BambuClient {
 public:
  void configure(const BambuConfig &cfg);
  void setActive(bool active);
  void loop();
  BambuStatus snapshot() const;
  bool isActive() const { return wantActive; }
  bool takeAuthDirty();
  const BambuConfig &currentConfig() const { return config; }

 private:
  void connect();
  void disconnect();
  void requestPushAll();
  bool ensureCloudAuth(bool forceLogin);
  bool cloudLogin();
  bool cloudFetchUserId();
  bool cloudFillSerialIfNeeded();
  String cloudApiBase() const;
  void handleMessage(const char *topic, const uint8_t *payload, unsigned int length);
  static void mqttCallback(char *topic, byte *payload, unsigned int length);

  BambuConfig config;
  BambuStatus latest;
  bool wantActive = false;
  bool configured = false;
  bool authDirty = false;
  uint32_t lastConnectAttemptMs = 0;
  uint32_t connectBackoffMs = 5000;
  uint32_t lastPushAllMs = 0;
  uint32_t lastReportMs = 0;
  uint32_t lastCloudLoginAttemptMs = 0;
  uint8_t mqttFailStreak = 0;
  String clientId;
};
