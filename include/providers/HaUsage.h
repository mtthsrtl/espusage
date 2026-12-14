#pragma once
#include "AppConfig.h"
#include "providers/UsageProvider.h"
#include <ArduinoJson.h>

bool haUsageConfigured(const AppConfig &cfg);
bool haUsageApplyDocument(JsonObjectConst root, UsageSnapshot &cursor, UsageSnapshot &codex,
                          UsageSnapshot &claude);
// Map one ai-usage/<provider>/json object (MQTT retain feed from HA).
bool haUsageApplyMqttJson(const char *provider, JsonObjectConst root, UsageSnapshot &out);
// One Home Assistant /api/template round-trip fills Cursor, Codex and Claude.
bool haUsageFetchAll(const AppConfig &cfg, UsageSnapshot &cursor, UsageSnapshot &codex,
                     UsageSnapshot &claude, String &error);
