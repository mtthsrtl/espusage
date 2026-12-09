#include "providers/HttpJson.h"
#include "LoopWatch.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <string.h>

static constexpr uint32_t HTTP_TRANSPORT_COOLDOWN_MS = 180000UL;
static uint32_t httpTransportCooldownUntilMs = 0;

bool httpTransportCoolingDown() {
  if (!httpTransportCooldownUntilMs) return false;
  if ((int32_t)(millis() - httpTransportCooldownUntilMs) >= 0) {
    httpTransportCooldownUntilMs = 0;
    return false;
  }
  return true;
}

uint32_t httpTransportCooldownRemainingMs() {
  if (!httpTransportCoolingDown()) return 0;
  return httpTransportCooldownUntilMs - millis();
}

void httpTransportTrip(const char *reason) {
  httpTransportCooldownUntilMs = millis() + HTTP_TRANSPORT_COOLDOWN_MS;
  Serial.printf("[http] Transport cool-down 3m (%s)\n", reason ? reason : "trip");
}

void httpTransportClear() {
  if (httpTransportCooldownUntilMs) Serial.println("[http] Transport cool-down cleared");
  httpTransportCooldownUntilMs = 0;
}

static const char *requestLabel(const String &url) {
  if (url.indexOf("chatgpt.com") >= 0) return "codex";
  if (url.indexOf("claude.ai") >= 0 || url.indexOf("api.anthropic.com") >= 0 || url.indexOf("platform.claude.com") >= 0)
    return "claude";
  if (url.indexOf("cursor.com") >= 0 || url.indexOf("cursor.sh") >= 0) return "cursor";
  return "adapter";
}

static bool isTransportError(int code) {
  return code == HTTPC_ERROR_CONNECTION_REFUSED || code == HTTPC_ERROR_CONNECTION_LOST ||
         code == HTTPC_ERROR_NOT_CONNECTED || code == HTTPC_ERROR_READ_TIMEOUT ||
         code == HTTPC_ERROR_SEND_PAYLOAD_FAILED || code == HTTPC_ERROR_SEND_HEADER_FAILED ||
         code == HTTPC_ERROR_TOO_LESS_RAM;
}

static bool isHardTransportFail(int code) {
  return code == HTTPC_ERROR_CONNECTION_REFUSED || code == HTTPC_ERROR_CONNECTION_LOST ||
         code == HTTPC_ERROR_NOT_CONNECTED || code == HTTPC_ERROR_TOO_LESS_RAM;
}

static HttpDiagEntry httpDiagSlots[4];

static HttpDiagEntry *httpDiagSlot(const char *label) {
  for (HttpDiagEntry &slot : httpDiagSlots) {
    if (slot.label && slot.label[0] && strcmp(slot.label, label) == 0) return &slot;
  }
  for (HttpDiagEntry &slot : httpDiagSlots) {
    if (!slot.label || !slot.label[0]) {
      slot.label = label;
      return &slot;
    }
  }
  return &httpDiagSlots[0];
}

void httpDiagReset() {
  for (HttpDiagEntry &slot : httpDiagSlots) {
    slot.label = "";
    slot.lastCode = 0;
    slot.lastMs = 0;
    slot.detail[0] = 0;
  }
}

void httpDiagRecord(const char *label, int code, const String &detail) {
  HttpDiagEntry *slot = httpDiagSlot(label);
  slot->label = label;
  slot->lastCode = code;
  slot->lastMs = millis();
  String trimmed = detail;
  trimmed.trim();
  if (trimmed.length() >= (int)sizeof(slot->detail)) trimmed = trimmed.substring(0, sizeof(slot->detail) - 1);
  strncpy(slot->detail, trimmed.c_str(), sizeof(slot->detail) - 1);
  slot->detail[sizeof(slot->detail) - 1] = 0;
}

void httpDiagFill(JsonArray out) {
  for (const HttpDiagEntry &slot : httpDiagSlots) {
    if (!slot.label || !slot.label[0] || !slot.lastMs) continue;
    JsonObject row = out.add<JsonObject>();
    row["provider"] = slot.label;
    row["last_code"] = slot.lastCode;
    row["age_ms"] = millis() - slot.lastMs;
    row["detail"] = slot.detail;
  }
}

static void breathe() {
  // Keep LVGL/web + FreeRTOS alive during long TLS work (was a common UI freeze).
  loopWatchPump();
}

static bool request(const String &method, const String &url, const ProviderConfig &cfg, bool verifyTls,
                    const String &body, JsonDocument &doc, String &error) {
  (void)verifyTls;
  if (!url.startsWith("https://")) { error = "HTTPS required"; return false; }
  const char *label = requestLabel(url);
  if (httpTransportCoolingDown()) {
    error = "transport cooldown";
    httpDiagRecord(label, -102, error);
    return false;
  }
  // Prefer one quick fail on hard refuse; second try only for lost/timeout.
  // Long retries previously starved the board into UI freezes / WDT soft stalls.
  const uint8_t maxAttempts = 2;

  // Heap-allocate the TLS client — stack-local WiFiClientSecure was a common
  // overflow source inside the 8 KB Arduino loop task during multi-provider refresh.
  WiFiClientSecure *secureClient = new WiFiClientSecure();
  if (!secureClient) {
    error = "TLS client alloc failed";
    httpDiagRecord(label, -100, error);
    return false;
  }

  for (uint8_t attempt = 1; attempt <= maxAttempts; ++attempt) {
    breathe();
    // ESP32 has no maintained CA bundle in this firmware. Strict TLS needs a
    // custom CA in a future release; never downgrade a public request to HTTP.
    secureClient->setInsecure();
    const bool claudeHost = strcmp(label, "claude") == 0;
    // Fail-fast TLS: short hangs keep touch/UI alive on weak UniFi links.
    secureClient->setHandshakeTimeout(claudeHost ? 8 : 5);
    secureClient->setTimeout(claudeHost ? 8 : 5);
    HTTPClient http;
    if (!http.begin(*secureClient, url)) {
      error = "connection setup failed";
      httpDiagRecord(label, -101, error);
      delete secureClient;
      return false;
    }
    http.setConnectTimeout(claudeHost ? 4000 : 3000);
    http.setTimeout(claudeHost ? 8000 : 5000);
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    const bool claudeOauth = url.indexOf("api.anthropic.com/api/oauth/") >= 0;
    http.setUserAgent(claudeOauth ? "claude-code/2.0.0" : "ESPUsage/1.0");
    http.addHeader("Accept", "application/json");
    // Avoid gzip/br bodies — ESP HTTPClient + ArduinoJson stream parse often
    // yields DeserializationError::InvalidInput on compressed Anthropic replies.
    http.addHeader("Accept-Encoding", "identity");
    http.addHeader("Connection", "close");
    if (url.indexOf("api2.cursor.sh/aiserver.v1.DashboardService/") >= 0)
      http.addHeader("Connect-Protocol-Version", "1");
    if (url.startsWith("https://cursor.com/api/dashboard/")) {
      http.addHeader("Origin", "https://cursor.com");
      http.addHeader("Referer", "https://cursor.com/dashboard");
    }
    if (url.indexOf("claude.ai") >= 0) {
      http.addHeader("Origin", "https://claude.ai");
      http.addHeader("Referer", "https://claude.ai/settings/usage");
    }
    if (claudeOauth) {
      http.addHeader("anthropic-beta", "oauth-2025-04-20");
      http.addHeader("anthropic-version", "2023-06-01");
    }
    if (cfg.token.length()) http.addHeader("Authorization", "Bearer " + cfg.token);
    if (cfg.accountId.length() && url.indexOf("chatgpt.com") >= 0) http.addHeader("ChatGPT-Account-Id", cfg.accountId);
    if (cfg.session.length()) http.addHeader("Cookie", cfg.session);
    int code;
    if (method == "POST") { http.addHeader("Content-Type", "application/json"); code = http.POST(body); }
    else code = http.GET();
    if (code < 0) {
      String detail = HTTPClient::errorToString(code);
      error = "transport " + String(code) + ": " + detail;
      Serial.printf("[http][%s] Transport error %d (%s), attempt %u/%u heap=%u\n",
                    label, code, detail.c_str(), attempt, maxAttempts, (unsigned)ESP.getFreeHeap());
      http.end();
      secureClient->stop();
      // Hard refuse / lost rarely recovers next ms — skip 2nd attempt and cool down globally.
      const bool hardFail = isHardTransportFail(code);
      if (hardFail) httpTransportTrip(label);
      if (attempt < maxAttempts && isTransportError(code) && !hardFail) {
        delay(150u * attempt);
        breathe();
        continue;
      }
      httpDiagRecord(label, code, error);
      delete secureClient;
      return false;
    }
    if (code < 200 || code >= 300) {
      error = "HTTP " + String(code);
      Serial.printf("[http][%s] HTTP %d\n", label, code);
      httpDiagRecord(label, code, error);
      http.end();
      secureClient->stop();
      delete secureClient;
      return false;
    }
    // Prefer a full buffered body over streaming; chunked Anthropic responses
    // frequently confuse ArduinoJson's stream reader on ESP32.
    String payload = http.getString();
    http.end();
    secureClient->stop();
    payload.trim();
    if (!payload.length()) {
      error = "empty JSON body";
      Serial.printf("[http][%s] Empty body on HTTP %d, attempt %u/%u\n", label, code, attempt, maxAttempts);
      if (attempt < maxAttempts) { delay(200); breathe(); continue; }
      httpDiagRecord(label, code, error);
      delete secureClient;
      return false;
    }
    doc.clear();
    DeserializationError parse = deserializeJson(doc, payload);
    if (parse) {
      error = String("invalid JSON: ") + parse.c_str();
      String head = payload.substring(0, payload.length() < 80 ? payload.length() : 80);
      head.replace('\n', ' ');
      Serial.printf("[http][%s] JSON parse %s, bytes=%u, head=%.80s\n",
                    label, parse.c_str(), (unsigned)payload.length(), head.c_str());
      payload = "";
      if (attempt < maxAttempts) { delay(200); breathe(); continue; }
      httpDiagRecord(label, code, error);
      delete secureClient;
      return false;
    }
    payload = "";
    if (attempt > 1) Serial.printf("[http][%s] Retry succeeded\n", label);
    httpTransportClear();
    httpDiagRecord(label, code, "ok");
    delete secureClient;
    breathe();
    return true;
  }
  httpDiagRecord(label, -1, error.length() ? error : "request failed");
  delete secureClient;
  return false;
}
bool getJson(const String &u, const ProviderConfig &c, bool t, JsonDocument &d, String &e) { return request("GET",u,c,t,"",d,e); }
bool postJson(const String &u, const ProviderConfig &c, bool t, const String &b, JsonDocument &d, String &e) { return request("POST",u,c,t,b,d,e); }
