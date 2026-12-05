#include "providers/ShellyProvider.h"
#include "providers/HttpJson.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>

void ShellyClient::configure(const ShellyConfig &cfg) {
  config = cfg;
  configured = true;
  if (!config.deviceId.length()) config.deviceId = "XB137192906598743";
  if (!config.pollSeconds) config.pollSeconds = 60;
  if (config.okMax >= config.goodMax) config.goodMax = config.okMax + 1;
  if (config.goodMax >= config.warnMax) config.warnMax = config.goodMax + 1;
}

void ShellyClient::setActive(bool active) {
  wantActive = active;
  if (!active) {
    latest.status = "idle";
    return;
  }
  lastFetchMs = 0;
}

bool ShellyClient::fetch(bool verifyTls) {
  (void)verifyTls;
  if (!config.enabled) {
    latest.ok = false;
    latest.status = "disabled";
    return false;
  }
  if (!config.authKey.length() || !config.server.length() || !config.deviceId.length()) {
    latest.ok = false;
    latest.status = "missing cloud credentials";
    return false;
  }

  String host = config.server;
  host.trim();
  if (host.startsWith("https://")) host.remove(0, 8);
  if (host.startsWith("http://")) host.remove(0, 7);
  while (host.endsWith("/")) host.remove(host.length() - 1);
  String url = "https://" + host + "/device/status";
  String body = "id=" + config.deviceId + "&auth_key=" + config.authKey;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(12000);
  http.setTimeout(20000);
  http.setReuse(false);
  if (!http.begin(client, url)) {
    latest.ok = false;
    latest.status = "http begin failed";
    httpDiagRecord("shelly", -1, latest.status);
    return false;
  }
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  int code = http.POST(body);
  String payload = http.getString();
  http.end();
  httpDiagRecord("shelly", code, payload.length() ? payload.substring(0, 80) : String(code));

  if (code != 200) {
    latest.ok = false;
    latest.status = "HTTP " + String(code);
    Serial.printf("[shelly][ams] %s\n", latest.status.c_str());
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    latest.ok = false;
    latest.status = String("json: ") + err.c_str();
    return false;
  }
  if (!doc["isok"].as<bool>()) {
    latest.ok = false;
    latest.status = "cloud rejected";
    return false;
  }

  JsonObjectConst data = doc["data"].as<JsonObjectConst>();
  latest.online = data["online"] | false;
  JsonObjectConst device = data["device_status"].as<JsonObjectConst>();
  if (device["humidity:0"]["rh"].is<float>() || device["humidity:0"]["rh"].is<int>())
    latest.humidity = device["humidity:0"]["rh"].as<float>();
  else
    latest.humidity = -1;
  if (device["temperature:0"]["tC"].is<float>() || device["temperature:0"]["tC"].is<int>())
    latest.temperatureC = device["temperature:0"]["tC"].as<float>();
  else
    latest.temperatureC = -1;
  if (device["devicepower:0"]["battery"]["percent"].is<int>())
    latest.batteryPercent = device["devicepower:0"]["battery"]["percent"].as<int>();
  else
    latest.batteryPercent = -1;
  latest.updated = device["_updated"] | "";
  latest.ok = latest.online && latest.humidity >= 0;
  latest.status = latest.ok ? "online" : (latest.online ? "no humidity field" : "offline");
  latest.receivedAtMs = millis();
  Serial.printf("[shelly][ams] %s rh=%.1f tC=%.1f\n", latest.status.c_str(), latest.humidity, latest.temperatureC);
  return latest.ok;
}

void ShellyClient::loop(bool verifyTls) {
  if (!configured || !wantActive || !config.enabled) return;
  uint32_t interval = (uint32_t)config.pollSeconds * 1000UL;
  if (interval < 15000) interval = 15000;
  if (lastFetchMs && (int32_t)(millis() - lastFetchMs) < (int32_t)interval) return;
  lastFetchMs = millis();
  fetch(verifyTls);
}
