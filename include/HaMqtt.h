#pragma once
#include "AppConfig.h"
#include "HaSensors.h"
#include "providers/UsageProvider.h"

// providerKey: 'c' cursor, 'x' codex, 'l' claude
using AiUsageMqttHandler = void (*)(char providerKey, const UsageSnapshot &snap);

void haMqttBegin(AppConfig &config);
void haMqttConfigure(AppConfig &config);
void haMqttLoop();
void haMqttOnLinkDown();  // WiFi lost — drop half-open broker socket
void haMqttOnLinkUp();    // WiFi back — reconnect ASAP
void haMqttPublish(const UsageSnapshot &cursor, const UsageSnapshot &codex, const UsageSnapshot &claude,
                   const HaDeviceMeta &device);
void haMqttOnAiUsage(AiUsageMqttHandler handler);
void haMqttResubscribeAiUsage();
bool haMqttConnected();
uint32_t haMqttMsgCount();
uint32_t haMqttConnectAttempts();
const char *haMqttLastTopic();
