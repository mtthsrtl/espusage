#include "UsageCache.h"
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>

static Preferences prefs;
static constexpr const char *NS = "usage_cache";

static void putWindow(JsonObject o, const UsageWindow &w) {
  o["label"] = w.label;
  o["used"] = w.usedPercent;
  o["elapsed"] = w.elapsedPercent;
  o["win_s"] = w.windowSeconds;
  o["reset_ep"] = (long)w.resetEpoch;
  o["mon"] = w.monetary;
  o["amt"] = w.usedAmount;
  o["lim"] = w.limitAmount;
  o["cur"] = w.currencySymbol;
  o["reset"] = w.resetText;
}

static void putRecent(JsonObject o, const RecentUsage30m &r) {
  o["av"] = r.available;
  o["rdy"] = r.ready;
  o["part"] = r.partial;
  o["tok"] = r.tokenData;
  o["calls"] = r.calls;
  o["tcalls"] = r.tokenizedCalls;
  o["maxm"] = r.maxModeCalls;
  o["samp"] = r.samples;
  o["in"] = r.inputTokens;
  o["out"] = r.outputTokens;
  o["cr"] = r.cacheReadTokens;
  o["cw"] = r.cacheWriteTokens;
  o["cost"] = r.costCents;
  o["dpp"] = r.deltaPercent;
  o["tm"] = r.topModel;
  o["tk"] = r.topKind;
  o["st"] = r.status;
  JsonArray buckets = o["b"].to<JsonArray>();
  for (const RecentUsageBucket &bucket : r.buckets) {
    JsonObject item = buckets.add<JsonObject>();
    item["v"] = bucket.valid;
    item["t"] = bucket.tokens;
    item["c"] = bucket.calls;
    item["d"] = bucket.deltaPercent;
  }
}

static bool snapshotToJson(const UsageSnapshot &s, String &out) {
  JsonDocument doc;
  doc["ok"] = s.ok;
  doc["status"] = s.status;
  doc["plan"] = s.plan;
  doc["updated"] = s.updated;
  doc["rl"] = s.rateLimitReachedType;
  doc["credits"] = s.credits;
  putWindow(doc["p"].to<JsonObject>(), s.primary);
  putWindow(doc["s"].to<JsonObject>(), s.secondary);
  putWindow(doc["t"].to<JsonObject>(), s.tertiary);
  putRecent(doc["r"].to<JsonObject>(), s.recent30m);
  out = "";
  if (serializeJson(doc, out) == 0 || out.length() == 0) return false;
  if (out.length() > 3800) {
    Serial.printf("[usage][cache] Snapshot JSON too large (%u)\n", (unsigned)out.length());
    return false;
  }
  return true;
}

static void readWindow(JsonObjectConst o, UsageWindow &w) {
  if (o.isNull()) return;
  w.label = o["label"] | "";
  w.usedPercent = o["used"] | -1.0f;
  w.elapsedPercent = o["elapsed"] | -1.0f;
  w.windowSeconds = o["win_s"] | 0;
  w.resetEpoch = (time_t)(long)(o["reset_ep"] | 0);
  w.monetary = o["mon"] | false;
  w.usedAmount = o["amt"] | -1.0f;
  w.limitAmount = o["lim"] | -1.0f;
  w.currencySymbol = o["cur"] | "";
  w.resetText = o["reset"] | "";
}

static void readRecent(JsonObjectConst o, RecentUsage30m &r) {
  if (o.isNull()) return;
  r.available = o["av"] | false;
  r.ready = o["rdy"] | false;
  r.partial = o["part"] | false;
  r.tokenData = o["tok"] | false;
  r.calls = o["calls"] | 0;
  r.tokenizedCalls = o["tcalls"] | 0;
  r.maxModeCalls = o["maxm"] | 0;
  r.samples = o["samp"] | 0;
  r.inputTokens = o["in"] | (uint64_t)0;
  r.outputTokens = o["out"] | (uint64_t)0;
  r.cacheReadTokens = o["cr"] | (uint64_t)0;
  r.cacheWriteTokens = o["cw"] | (uint64_t)0;
  r.costCents = o["cost"] | -1.0f;
  r.deltaPercent = o["dpp"] | 0.0f;
  r.topModel = o["tm"] | "";
  r.topKind = o["tk"] | "";
  r.status = o["st"] | "";
  JsonArrayConst buckets = o["b"].as<JsonArrayConst>();
  uint8_t i = 0;
  for (JsonObjectConst item : buckets) {
    if (i >= 6) break;
    r.buckets[i].valid = item["v"] | false;
    r.buckets[i].tokens = item["t"] | (uint64_t)0;
    r.buckets[i].calls = item["c"] | 0;
    r.buckets[i].deltaPercent = item["d"] | 0.0f;
    ++i;
  }
}

static bool jsonToSnapshot(const String &json, const char *providerName, UsageSnapshot &out, uint32_t savedEpoch) {
  if (!json.length()) return false;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, json);
  if (err) {
    Serial.printf("[usage][cache] Parse %s failed: %s\n", providerName, err.c_str());
    return false;
  }
  if (!(doc["ok"] | false)) return false;

  out = UsageSnapshot();
  out.provider = providerName;
  out.ok = true;
  // Keep last live MQTT/HA status when present — avoid bogus STALE after reboot.
  {
    String savedStatus = doc["status"] | "cached";
    out.status = (savedStatus.indexOf("MQTT") >= 0 || savedStatus.startsWith("online"))
                     ? savedStatus
                     : "cached";
  }
  out.plan = doc["plan"] | "";
  out.updated = doc["updated"] | "";
  out.rateLimitReachedType = doc["rl"] | "";
  out.credits = doc["credits"] | -1.0f;
  readWindow(doc["p"].as<JsonObjectConst>(), out.primary);
  readWindow(doc["s"].as<JsonObjectConst>(), out.secondary);
  readWindow(doc["t"].as<JsonObjectConst>(), out.tertiary);
  readRecent(doc["r"].as<JsonObjectConst>(), out.recent30m);

  time_t now = time(nullptr);
  if (savedEpoch > 1700000000UL && now > 1700000000 && (time_t)savedEpoch <= now) {
    uint32_t ageMs = (uint32_t)((now - (time_t)savedEpoch) * 1000ULL);
    out.receivedAtMs = (millis() > ageMs) ? (millis() - ageMs) : 1;
  } else {
    out.receivedAtMs = 1;
  }
  return true;
}

static const char *keyFor(char which) {
  switch (which) {
    case 'c': return "cur";
    case 'x': return "cdx";
    case 'l': return "cld";
    default: return nullptr;
  }
}

static const char *epochKeyFor(char which) {
  switch (which) {
    case 'c': return "cur_ep";
    case 'x': return "cdx_ep";
    case 'l': return "cld_ep";
    default: return nullptr;
  }
}

static const char *providerNameFor(char which) {
  switch (which) {
    case 'c': return "Cursor";
    case 'x': return "Codex";
    case 'l': return "Claude";
    default: return "Unknown";
  }
}

bool usageCacheSaveProvider(char which, const UsageSnapshot &snapshot) {
  const char *key = keyFor(which);
  const char *epochKey = epochKeyFor(which);
  if (!key || !epochKey) return false;
  if (!snapshot.ok) return false;

  String json;
  if (!snapshotToJson(snapshot, json)) return false;

  if (!prefs.begin(NS, false)) return false;
  bool ok = prefs.putString(key, json) > 0;
  if (!ok) {
    // NVS fragmentation / full — wipe cache namespace and retry once.
    Serial.println("[usage][cache] NVS full — clearing usage_cache namespace");
    prefs.clear();
    ok = prefs.putString(key, json) > 0;
  }
  time_t now = time(nullptr);
  uint32_t epoch = (now > 1700000000) ? (uint32_t)now : 0;
  if (ok) prefs.putUInt(epochKey, epoch);
  prefs.end();
  if (ok) {
    Serial.printf("[usage][cache] Saved %s (%u bytes)\n", providerNameFor(which), (unsigned)json.length());
  } else {
    Serial.printf("[usage][cache] Save %s failed\n", providerNameFor(which));
  }
  return ok;
}

bool usageCacheSaveAll(const UsageSnapshot &cursor, const UsageSnapshot &codex, const UsageSnapshot &claude) {
  bool any = false;
  if (cursor.ok) any |= usageCacheSaveProvider('c', cursor);
  if (codex.ok) any |= usageCacheSaveProvider('x', codex);
  if (claude.ok) any |= usageCacheSaveProvider('l', claude);
  return any;
}

bool usageCacheLoad(UsageSnapshot &cursor, UsageSnapshot &codex, UsageSnapshot &claude) {
  if (!prefs.begin(NS, true)) return false;
  String curJson = prefs.getString("cur", "");
  String cdxJson = prefs.getString("cdx", "");
  String cldJson = prefs.getString("cld", "");
  uint32_t curEp = prefs.getUInt("cur_ep", 0);
  uint32_t cdxEp = prefs.getUInt("cdx_ep", 0);
  uint32_t cldEp = prefs.getUInt("cld_ep", 0);
  prefs.end();

  bool any = false;
  if (jsonToSnapshot(curJson, "Cursor", cursor, curEp)) {
    any = true;
    Serial.printf("[usage][cache] Restored Cursor (%u bytes)\n", (unsigned)curJson.length());
  }
  if (jsonToSnapshot(cdxJson, "Codex", codex, cdxEp)) {
    any = true;
    Serial.printf("[usage][cache] Restored Codex (%u bytes)\n", (unsigned)cdxJson.length());
  }
  if (jsonToSnapshot(cldJson, "Claude", claude, cldEp)) {
    any = true;
    Serial.printf("[usage][cache] Restored Claude (%u bytes)\n", (unsigned)cldJson.length());
  }
  if (!any) Serial.println("[usage][cache] No stored snapshots");
  return any;
}
