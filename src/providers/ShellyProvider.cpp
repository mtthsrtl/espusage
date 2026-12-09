#include "providers/ShellyProvider.h"
#include "providers/HttpJson.h"
#include "LoopWatch.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <ctype.h>

// Uses httpTransportCoolingDown() from HttpJson to avoid stacking Shelly cloud
// TLS on top of a wedged Cursor/Claude socket pool.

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
  // If we never got a reading, allow the next loop() tick to fetch. Do not call
  // TLS here — stacking with Bambu/Cursor at screen-switch time caused refuses.
  if (!latest.receivedAtMs) lastFetchMs = 0;
}

bool ShellyClient::fetch(bool verifyTls) {
  (void)verifyTls;
  if (!config.enabled) {
    latest.ok = false;
    latest.status = "disabled";
    latest.lastHttpCode = 0;
    return false;
  }
  if (httpTransportCoolingDown()) {
    // Keep last good AMS reading; do not open another TLS session during cool-down.
    if (!latest.ok) latest.status = "cooldown";
    latest.lastHttpCode = -102;
    httpDiagRecord("shelly", -102, "transport cooldown");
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

  // Skip cloud TLS when the radio is marginal — -1 stalls and then poisons
  // Cursor/Claude sockets into connection refused until the next WDT reboot.
  if (WiFi.RSSI() != 0 && WiFi.RSSI() < -78) {
    latest.ok = false;
    latest.lastHttpCode = -1;
    latest.status = "wifi weak";
    httpDiagRecord("shelly", -1, latest.status);
    failBackoffMs = min(max(failBackoffMs * 2, (uint32_t)60000UL), (uint32_t)600000UL);
    return false;
  }

  // Stack client (heap+delete after http.end previously panicked InstrFetchProhibited).
  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(4);
  HTTPClient http;
  // One short GET only — a second POST attempt previously doubled TLS load.
  http.setConnectTimeout(2500);
  http.setTimeout(3500);
  http.setReuse(false);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  String url = base + "?" + query;
  loopWatchPump();
  if (!http.begin(client, url)) {
    latest.ok = false;
    latest.status = "http begin failed";
    latest.lastHttpCode = -1;
    httpDiagRecord("shelly", -1, latest.status);
    failBackoffMs = min(max(failBackoffMs * 2, (uint32_t)60000UL), (uint32_t)600000UL);
    return false;
  }

  loopWatchPump();
  int code = http.GET();
  String payload = (code > 0) ? http.getString() : String();
  http.end();
  client.stop();
  loopWatchPump();
  httpDiagRecord("shelly", code, payload.length() ? payload.substring(0, 96) : String(code));

  if (code != 200) {
    latest.ok = false;
    latest.lastHttpCode = code;
    latest.status = "HTTP " + String(code);
    Serial.printf("[shelly][ams] %s\n", latest.status.c_str());
    // Transport fails need a long cool-down; retrying every few seconds wedges WiFi.
    failBackoffMs = min(max(failBackoffMs * 2, (uint32_t)120000UL), (uint32_t)600000UL);
    if (code < 0) httpTransportTrip("shelly");
    return false;
  }

  if (parsePayload(payload, code)) {
    failBackoffMs = 60000;
    httpTransportClear();
    return true;
  }
  failBackoffMs = min(max(failBackoffMs * 2, (uint32_t)120000UL), (uint32_t)600000UL);
  return false;
}

bool ShellyClient::refreshNow(bool verifyTls) {
  lastFetchMs = millis();
  return fetch(verifyTls);
}

void ShellyClient::loop(bool verifyTls) {
  if (!configured || !config.enabled) return;
  // First sample ~20s after boot (not during setup), then slow keepalive.
  if (!latest.receivedAtMs && millis() < 20000UL) return;

  uint32_t interval = (uint32_t)config.pollSeconds * 1000UL;
  uint32_t floorMs = wantActive ? 90000UL : 120000UL;
  if (interval < floorMs) interval = floorMs;
  if (!latest.ok) interval = max(interval, failBackoffMs ? failBackoffMs : (uint32_t)120000UL);
  else interval = max(interval, failBackoffMs ? failBackoffMs : floorMs);
  if (lastFetchMs && (int32_t)(millis() - lastFetchMs) < (int32_t)interval) return;
  lastFetchMs = millis();
  fetch(verifyTls);
}
