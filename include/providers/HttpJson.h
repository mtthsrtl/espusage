#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include "AppConfig.h"
bool getJson(const String &url, const ProviderConfig &cfg, bool verifyTls, JsonDocument &doc, String &error);
bool postJson(const String &url, const ProviderConfig &cfg, bool verifyTls, const String &body, JsonDocument &doc, String &error);

struct HttpDiagEntry {
  const char *label = "";
  int lastCode = 0;
  uint32_t lastMs = 0;
  char detail[96] = {};
};
void httpDiagReset();
void httpDiagRecord(const char *label, int code, const String &detail);
void httpDiagFill(JsonArray out);

// Global HTTPS cool-down after connection refused / hard transport failures.
// Prevents Cursor/Claude/Shelly from hammering a wedged WiFi socket pool.
bool httpTransportCoolingDown();
uint32_t httpTransportCooldownRemainingMs();
void httpTransportTrip(const char *reason);
void httpTransportClear();

