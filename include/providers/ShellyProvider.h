#pragma once
#include <Arduino.h>
#include "AppConfig.h"

struct ShellyStatus {
  bool ok = false;
  bool online = false;
  float humidity = -1;
  float temperatureC = -1;
  int batteryPercent = -1;
  String status = "idle";
  String updated;
  uint32_t receivedAtMs = 0;
};

class ShellyClient {
 public:
  void configure(const ShellyConfig &cfg);
  void setActive(bool active);
  void loop(bool verifyTls);
  ShellyStatus snapshot() const { return latest; }
  bool isActive() const { return wantActive; }

 private:
  bool fetch(bool verifyTls);

  ShellyConfig config;
  ShellyStatus latest;
  bool wantActive = false;
  bool configured = false;
  uint32_t lastFetchMs = 0;
};
