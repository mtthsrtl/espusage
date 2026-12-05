#include "providers/ShellyPowerProvider.h"
#include "providers/HttpJson.h"
#include "LoopWatch.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <ctype.h>

String ShellyPowerClient::urlEncode(const String &value) {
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

String ShellyPowerClient::normalizeHost(String host) {
  host.trim();
  if (host.startsWith("https://")) host.remove(0, 8);
  if (host.startsWith("http://")) host.remove(0, 7);
  while (host.endsWith("/")) host.remove(host.length() - 1);
  int slash = host.indexOf('/');
  if (slash > 0) host = host.substring(0, slash);
  return host;
}

void ShellyPowerClient::configure(const ShellyPowerConfig &powerCfg, const ShellyConfig &cloudCfg) {
  config = powerCfg;
  cloud = cloudCfg;
  configured = true;
  config.printerHost = normalizeHost(config.printerHost);
  config.dryerHost = normalizeHost(config.dryerHost);
  config.printerId.trim();
  config.dryerId.trim();
  cloud.server = normalizeHost(cloud.server);
  cloud.authKey.trim();
  if (!config.pollSeconds) config.pollSeconds = 15;
  config.pollSeconds = constrain(config.pollSeconds, (uint16_t)5, (uint16_t)600);
  printerBackoffMs = dryerBackoffMs = 2000;
  nextPrinterMs = nextDryerMs = 0;
  printerPreferLocal = dryerPreferLocal = true;
  nextLocalRetryPrinterMs = nextLocalRetryDryerMs = 0;
  nextTarget = Target::Printer;
}

void ShellyPowerClient::setActive(bool active) {
  wantActive = active;
  if (!active) {
    if (latest.printer.status == "fetching") latest.printer.status = "idle";
    if (latest.dryer.status == "fetching") latest.dryer.status = "idle";
    return;
  }
  nextPrinterMs = nextDryerMs = 0;
  printerBackoffMs = dryerBackoffMs = 1000;
}

bool ShellyPowerClient::fetchLocal(Target target, ShellyPowerPlugStatus &slot, const String &host,
                                   uint8_t channel, const char *tag) {
  (void)target;
  if (!host.length()) return false;

  String url = "http://" + host + "/rpc/Switch.GetStatus?id=" + String(channel);
  WiFiClient client;
  client.setTimeout(2);
  HTTPClient http;
  http.setConnectTimeout(1200);
  http.setTimeout(1500);
  http.setReuse(false);

  loopWatchPump();
  if (!http.begin(client, url)) {
    slot.lastHttpCode = -1;
    httpDiagRecord(tag, -1, "local begin failed");
    return false;
  }

  int code = http.GET();
  String payload = (code > 0) ? http.getString() : String();
  http.end();
  loopWatchPump();
  slot.lastHttpCode = code;
  httpDiagRecord(tag, code, payload.length() ? payload.substring(0, 96) : String(code));
  if (code != 200) return false;

  JsonDocument doc;
  if (deserializeJson(doc, payload)) return false;
  JsonVariantConst apower = doc["apower"];
  if (apower.isNull()) return false;

  slot.watts = apower.as<float>();
  slot.online = true;
  slot.ok = true;
  slot.status = "ok";
  slot.source = "local";
  slot.receivedAtMs = millis();
  Serial.printf("[power][%s] local %.1f W host=%s\n", tag, slot.watts, host.c_str());
  return true;
}

bool ShellyPowerClient::fetchCloud(Target target, ShellyPowerPlugStatus &slot, const String &deviceId,
                                   const char *tag) {
  (void)target;
  if (!cloud.authKey.length() || !cloud.server.length() || !deviceId.length()) {
    slot.status = !cloud.server.length() ? "missing cloud server"
                : !cloud.authKey.length() ? "missing cloud key"
                : "missing device id";
    return false;
  }

  String host = normalizeHost(cloud.server);
  String url = "https://" + host + "/device/status?id=" + urlEncode(deviceId) +
               "&auth_key=" + urlEncode(cloud.authKey);

  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(5);
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(6000);
  http.setReuse(false);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  loopWatchPump();
  if (!http.begin(client, url)) {
    slot.lastHttpCode = -1;
    httpDiagRecord(tag, -1, "cloud begin failed");
    return false;
  }

  int code = http.GET();
  String payload = (code > 0) ? http.getString() : String();
  http.end();
  loopWatchPump();
  slot.lastHttpCode = code;
  httpDiagRecord(tag, code, payload.length() ? payload.substring(0, 96) : String(code));
  if (code != 200) {
    slot.status = "cloud HTTP " + String(code);
    return false;
  }

  JsonDocument doc;
  if (deserializeJson(doc, payload)) {
    slot.status = "cloud json";
    return false;
  }
  if (doc["isok"].isNull() ? false : !doc["isok"].as<bool>()) {
    slot.status = "cloud rejected";
    return false;
  }

  JsonObjectConst device = doc["data"]["device_status"].as<JsonObjectConst>();
  JsonVariantConst apower = device["switch:0"]["apower"];
  if (apower.isNull()) apower = device["switch:1"]["apower"];
  if (apower.isNull()) {
    for (JsonPairConst kv : device) {
      if (!kv.value().is<JsonObjectConst>()) continue;
      JsonVariantConst candidate = kv.value()["apower"];
      if (!candidate.isNull()) { apower = candidate; break; }
    }
  }
  if (apower.isNull()) {
    slot.status = "cloud no apower";
    return false;
  }

  slot.watts = apower.as<float>();
  slot.online = doc["data"]["online"] | true;
  slot.ok = true;
  slot.status = slot.online ? "ok" : "stale cloud";
  slot.source = "cloud";
  slot.receivedAtMs = millis();
  Serial.printf("[power][%s] cloud %.1f W id=%s\n", tag, slot.watts, deviceId.c_str());
  return true;
}

bool ShellyPowerClient::fetchOne(Target target) {
  if (!config.enabled) {
    latest.printer.ok = latest.dryer.ok = false;
    latest.printer.status = latest.dryer.status = "disabled";
    return false;
  }

  ShellyPowerPlugStatus *slot = target == Target::Printer ? &latest.printer : &latest.dryer;
  const String &host = target == Target::Printer ? config.printerHost : config.dryerHost;
  const String &deviceId = target == Target::Printer ? config.printerId : config.dryerId;
  const uint8_t channel = target == Target::Printer ? config.printerChannel : config.dryerChannel;
  const char *tag = target == Target::Printer ? "a1" : "dry";
  uint32_t &backoff = target == Target::Printer ? printerBackoffMs : dryerBackoffMs;
  bool &preferLocal = target == Target::Printer ? printerPreferLocal : dryerPreferLocal;
  uint32_t &nextLocalRetry = target == Target::Printer ? nextLocalRetryPrinterMs : nextLocalRetryDryerMs;

  slot->status = "fetching";

  // After IoT isolation kills LAN peers, stick to cloud and only retry local occasionally.
  if (!preferLocal && nextLocalRetry && (int32_t)(millis() - nextLocalRetry) >= 0) {
    preferLocal = true;
  }

  bool ok = false;
  if (preferLocal) {
    ok = fetchLocal(target, *slot, host, channel, tag);
    if (!ok) {
      preferLocal = false;
      nextLocalRetry = millis() + 600000UL;  // retry LAN in 10 minutes
      ok = fetchCloud(target, *slot, deviceId, tag);
    }
  } else {
    ok = fetchCloud(target, *slot, deviceId, tag);
  }

  if (ok) {
    backoff = 2000;
    return true;
  }

  slot->ok = false;
  slot->online = false;
  slot->watts = -1;
  if (!slot->status.length() || slot->status == "fetching") slot->status = "unreachable";
  backoff = min(backoff * 2, (uint32_t)120000);
  Serial.printf("[power][%s] fail backoff=%lu host=%s id=%s\n",
                tag, (unsigned long)backoff, host.c_str(), deviceId.c_str());
  return false;
}

bool ShellyPowerClient::refreshNow() {
  lastFetchMs = millis();
  printerPreferLocal = dryerPreferLocal = true;
  bool a = fetchOne(Target::Printer);
  yield();
  bool b = fetchOne(Target::Dryer);
  nextTarget = Target::Printer;
  uint32_t interval = (uint32_t)config.pollSeconds * 1000UL;
  nextPrinterMs = millis() + interval;
  nextDryerMs = millis() + interval / 2;
  return a || b;
}

void ShellyPowerClient::loop() {
  if (!configured || !config.enabled) return;
  if (WiFi.status() != WL_CONNECTED) return;

  uint32_t now = millis();
  uint32_t baseInterval = (uint32_t)config.pollSeconds * 1000UL;

  auto intervalFor = [&](Target target) -> uint32_t {
    ShellyPowerPlugStatus &slot = target == Target::Printer ? latest.printer : latest.dryer;
    bool preferLocal = target == Target::Printer ? printerPreferLocal : dryerPreferLocal;
    uint32_t backoff = target == Target::Printer ? printerBackoffMs : dryerBackoffMs;
    // Cloud TLS is heavier; poll slower once we know LAN is blocked.
    uint32_t interval = (!preferLocal || slot.source == "cloud") ? max(baseInterval, (uint32_t)45000UL)
                                                                : baseInterval;
    if (!slot.ok) interval = min(interval, backoff);
    return interval;
  };

  auto due = [&](Target target) -> bool {
    uint32_t &nextMs = target == Target::Printer ? nextPrinterMs : nextDryerMs;
    if (!nextMs) return true;
    return (int32_t)(now - nextMs) >= 0;
  };

  Target target = nextTarget;
  if (!due(target)) {
    Target other = target == Target::Printer ? Target::Dryer : Target::Printer;
    if (!due(other)) return;
    target = other;
  }

  lastFetchMs = now;
  bool ok = fetchOne(target);
  (void)ok;
  uint32_t wait = intervalFor(target);
  if (target == Target::Printer) nextPrinterMs = now + wait;
  else nextDryerMs = now + wait;
  nextTarget = target == Target::Printer ? Target::Dryer : Target::Printer;
}
