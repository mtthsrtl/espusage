#pragma once
#include "AppConfig.h"
#include "HaSensors.h"
#include "providers/UsageProvider.h"

// providerKey: 'c' cursor, 'x' codex, 'l' claude
using AiUsageMqttHandler = void (*)(char providerKey, const UsageSnapshot &snap);

void haMqttBegin(AppConfig &config);
void haMqttConfigure(AppConfig &config);
void haMqttLoop();
void haMqttPublish(const UsageSnapshot &cursor, const UsageSnapshot &codex, const UsageSnapshot &claude,
                   const HaDeviceMeta &device);
void haMqttOnAiUsage(AiUsageMqttHandler handler);
void haMqttResubscribeAiUsage();
bool haMqttConnected();
