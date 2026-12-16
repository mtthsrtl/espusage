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

struct HaMqttDebug {
  bool enabled;
  bool configured;
  bool connected;
  bool subscribed;
  bool discovery_done;
  bool discovery_boot;
  bool auth_configured;
  bool last_tcp_ok;
  int last_state;
  int wifi_status;
  int rssi;
  uint16_t port;
  uint32_t connect_attempts;
  uint32_t msg_count;
  uint32_t reconnect_wait_ms;
  uint32_t last_attempt_age_ms;
  uint32_t connected_for_ms;
  uint32_t last_fail_age_ms;
  char host[48];
  char client_id[40];
  char last_topic[96];
  char last_error[64];
  char phase[24];
};

void haMqttGetDebug(HaMqttDebug &out);
