#pragma once
#include "AppConfig.h"
#include "providers/UsageProvider.h"
#include <ArduinoJson.h>

bool haUsageConfigured(const AppConfig &cfg);
bool haUsageApplyDocument(JsonObjectConst root, UsageSnapshot &cursor, UsageSnapshot &codex,
                          UsageSnapshot &claude);
// One Home Assistant /api/template round-trip fills Cursor, Codex and Claude.
bool haUsageFetchAll(const AppConfig &cfg, UsageSnapshot &cursor, UsageSnapshot &codex,
                     UsageSnapshot &claude, String &error);
