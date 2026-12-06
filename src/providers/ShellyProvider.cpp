#include "providers/ShellyProvider.h"
#include "providers/HttpJson.h"
#include "LoopWatch.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <ctype.h>

String ShellyClient::urlEncode(const String &value) {
  String out;
  out.reserve(value.length() * 3);
  const char *hex = "0123456789ABCDEF";
  for (size_t i = 0; i < value.length(); ++i) {
    uint8_t c = (uint8_t)value[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[(c >> 4) & 0x0F];
      out += hex[c & 0x0F];
    }
  }
  return out;
}

String ShellyClient::normalizeHost(String host) {
  host.trim();
  if (host.startsWith("https://")) host.remove(0, 8);
  if (host.startsWith("http://")) host.remove(0, 7);
  while (host.endsWith("/")) host.remove(host.length() - 1);
  int slash = host.indexOf('/');
  if (slash > 0) host = host.substring(0, slash);
  return host;
}

void ShellyClient::configure(const ShellyConfig &cfg) {
  config = cfg;
  configured = true;
  if (!config.deviceId.length()) config.deviceId = "XB137192906598743";
  if (!config.pollSeconds) config.pollSeconds = 60;
  config.server = normalizeHost(config.server);
  config.authKey.trim();
  config.deviceId.trim();
  if (config.okMax >= config.goodMax) config.goodMax = config.okMax + 1;
  if (config.goodMax >= config.warnMax) config.warnMax = config.goodMax + 1;
  failBackoffMs = 5000;
}

void ShellyClient::setActive(bool active) {
  wantActive = active;
  if (!active) {
    if (latest.status == "fetching") latest.status = "idle";
    return;
  }
  // Force an immediate attempt when entering the print screen.
  lastFetchMs = 0;
  failBackoffMs = 1000;
}

bool ShellyClient::fetch(bool verifyTls) {
  (void)verifyTls;
  if (!config.enabled) {
    latest.ok = false;
    latest.status = "disabled";
    latest.lastHttpCode = 0;
    return false;
  }
  if (!config.authKey.length() || !config.server.length() || !config.deviceId.length()) {
    latest.ok = false;
    latest.status = !config.server.length() ? "missing server"
                  : !config.authKey.length() ? "missing auth key"
                  : "missing device id";
    latest.lastHttpCode = 0;
    return false;
  }

  String host = normalizeHost(config.server);
  String idEnc = urlEncode(config.deviceId);
  String keyEnc = urlEncode(config.authKey);
  String base = "https://" + host + "/device/status";
  String query = "id=" + idEnc + "&auth_key=" + keyEnc;
  latest.status = "fetching";

  auto parsePayload = [&](const String &payload, int code) -> bool {
    latest.lastHttpCode = code;
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, payload);
    if (err) {
      latest.ok = false;
      latest.status = String("json: ") + err.c_str();
      return false;
    }
    if (doc["isok"].isNull() ? false : !doc["isok"].as<bool>()) {
      latest.ok = false;
      String errors = doc["errors"] | doc["data"]["errors"] | "cloud rejected";
      latest.status = errors.substring(0, 48);
      return false;
    }

    JsonObjectConst data = doc["data"].as<JsonObjectConst>();
    latest.online = data["online"] | false;
    JsonObjectConst device = data["device_status"].as<JsonObjectConst>();

    JsonVariantConst rh = device["humidity:0"]["rh"];
    JsonVariantConst tC = device["temperature:0"]["tC"];
    JsonVariantConst bat = device["devicepower:0"]["battery"]["percent"];

    latest.humidity = rh.isNull() ? -1.0f : rh.as<float>();
    latest.temperatureC = tC.isNull() ? -1.0f : tC.as<float>();
    latest.batteryPercent = bat.isNull() ? -1 : bat.as<int>();
    latest.updated = device["_updated"] | "";

    // Prefer measured values even if cloud briefly marks the BLE sensor offline.
    latest.ok = latest.humidity >= 0;
    if (latest.ok) latest.status = latest.online ? "online" : "stale cloud";
    else if (!latest.online) latest.status = "offline";
    else latest.status = "no humidity field";
    latest.receivedAtMs = millis();
    Serial.printf("[shelly][ams] %s http=%d rh=%.1f tC=%.1f\n",
                  latest.status.c_str(), code, latest.humidity, latest.temperatureC);
    return latest.ok;
  };

  auto oneAttempt = [&](const char *method) -> bool {
    // Skip cloud TLS when the radio is too weak — fails as -1 and stalls the UI.
    if (WiFi.RSSI() < -85) {
      latest.ok = false;
      latest.lastHttpCode = -1;
      latest.status = "wifi weak";
      httpDiagRecord("shelly", -1, latest.status);
      return false;
    }
    WiFiClientSecure *client = new WiFiClientSecure();
    if (!client) {
      latest.ok = false;
      latest.status = "TLS alloc failed";
      latest.lastHttpCode = -1;
      return false;
    }
    client->setInsecure();
    client->setHandshakeTimeout(6);
    HTTPClient http;
    // Keep Shelly short so Bambu MQTT is not starved on the print screen.
    http.setConnectTimeout(4000);
    http.setTimeout(5000);
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    String url = base;
    bool okBegin = false;
    if (strcmp(method, "GET") == 0) {
      url += "?" + query;
      okBegin = http.begin(*client, url);
    } else {
      okBegin = http.begin(*client, url);
    }
    if (!okBegin) {
      latest.ok = false;
      latest.status = "http begin failed";
      latest.lastHttpCode = -1;
      httpDiagRecord("shelly", -1, latest.status);
      delete client;
      return false;
    }

    loopWatchPump();
    int code;
    if (strcmp(method, "GET") == 0) {
      code = http.GET();
    } else {
      http.addHeader("Content-Type", "application/x-www-form-urlencoded");
      code = http.POST(query);
    }
    String payload = (code > 0) ? http.getString() : String();
    http.end();
    client->stop();
    delete client;
    loopWatchPump();
    httpDiagRecord("shelly", code, payload.length() ? payload.substring(0, 96) : String(code));

    if (code != 200) {
      latest.ok = false;
      latest.lastHttpCode = code;
      latest.status = "HTTP " + String(code);
      Serial.printf("[shelly][ams] %s via %s\n", latest.status.c_str(), method);
      return false;
    }
    return parsePayload(payload, code);
  };

  // Prefer a single GET; POST only if GET fails and we are not on the hot print path.
  if (oneAttempt("GET")) {
    failBackoffMs = 5000;
    return true;
  }
  if (!wantActive) {
    yield();
    delay(100);
    yield();
    if (oneAttempt("POST")) {
      failBackoffMs = 5000;
      return true;
    }
  }
  failBackoffMs = min(failBackoffMs * 2, (uint32_t)60000);
  return false;
}

bool ShellyClient::refreshNow(bool verifyTls) {
  lastFetchMs = millis();
  return fetch(verifyTls);
}

void ShellyClient::loop(bool verifyTls) {
  if (!configured || !config.enabled) return;
  // Background keepalive off-print; slower while print screen is active so MQTT stays responsive.
  uint32_t interval = (uint32_t)config.pollSeconds * 1000UL;
  uint32_t floorMs = wantActive ? 90000UL : 120000UL;
  if (interval < floorMs) interval = floorMs;
  if (latest.ok && wantActive && interval < 90000UL) interval = 90000UL;
  if (!latest.ok && failBackoffMs < interval) interval = failBackoffMs;
  if (lastFetchMs && (int32_t)(millis() - lastFetchMs) < (int32_t)interval) return;
  lastFetchMs = millis();
  fetch(verifyTls);
}
