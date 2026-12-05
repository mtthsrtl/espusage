#pragma once
#include <Arduino.h>
#include "AppConfig.h"

struct ShellyStatus {
  bool ok = false;
  bool online = false;
  float humidity = -1;
  float temperatureC = -1;
  int batteryPercent = -1;
  int lastHttpCode = 0;
  String status = "idle";
  String updated;
  uint32_t receivedAtMs = 0;
};

class ShellyClient {
 public:
  void configure(const ShellyConfig &cfg);
  void setActive(bool active);
  void loop(bool verifyTls);
  bool refreshNow(bool verifyTls);
  ShellyStatus snapshot() const { return latest; }
  bool isActive() const { return wantActive; }

 private:
  bool fetch(bool verifyTls);
  static String urlEncode(const String &value);
  static String normalizeHost(String host);

  ShellyConfig config;
  ShellyStatus latest;
  bool wantActive = false;
  bool configured = false;
  uint32_t lastFetchMs = 0;
  uint32_t failBackoffMs = 5000;
};
