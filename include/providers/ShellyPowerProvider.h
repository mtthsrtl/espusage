#pragma once
#include <Arduino.h>
#include "AppConfig.h"

struct ShellyPowerPlugStatus {
  float watts = -1;
  bool ok = false;
  bool online = false;
  int lastHttpCode = 0;
  String status = "idle";
  String source;  // "local" | "cloud"
  uint32_t receivedAtMs = 0;
};

struct ShellyPowerStatus {
  ShellyPowerPlugStatus printer;
  ShellyPowerPlugStatus dryer;
};

class ShellyPowerClient {
 public:
  void configure(const ShellyPowerConfig &powerCfg, const ShellyConfig &cloudCfg);
  void setActive(bool active);
  void loop();
  bool refreshNow();
  ShellyPowerStatus snapshot() const { return latest; }
  bool isActive() const { return wantActive; }

 private:
  enum class Target : uint8_t { Printer = 0, Dryer = 1 };
  bool fetchOne(Target target);
  bool fetchLocal(Target target, ShellyPowerPlugStatus &slot, const String &host, uint8_t channel, const char *tag);
  bool fetchCloud(Target target, ShellyPowerPlugStatus &slot, const String &deviceId, const char *tag);
  static String normalizeHost(String host);
  static String urlEncode(const String &value);

  ShellyPowerConfig config;
  ShellyConfig cloud;
  ShellyPowerStatus latest;
  bool wantActive = false;
  bool configured = false;
  Target nextTarget = Target::Printer;
  uint32_t lastFetchMs = 0;
  uint32_t printerBackoffMs = 2000;
  uint32_t dryerBackoffMs = 2000;
  uint32_t nextPrinterMs = 0;
  uint32_t nextDryerMs = 0;
  bool printerPreferLocal = true;
  bool dryerPreferLocal = true;
  uint32_t nextLocalRetryPrinterMs = 0;
  uint32_t nextLocalRetryDryerMs = 0;
};
