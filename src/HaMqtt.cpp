#include "HaMqtt.h"
#include "BuildInfo.h"
#include "providers/HaUsage.h"
#include <PubSubClient.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <strings.h>
#include <string.h>

struct HaSensorMeta {
  const char *key;
  const char *name;
  const char *unit;
  const char *deviceClass;
  const char *stateClass;
  bool binary;
};

static const HaSensorMeta SENSOR_META[] = {
  {"ready", "Ready", nullptr, nullptr, nullptr, true},
  {"ip", "IP Address", nullptr, nullptr, nullptr, false},
  {"hostname", "Hostname", nullptr, nullptr, nullptr, false},
  {"uptime_ms", "Uptime", "ms", nullptr, "measurement", false},
  {"free_heap", "Free Heap", "B", nullptr, "measurement", false},
  {"rssi", "WiFi RSSI", "dBm", "signal_strength", "measurement", false},
  {"display_mode", "Display Mode", nullptr, nullptr, nullptr, false},
  {"display_on", "Display On", nullptr, nullptr, nullptr, true},
  {"refresh_seconds", "Refresh Interval", "s", nullptr, "measurement", false},
  {"usage_age_ms", "Usage Age", "ms", nullptr, "measurement", false},
  {"version", "Firmware Version", nullptr, nullptr, nullptr, false},

  {"cursor_ok", "Cursor OK", nullptr, nullptr, nullptr, true},
  {"cursor_status", "Cursor Status", nullptr, nullptr, nullptr, false},
  {"cursor_plan", "Cursor Plan", nullptr, nullptr, nullptr, false},
  {"cursor_updated", "Cursor Updated", nullptr, nullptr, nullptr, false},
  {"cursor_models_used_percent", "Cursor Models Used", "%", nullptr, "measurement", false},
  {"cursor_models_elapsed_percent", "Cursor Models Elapsed", "%", nullptr, "measurement", false},
  {"cursor_models_reset", "Cursor Models Reset", nullptr, nullptr, nullptr, false},
  {"cursor_other_used_percent", "Cursor Other Used", "%", nullptr, "measurement", false},
  {"cursor_other_elapsed_percent", "Cursor Other Elapsed", "%", nullptr, "measurement", false},
  {"cursor_other_reset", "Cursor Other Reset", nullptr, nullptr, nullptr, false},
  {"cursor_ondemand_used_percent", "Cursor On Demand Used", "%", nullptr, "measurement", false},
  {"cursor_ondemand_elapsed_percent", "Cursor On Demand Elapsed", "%", nullptr, "measurement", false},
  {"cursor_ondemand_used_amount", "Cursor On Demand Used Amount", nullptr, nullptr, "measurement", false},
  {"cursor_ondemand_limit_amount", "Cursor On Demand Limit", nullptr, nullptr, "measurement", false},
  {"cursor_ondemand_currency", "Cursor On Demand Currency", nullptr, nullptr, nullptr, false},
  {"cursor_ondemand_reset", "Cursor On Demand Reset", nullptr, nullptr, nullptr, false},
  {"cursor_30m_available", "Cursor 30m Available", nullptr, nullptr, nullptr, true},
  {"cursor_30m_partial", "Cursor 30m Partial", nullptr, nullptr, nullptr, true},
  {"cursor_30m_calls", "Cursor 30m Calls", nullptr, nullptr, "measurement", false},
  {"cursor_30m_tokenized_calls", "Cursor 30m Tokenized Calls", nullptr, nullptr, "measurement", false},
  {"cursor_30m_max_mode_calls", "Cursor 30m Max Mode Calls", nullptr, nullptr, "measurement", false},
  {"cursor_30m_tokens", "Cursor 30m Tokens", nullptr, nullptr, "measurement", false},
  {"cursor_30m_input_tokens", "Cursor 30m Input Tokens", nullptr, nullptr, "measurement", false},
  {"cursor_30m_output_tokens", "Cursor 30m Output Tokens", nullptr, nullptr, "measurement", false},
  {"cursor_30m_cache_read_tokens", "Cursor 30m Cache Read Tokens", nullptr, nullptr, "measurement", false},
  {"cursor_30m_cache_write_tokens", "Cursor 30m Cache Write Tokens", nullptr, nullptr, "measurement", false},
  {"cursor_30m_cost_cents", "Cursor 30m Cost", "¢", nullptr, "measurement", false},
  {"cursor_30m_top_model", "Cursor 30m Top Model", nullptr, nullptr, nullptr, false},
  {"cursor_30m_top_kind", "Cursor 30m Top Kind", nullptr, nullptr, nullptr, false},
  {"cursor_30m_status", "Cursor 30m Status", nullptr, nullptr, nullptr, false},

  {"codex_ok", "Codex OK", nullptr, nullptr, nullptr, true},
  {"codex_status", "Codex Status", nullptr, nullptr, nullptr, false},
  {"codex_plan", "Codex Plan", nullptr, nullptr, nullptr, false},
  {"codex_updated", "Codex Updated", nullptr, nullptr, nullptr, false},
  {"codex_credits", "Codex Credits", nullptr, nullptr, "measurement", false},
  {"codex_5h_used_percent", "Codex 5h Used", "%", nullptr, "measurement", false},
  {"codex_5h_elapsed_percent", "Codex 5h Elapsed", "%", nullptr, "measurement", false},
  {"codex_5h_reset", "Codex 5h Reset", nullptr, nullptr, nullptr, false},
  {"codex_weekly_used_percent", "Codex Weekly Used", "%", nullptr, "measurement", false},
  {"codex_weekly_elapsed_percent", "Codex Weekly Elapsed", "%", nullptr, "measurement", false},
  {"codex_weekly_reset", "Codex Weekly Reset", nullptr, nullptr, nullptr, false},
  {"codex_30m_available", "Codex 30m Available", nullptr, nullptr, nullptr, true},
  {"codex_30m_ready", "Codex 30m Ready", nullptr, nullptr, nullptr, true},
  {"codex_30m_samples", "Codex 30m Samples", nullptr, nullptr, "measurement", false},
  {"codex_30m_delta_pp", "Codex 30m Delta", "pp", nullptr, "measurement", false},
  {"codex_30m_status", "Codex 30m Status", nullptr, nullptr, nullptr, false},

  {"claude_ok", "Claude OK", nullptr, nullptr, nullptr, true},
  {"claude_status", "Claude Status", nullptr, nullptr, nullptr, false},
  {"claude_plan", "Claude Plan", nullptr, nullptr, nullptr, false},
  {"claude_updated", "Claude Updated", nullptr, nullptr, nullptr, false},
  {"claude_credits", "Claude Credits", nullptr, nullptr, "measurement", false},
  {"claude_5h_used_percent", "Claude 5h Used", "%", nullptr, "measurement", false},
  {"claude_5h_elapsed_percent", "Claude 5h Elapsed", "%", nullptr, "measurement", false},
  {"claude_5h_reset", "Claude 5h Reset", nullptr, nullptr, nullptr, false},
  {"claude_weekly_used_percent", "Claude Weekly Used", "%", nullptr, "measurement", false},
  {"claude_weekly_elapsed_percent", "Claude Weekly Elapsed", "%", nullptr, "measurement", false},
  {"claude_weekly_reset", "Claude Weekly Reset", nullptr, nullptr, nullptr, false},
  {"claude_30m_available", "Claude 30m Available", nullptr, nullptr, nullptr, true},
  {"claude_30m_ready", "Claude 30m Ready", nullptr, nullptr, nullptr, true},
  {"claude_30m_samples", "Claude 30m Samples", nullptr, nullptr, "measurement", false},
  {"claude_30m_delta_pp", "Claude 30m Delta", "pp", nullptr, "measurement", false},
  {"claude_30m_status", "Claude 30m Status", nullptr, nullptr, nullptr, false},
};

static AppConfig *cfg = nullptr;
static WiFiClient wifiClient;
static PubSubClient mqtt(wifiClient);
static bool discoveryDone = false;
static uint32_t lastDiscoveryMs = 0;
static bool discoveryPublishedThisBoot = false;
static uint32_t lastConnectAttemptMs = 0;
static AiUsageMqttHandler aiUsageHandler = nullptr;
static bool subscribedAiUsage = false;
static uint32_t connectedAtMs = 0;
static uint32_t connectAttempts = 0;
static uint32_t msgCount = 0;
static char lastTopic[96] = {};
// esp_status pattern: callback only stashes; main loop Takes/applies after mqtt.loop().
// Socket buffer 8192; parse/stash capped at 2048 (stack-safe).
static constexpr size_t kAiPayloadMax = 2048;
static char aiPendingPayload[3][kAiPayloadMax];
static uint16_t aiPendingLen[3] = {0, 0, 0};
static volatile uint8_t aiPendingMask = 0;
static constexpr uint32_t kReconnectMs = 3000;
static constexpr uint32_t kReconnectFailMs = 12000;  // back off when TCP to broker fails (rc=-2)
static uint32_t reconnectWaitMs = kReconnectMs;
static int lastMqttState = 0;
static bool lastTcpOk = false;
static int lastWifiStatus = 0;
static int lastRssi = 0;
static uint32_t lastFailMs = 0;
static char lastClientId[40] = {};
static char lastError[64] = "boot";
static char mqttPhase[24] = "init";

static const char *mqttStateName(int state) {
  switch (state) {
    case -4: return "CONNECTION_TIMEOUT";
    case -3: return "CONNECTION_LOST";
    case -2: return "CONNECT_FAILED";
    case -1: return "DISCONNECTED";
    case 0: return "CONNECTED";
    case 1: return "BAD_PROTOCOL";
    case 2: return "BAD_CLIENT_ID";
    case 3: return "UNAVAILABLE";
    case 4: return "BAD_CREDENTIALS";
    case 5: return "UNAUTHORIZED";
    default: return "UNKNOWN";
  }
}

static void setMqttError(const char *msg) {
  strncpy(lastError, msg ? msg : "", sizeof(lastError) - 1);
  lastError[sizeof(lastError) - 1] = 0;
}

static int aiIndexForKey(char key) {
  if (key == 'c') return 0;
  if (key == 'x') return 1;
  if (key == 'l') return 2;
  return -1;
}

static const char *aiNameForIndex(int idx) {
  if (idx == 0) return "cursor";
  if (idx == 1) return "codex";
  if (idx == 2) return "claude";
  return "";
}

static String nodeId() {
  String host = cfg && cfg->hostname.length() ? cfg->hostname : "espusage";
  host.replace(" ", "_");
  return host;
}

static String topicPrefix() {
  String prefix = cfg && cfg->mqtt.prefix.length() ? cfg->mqtt.prefix : "espusage";
  while (prefix.endsWith("/")) prefix.remove(prefix.length() - 1);
  return prefix + "/" + nodeId();
}

static String availabilityTopic() { return topicPrefix() + "/status"; }

static String stateTopic(const char *key) { return topicPrefix() + "/" + key; }

static char providerKeyFromName(const char *name) {
  if (!name) return 0;
  if (!strcasecmp(name, "cursor")) return 'c';
  if (!strcasecmp(name, "codex")) return 'x';
  if (!strcasecmp(name, "claude")) return 'l';
  return 0;
}

static void handleAiUsageMessage(char *topic, byte *payload, unsigned int length) {
  if (!topic || !payload) return;
  strncpy(lastTopic, topic, sizeof(lastTopic) - 1);
  lastTopic[sizeof(lastTopic) - 1] = 0;
  msgCount++;
  // Expected: ai-usage/<provider>/json — keep callback tiny (no JSON/NVS/LVGL).
  if (strncmp(topic, "ai-usage/", 9) != 0) return;
  const char *rest = topic + 9;
  const char *slash = strchr(rest, '/');
  if (!slash || strcmp(slash, "/json") != 0) return;
  char provider[24];
  size_t plen = (size_t)(slash - rest);
  if (plen == 0 || plen >= sizeof(provider)) return;
  memcpy(provider, rest, plen);
  provider[plen] = 0;
  char key = providerKeyFromName(provider);
  int idx = aiIndexForKey(key);
  if (idx < 0) return;
  // Truncate oversized payloads (esp_status style) — don't drop retain bursts.
  if (length >= kAiPayloadMax) length = kAiPayloadMax - 1;
  if (!length) return;
  memcpy(aiPendingPayload[idx], payload, length);
  aiPendingPayload[idx][length] = 0;
  aiPendingLen[idx] = (uint16_t)length;
  aiPendingMask |= (uint8_t)(1u << idx);
}

static void drainAiUsagePending() {
  if (!aiPendingMask || !aiUsageHandler) return;
  uint8_t mask = aiPendingMask;
  aiPendingMask = 0;
  for (int idx = 0; idx < 3; ++idx) {
    if (!(mask & (1u << idx))) continue;
    const char *provider = aiNameForIndex(idx);
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, aiPendingPayload[idx], aiPendingLen[idx]);
    if (err) {
      Serial.printf("[mqtt][ai] JSON parse fail %s: %s\n", provider, err.c_str());
      continue;
    }
    JsonObjectConst root = doc.as<JsonObjectConst>();
    if (root.isNull()) continue;
    UsageSnapshot snap;
    if (!haUsageApplyMqttJson(provider, root, snap)) {
      Serial.printf("[mqtt][ai] map miss %s\n", provider);
      continue;
    }
    Serial.printf("[mqtt][ai] %s ok=%d p=%.1f s=%.1f status=%s\n", provider, (int)snap.ok,
                  snap.primary.usedPercent, snap.secondary.usedPercent, snap.status.c_str());
    char key = providerKeyFromName(provider);
    if (key) aiUsageHandler(key, snap);
  }
}

static void subscribeAiUsage() {
  // QoS 0 + Broker-Retain (esp_status): Boot bekommt Retain sofort, ohne QoS1-Overhead.
  if (mqtt.subscribe("ai-usage/+/json", 0)) {
    subscribedAiUsage = true;
    Serial.println("[mqtt] subscribe ai-usage/+/json qos0");
  } else {
    subscribedAiUsage = false;
    Serial.println("[mqtt] subscribe ai-usage failed");
  }
}

static bool mqttReconnect() {
  if (!cfg || !cfg->mqtt.enabled || !cfg->mqtt.host.length()) return false;
  if (WiFi.status() != WL_CONNECTED) {
    setMqttError("wifi_not_connected");
    strncpy(mqttPhase, "wait_wifi", sizeof(mqttPhase) - 1);
    return false;
  }
  connectAttempts++;
  strncpy(mqttPhase, "connect", sizeof(mqttPhase) - 1);
  lastWifiStatus = (int)WiFi.status();
  lastRssi = WiFi.RSSI();
  // Clear half-open TCP (UniFi blips) without long blocking delay.
  if (mqtt.connected()) mqtt.disconnect();
  wifiClient.stop();
  const uint16_t port = cfg->mqtt.port ? cfg->mqtt.port : 1883;
  mqtt.setServer(cfg->mqtt.host.c_str(), port);
  // Unique client-id: hostname + efuse MAC (prevents session kick).
  String clientId = nodeId() + "-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  strncpy(lastClientId, clientId.c_str(), sizeof(lastClientId) - 1);
  lastClientId[sizeof(lastClientId) - 1] = 0;

  // TCP probe for diagnostics (separate short-lived client).
  {
    WiFiClient probe;
    probe.setTimeout(3);
    lastTcpOk = probe.connect(cfg->mqtt.host.c_str(), port);
    Serial.printf("[mqtt][dbg] tcp %s:%u %s rssi=%d wifi=%d auth=%s\n",
                  cfg->mqtt.host.c_str(), port, lastTcpOk ? "OK" : "FAIL",
                  lastRssi, lastWifiStatus, cfg->mqtt.user.length() ? "yes" : "no");
    probe.stop();
    if (!lastTcpOk) {
      lastMqttState = -2;
      lastFailMs = millis();
      lastConnectAttemptMs = lastFailMs;
      setMqttError("tcp_unreachable");
      strncpy(mqttPhase, "tcp_fail", sizeof(mqttPhase) - 1);
      subscribedAiUsage = false;
      reconnectWaitMs = kReconnectFailMs;
      Serial.println("[mqtt][dbg] skip MQTT handshake — broker TCP failed");
      return false;
    }
  }

  Serial.printf("[mqtt] connect %s:%u as %s\n", cfg->mqtt.host.c_str(), port, clientId.c_str());
  wifiClient.setTimeout(4);

  bool ok;
  // Availability LWT kept for HA discovery sensors; connect itself mirrors esp_status auth.
  String willTopic = availabilityTopic();
  if (cfg->mqtt.user.length()) {
    ok = mqtt.connect(clientId.c_str(), cfg->mqtt.user.c_str(), cfg->mqtt.password.c_str(),
                      willTopic.c_str(), 0, true, "offline");
  } else {
    ok = mqtt.connect(clientId.c_str(), willTopic.c_str(), 0, true, "offline");
  }
  lastConnectAttemptMs = millis();
  lastMqttState = mqtt.state();
  if (!ok) {
    lastFailMs = millis();
    char err[64];
    snprintf(err, sizeof(err), "mqtt_%s(rc=%d)", mqttStateName(lastMqttState), lastMqttState);
    setMqttError(err);
    strncpy(mqttPhase, "handshake_fail", sizeof(mqttPhase) - 1);
    Serial.printf("[mqtt] failed rc=%d (%s) tcp=ok rssi=%d\n", lastMqttState,
                  mqttStateName(lastMqttState), lastRssi);
    wifiClient.stop();
    subscribedAiUsage = false;
    // Keep discoveryPublishedThisBoot — do not re-flood HA discovery after each flap.
    reconnectWaitMs = kReconnectFailMs;
    return false;
  }
  Serial.printf("[mqtt] connected (rssi=%d auth=%s)\n", lastRssi,
                cfg->mqtt.user.length() ? "yes" : "no");
  setMqttError("ok");
  strncpy(mqttPhase, "online", sizeof(mqttPhase) - 1);
  lastMqttState = 0;
  reconnectWaitMs = kReconnectMs;
  connectedAtMs = millis();
  subscribedAiUsage = false;
  // Only re-run discovery once per boot; reconnect flaps used to re-publish 70+
  // retained configs and kill the socket on weak WiFi within seconds.
  discoveryDone = discoveryPublishedThisBoot;
  mqtt.publish(willTopic.c_str(), "online", true);
  subscribeAiUsage();
  return true;
}

static bool ensureConnected() {
  if (!cfg || !cfg->mqtt.enabled || !cfg->mqtt.host.length()) return false;
  if (WiFi.status() != WL_CONNECTED) return false;
  if (mqtt.connected()) {
    if (!subscribedAiUsage) subscribeAiUsage();
    return true;
  }
  uint32_t now = millis();
  // After TCP failures wait longer — back-to-back 3s blocks starved WiFi/UI.
  if (lastConnectAttemptMs && (int32_t)(now - lastConnectAttemptMs) < (int32_t)reconnectWaitMs) {
    strncpy(mqttPhase, "backoff", sizeof(mqttPhase) - 1);
    return false;
  }
  return mqttReconnect();
}

static bool publishDiscovery(const HaSensorMeta &meta) {
  String component = meta.binary ? "binary_sensor" : "sensor";
  String configTopic = "homeassistant/" + component + "/" + nodeId() + "/" + meta.key + "/config";
  JsonDocument doc;
  doc["name"] = meta.name;
  doc["unique_id"] = nodeId() + "_" + meta.key;
  doc["state_topic"] = stateTopic(meta.key);
  doc["availability_topic"] = availabilityTopic();
  doc["payload_available"] = "online";
  doc["payload_not_available"] = "offline";
  if (meta.binary) {
    doc["payload_on"] = "true";
    doc["payload_off"] = "false";
  } else {
    if (meta.unit) doc["unit_of_measurement"] = meta.unit;
    if (meta.deviceClass) doc["device_class"] = meta.deviceClass;
    if (meta.stateClass) doc["state_class"] = meta.stateClass;
  }
  JsonObject device = doc["device"].to<JsonObject>();
  device["identifiers"][0] = "espusage_" + nodeId();
  device["name"] = "ESP Usage (" + nodeId() + ")";
  device["model"] = "GUITION 4848S040";
  device["manufacturer"] = "ESP Usage";
  device["sw_version"] = BUILD_VERSION;
  String payload;
  serializeJson(doc, payload);
  bool ok = mqtt.publish(configTopic.c_str(), payload.c_str(), true);
  if (!ok) Serial.printf("[mqtt][ha] Discovery publish failed for %s (%u bytes)\n", meta.key, payload.length());
  return ok;
}

static void publishDiscoveryAll() {
  if (!cfg || !cfg->mqtt.discovery) {
    discoveryDone = true;
    discoveryPublishedThisBoot = true;
    return;
  }
  if (discoveryPublishedThisBoot) {
    discoveryDone = true;
    return;
  }
  for (const HaSensorMeta &meta : SENSOR_META) {
    if (!mqtt.connected()) return;
    if (!publishDiscovery(meta)) {
      Serial.println("[mqtt][ha] Discovery aborted — will retry next connect");
      return;
    }
    delay(15);
    for (int i = 0; i < 4 && mqtt.connected(); ++i) mqtt.loop();
  }
  discoveryDone = true;
  discoveryPublishedThisBoot = true;
  lastDiscoveryMs = millis();
  Serial.printf("[mqtt][ha] Discovery published (%u sensors)\n", (unsigned)(sizeof(SENSOR_META) / sizeof(SENSOR_META[0])));
}

static String valueToPayload(JsonVariantConst value) {
  if (value.isNull()) return "";
  if (value.is<bool>()) return value.as<bool>() ? "true" : "false";
  if (value.is<const char *>()) return String(value.as<const char *>());
  if (value.is<float>() || value.is<double>()) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.4g", value.as<double>());
    return String(buf);
  }
  String out;
  serializeJson(value, out);
  if (out.startsWith("\"") && out.endsWith("\"") && out.length() >= 2) out = out.substring(1, out.length() - 1);
  return out;
}

void haMqttBegin(AppConfig &config) {
  cfg = &config;
  // Match esp_status: large socket buffer, 30s keepalive, immediate first connect when WiFi up.
  mqtt.setBufferSize(8192);
  mqtt.setKeepAlive(30);
  mqtt.setSocketTimeout(4);
  mqtt.setCallback(handleAiUsageMessage);
  discoveryDone = false;
  discoveryPublishedThisBoot = false;
  subscribedAiUsage = false;
  lastConnectAttemptMs = 0;
  reconnectWaitMs = kReconnectMs;
  connectAttempts = 0;
  msgCount = 0;
  lastMqttState = -1;
  lastTcpOk = false;
  lastFailMs = 0;
  setMqttError("armed");
  strncpy(mqttPhase, "armed", sizeof(mqttPhase) - 1);
  // Defer first connect to haMqttLoop — avoids blocking setup/display bring-up.
  if (cfg->mqtt.enabled && cfg->mqtt.host.length() && WiFi.status() == WL_CONNECTED) {
    mqtt.setServer(cfg->mqtt.host.c_str(), cfg->mqtt.port ? cfg->mqtt.port : 1883);
    Serial.println("[mqtt] armed — first connect from loop");
  }
}

void haMqttConfigure(AppConfig &config) {
  cfg = &config;
  if (mqtt.connected()) mqtt.disconnect();
  wifiClient.stop();
  discoveryDone = false;
  subscribedAiUsage = false;
  lastConnectAttemptMs = 0;
}

void haMqttOnLinkDown() {
  if (mqtt.connected()) mqtt.disconnect();
  wifiClient.stop();
  subscribedAiUsage = false;
  connectedAtMs = 0;
  lastMqttState = -1;
  setMqttError("wifi_link_down");
  strncpy(mqttPhase, "wifi_down", sizeof(mqttPhase) - 1);
  // Keep discoveryPublishedThisBoot across WiFi blips.
  lastConnectAttemptMs = millis();
  Serial.println("[mqtt] link down — socket cleared");
}

void haMqttOnLinkUp() {
  lastConnectAttemptMs = 0;  // allow immediate reconnect
  subscribedAiUsage = false;
  setMqttError("wifi_link_up");
  strncpy(mqttPhase, "wifi_up", sizeof(mqttPhase) - 1);
  Serial.println("[mqtt] link up — reconnect armed");
}

void haMqttLoop() {
  if (!cfg || !cfg->mqtt.enabled || !cfg->mqtt.host.length()) return;
  // WiFi gate: never connect/spam without STA (esp_status §5).
  if (WiFi.status() != WL_CONNECTED) {
    strncpy(mqttPhase, "wait_wifi", sizeof(mqttPhase) - 1);
    return;
  }
  if (!mqtt.connected()) {
    if (connectedAtMs) {
      lastMqttState = mqtt.state();
      lastFailMs = millis();
      char err[64];
      snprintf(err, sizeof(err), "lost_%s(rc=%d)", mqttStateName(lastMqttState), lastMqttState);
      setMqttError(err);
      strncpy(mqttPhase, "lost", sizeof(mqttPhase) - 1);
      Serial.printf("[mqtt][dbg] connection lost rc=%d (%s)\n", lastMqttState, mqttStateName(lastMqttState));
      connectedAtMs = 0;
    }
    ensureConnected();
    return;
  }
  strncpy(mqttPhase, discoveryDone ? "online" : "discovery", sizeof(mqttPhase) - 1);
  // Drain retain bursts / multi-topic publishes in one tick.
  for (int i = 0; i < 32 && mqtt.connected(); ++i) mqtt.loop();
  drainAiUsagePending();
  // Let retain AI-usage settle before heavy discovery flood.
  if (!discoveryDone && connectedAtMs && (millis() - connectedAtMs) < 4000UL) return;
  if (!discoveryDone) publishDiscoveryAll();
}

void haMqttPublish(const UsageSnapshot &cursor, const UsageSnapshot &codex, const UsageSnapshot &claude,
                   const HaDeviceMeta &device) {
  if (!cfg || !cfg->mqtt.enabled || !cfg->mqtt.host.length()) return;
  if (!ensureConnected()) return;
  if (!discoveryDone) publishDiscoveryAll();

  JsonDocument sensors;
  haBuildSensors(sensors, cursor, codex, claude, device);
  JsonObject root = sensors.as<JsonObject>();
  uint16_t published = 0;
  for (JsonPair kv : root) {
    const char *key = kv.key().c_str();
    String payload = valueToPayload(kv.value());
    if (mqtt.publish(stateTopic(key).c_str(), payload.c_str(), true)) published++;
    mqtt.loop();
  }
  mqtt.publish(availabilityTopic().c_str(), "online", true);
  Serial.printf("[mqtt][ha] Published %u state topics\n", published);
}

void haMqttOnAiUsage(AiUsageMqttHandler handler) { aiUsageHandler = handler; }

void haMqttResubscribeAiUsage() {
  if (!mqtt.connected()) return;
  mqtt.unsubscribe("ai-usage/+/json");
  subscribedAiUsage = false;
  subscribeAiUsage();
}

bool haMqttConnected() { return mqtt.connected(); }
uint32_t haMqttMsgCount() { return msgCount; }
uint32_t haMqttConnectAttempts() { return connectAttempts; }
const char *haMqttLastTopic() { return lastTopic; }

void haMqttGetDebug(HaMqttDebug &out) {
  memset(&out, 0, sizeof(out));
  out.enabled = cfg && cfg->mqtt.enabled;
  out.configured = out.enabled && cfg->mqtt.host.length() > 0;
  out.connected = mqtt.connected();
  out.subscribed = subscribedAiUsage;
  out.discovery_done = discoveryDone;
  out.discovery_boot = discoveryPublishedThisBoot;
  out.auth_configured = cfg && cfg->mqtt.user.length() > 0;
  out.last_tcp_ok = lastTcpOk;
  out.last_state = out.connected ? 0 : lastMqttState;
  out.wifi_status = lastWifiStatus ? lastWifiStatus : (int)WiFi.status();
  out.rssi = lastRssi ? lastRssi : (WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0);
  out.port = cfg && cfg->mqtt.port ? cfg->mqtt.port : 1883;
  out.connect_attempts = connectAttempts;
  out.msg_count = msgCount;
  out.reconnect_wait_ms = reconnectWaitMs;
  const uint32_t now = millis();
  out.last_attempt_age_ms = lastConnectAttemptMs ? (now - lastConnectAttemptMs) : 0;
  out.connected_for_ms = (out.connected && connectedAtMs) ? (now - connectedAtMs) : 0;
  out.last_fail_age_ms = lastFailMs ? (now - lastFailMs) : 0;
  if (cfg) strncpy(out.host, cfg->mqtt.host.c_str(), sizeof(out.host) - 1);
  strncpy(out.client_id, lastClientId, sizeof(out.client_id) - 1);
  strncpy(out.last_topic, lastTopic, sizeof(out.last_topic) - 1);
  strncpy(out.last_error, lastError, sizeof(out.last_error) - 1);
  strncpy(out.phase, mqttPhase, sizeof(out.phase) - 1);
}
