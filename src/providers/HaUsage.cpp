#include "providers/HaUsage.h"
#include <strings.h>
#include "providers/HttpJson.h"
#include "LoopWatch.h"
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

static String trimSlash(String url) {
  url.trim();
  while (url.endsWith("/")) url.remove(url.length() - 1);
  return url;
}

bool haUsageConfigured(const AppConfig &cfg) {
  return cfg.ha.enabled && cfg.ha.url.length() > 0 && cfg.ha.token.length() > 8;
}

static bool parseNumber(const String &raw, float &out) {
  String s = raw;
  s.trim();
  s.replace("%", "");
  s.replace(",", ".");
  if (!s.length() || s == "unknown" || s == "unavailable" || s == "none" || s == "None") return false;
  char *end = nullptr;
  float v = strtof(s.c_str(), &end);
  if (end == s.c_str()) return false;
  if (!isfinite(v)) return false;
  out = v;
  return true;
}

static bool isTruthy(const String &raw) {
  String s = raw;
  s.trim();
  s.toLowerCase();
  return s == "on" || s == "true" || s == "1" || s == "yes";
}

static constexpr const char *kBerlinTz = "CET-1CEST,M3.5.0/2,M10.5.0/3";

static int germanMonth(const String &name) {
  String n = name;
  n.toLowerCase();
  if (n.startsWith("jan")) return 1;
  if (n.startsWith("feb")) return 2;
  if (n.startsWith("mär") || n.startsWith("mar") || n.startsWith("mae")) return 3;
  if (n.startsWith("apr")) return 4;
  if (n.startsWith("mai") || n.startsWith("may")) return 5;
  if (n.startsWith("jun")) return 6;
  if (n.startsWith("jul")) return 7;
  if (n.startsWith("aug")) return 8;
  if (n.startsWith("sep")) return 9;
  if (n.startsWith("okt") || n.startsWith("oct")) return 10;
  if (n.startsWith("nov")) return 11;
  if (n.startsWith("dez") || n.startsWith("dec")) return 12;
  return 0;
}

static time_t parseResetEpoch(const String &raw) {
  String s = raw;
  s.trim();
  if (!s.length() || s == "unknown" || s == "unavailable" || s == "none" || s == "None") return 0;

  // Unix seconds from HA as_timestamp()
  if (s.length() >= 10 && s.length() <= 12) {
    bool digits = true;
    for (unsigned i = 0; i < s.length(); ++i) {
      if (s[i] < '0' || s[i] > '9') { digits = false; break; }
    }
    if (digits) {
      long v = s.toInt();
      if (v > 1700000000L) return (time_t)v;
    }
  }

  int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
  // ISO: 2026-12-30T13:02:28+00:00 / 2026-12-30 13:02:28
  if (sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &sec) == 6 ||
      sscanf(s.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &sec) == 6) {
    int off = 0;
    int zPos = s.indexOf('Z');
    int plus = s.lastIndexOf('+');
    int minus = s.lastIndexOf('-');
    auto parseOff = [&](int pos, int sign) {
      if (pos < 10 || pos + 5 > (int)s.length()) return;
      int oh = s.substring(pos + 1, pos + 3).toInt();
      int om = 0;
      if (pos + 5 <= (int)s.length()) om = s.substring(pos + 4, pos + 6).toInt();
      off = sign * (oh * 3600 + om * 60);
    };
    if (zPos > 10) off = 0;
    else if (plus > 10) parseOff(plus, 1);
    else if (minus > 19) parseOff(minus, -1);
    struct tm t = {};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = mi;
    t.tm_sec = sec;
    setenv("TZ", "UTC0", 1);
    tzset();
    time_t utc = mktime(&t);
    setenv("TZ", kBerlinTz, 1);
    tzset();
    if (utc <= 0) return 0;
    return utc - off;
  }

  // HA UI locale: "30. Dezember 2026 um 14:02"
  char month[24] = {};
  if (sscanf(s.c_str(), "%d. %23s %d um %d:%d", &d, month, &y, &h, &mi) == 5) {
    mo = germanMonth(String(month));
    if (y > 2000 && mo >= 1 && d >= 1) {
      struct tm t = {};
      t.tm_year = y - 1900;
      t.tm_mon = mo - 1;
      t.tm_mday = d;
      t.tm_hour = h;
      t.tm_min = mi;
      setenv("TZ", kBerlinTz, 1);
      tzset();
      return mktime(&t);
    }
  }
  return 0;
}

static String formatRemaining(time_t end, time_t now) {
  if (end <= now) return "jetzt";
  uint32_t sec = (uint32_t)(end - now);
  uint32_t days = sec / 86400UL;
  sec %= 86400UL;
  uint32_t hours = sec / 3600UL;
  uint32_t mins = (sec % 3600UL) / 60UL;
  char buf[48];
  // Spec: "noch 1 h 10 min", "noch 3 T 20 h 40 min", ab 10 Tagen ohne Minuten.
  if (days >= 10) {
    snprintf(buf, sizeof(buf), "noch %u T %u h", (unsigned)days, (unsigned)hours);
    return String(buf);
  }
  if (days > 0) {
    snprintf(buf, sizeof(buf), "noch %u T %u h %u min", (unsigned)days, (unsigned)hours, (unsigned)mins);
    return String(buf);
  }
  if (hours > 0) {
    snprintf(buf, sizeof(buf), "noch %u h %u min", (unsigned)hours, (unsigned)mins);
    return String(buf);
  }
  snprintf(buf, sizeof(buf), "noch %u min", (unsigned)mins);
  return String(buf);
}

static time_t clockNow(time_t overrideNow = 0) {
  if (overrideNow > 1700000000) return overrideNow;
  time_t now = time(nullptr);
  return now > 1700000000 ? now : 0;
}

static String prettyReset(const String &raw, time_t nowOverride = 0) {
  String s = raw;
  s.trim();
  if (!s.length() || s == "unknown" || s == "unavailable" || s == "none" || s == "None") return "";
  if (s.startsWith("noch ") || s == "jetzt") return s;
  time_t end = parseResetEpoch(s);
  time_t now = clockNow(nowOverride);
  if (end > 0 && now > 0) return formatRemaining(end, now);
  if (end > 0) {
    // No usable clock yet — show Berlin clock as temporary fallback.
    setenv("TZ", kBerlinTz, 1);
    tzset();
    struct tm endTm = {};
    localtime_r(&end, &endTm);
    char buf[28];
    snprintf(buf, sizeof(buf), "reset %02d.%02d. %02d:%02d", endTm.tm_mday, endTm.tm_mon + 1, endTm.tm_hour, endTm.tm_min);
    return String(buf);
  }
  if (s.length() > 28) return s.substring(0, 28);
  return s;
}

static float usedFromPair(const String &usedRaw, const String &remainRaw) {
  float used = -1, remain = -1;
  bool hasUsed = parseNumber(usedRaw, used);
  bool hasRemain = parseNumber(remainRaw, remain);
  if (hasUsed && used >= 0 && used <= 100.5f) return constrain(used, 0.0f, 100.0f);
  if (hasRemain && remain >= 0 && remain <= 100.5f) return constrain(100.0f - remain, 0.0f, 100.0f);
  if (hasUsed && hasRemain && (used + remain) > 0.01f)
    return constrain(100.0f * used / (used + remain), 0.0f, 100.0f);
  if (hasUsed) return used;
  return -1;
}

static void setWindow(UsageWindow &w, const char *label, float used, const String &resetRaw, time_t nowOverride = 0) {
  w.label = label;
  w.usedPercent = used;
  w.resetEpoch = parseResetEpoch(resetRaw);
  w.resetText = prettyReset(resetRaw, nowOverride);
}

// Pace marker on the bar = how far we are through the billing/reset window.
static void applyElapsed(UsageWindow &w, const String &startRaw, const String &endRaw,
                         uint32_t fallbackWindowSec = 0, float forcedElapsed = -1, time_t nowOverride = 0) {
  if (forcedElapsed >= 0) {
    w.elapsedPercent = constrain(forcedElapsed, 0.0f, 100.0f);
  }
  time_t end = parseResetEpoch(endRaw);
  time_t start = parseResetEpoch(startRaw);
  if (start <= 0 && end > 0 && fallbackWindowSec > 0)
    start = end - (time_t)fallbackWindowSec;
  if (start > 0 && end > start) {
    w.windowSeconds = (uint32_t)(end - start);
    if (forcedElapsed < 0) {
      time_t now = clockNow(nowOverride);
      if (now > 0) {
        float elapsed = 100.0f * (float)(now - start) / (float)(end - start);
        w.elapsedPercent = constrain(elapsed, 0.0f, 100.0f);
      }
    }
  }
}

static void applyPace(RecentUsage30m &recent, const String &paceRaw) {
  float pace = 0;
  if (!parseNumber(paceRaw, pace)) return;
  recent.available = true;
  recent.ready = true;
  recent.deltaPercent = pace;
  recent.status = "home assistant";
}

static String strVal(JsonVariantConst v) {
  if (v.isNull()) return "";
  if (v.is<const char *>()) return String(v.as<const char *>());
  if (v.is<float>() || v.is<double>()) return String(v.as<float>(), 4);
  if (v.is<bool>()) return v.as<bool>() ? "true" : "false";
  if (v.is<int>() || v.is<long>() || v.is<unsigned>()) return String((long)v.as<long>());
  return String((const char *)(v.as<const char *>() ? v.as<const char *>() : ""));
}

static time_t nowFromDoc(JsonObjectConst d) {
  if (d["c_now"].isNull()) return 0;
  long v = strVal(d["c_now"]).toInt();
  return v > 1700000000L ? (time_t)v : 0;
}

static bool haRequestTemplate(const AppConfig &cfg, JsonDocument &out, String &error) {
  String base = trimSlash(cfg.ha.url);
  String url = base + "/api/template";
  const bool tls = url.startsWith("https://");
  if (!tls && !url.startsWith("http://")) {
    error = "HA URL must start with http:// or https://";
    return false;
  }

  // Compact keys → HA entity_id. One template avoids 40 sequential GETs.
  static const char *kTemplate =
      "{{ {"
      "\"c_models_u\":states('sensor.cursor_usage_cursor_models_verbraucht'),"
      "\"c_models_r\":states('sensor.cursor_usage_cursor_models_verbleibend'),"
      "\"c_other_u\":states('sensor.cursor_usage_other_models_verbraucht'),"
      "\"c_other_r\":states('sensor.cursor_usage_other_models_verbleibend'),"
      "\"c_od_u\":states('sensor.cursor_usage_on_demand_verbraucht_rohwert_einheit_ungeprueft'),"
      "\"c_od_r\":states('sensor.cursor_usage_on_demand_verbleibend_rohwert_einheit_ungeprueft'),"
      "\"c_od_l\":states('sensor.cursor_usage_on_demand_limit_rohwert_einheit_ungeprueft'),"
      "\"c_plan\":states('sensor.cursor_usage_tarif'),"
      "\"c_start\":states('sensor.cursor_usage_abrechnungsbeginn'),"
      "\"c_reset\":states('sensor.cursor_usage_abrechnungsende'),"
      "\"x_5h\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_5_hour_usage'),"
      "\"x_5h_r\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_5_hour_usage_reset_time'),"
      "\"x_week\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_weekly_usage'),"
      "\"x_week_r\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_weekly_usage_reset_time'),"
      "\"x_credits\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_credit_balance'),"
      "\"x_plan\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_plan_type'),"
      "\"x_pace\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_week_usage_pace'),"
      "\"x_err\":states('sensor.openai_usage_matthias_ertl_gmail_com_plus_api_error'),"
      "\"l_sess\":states('sensor.claude_usage_matthias_pro_session_usage'),"
      "\"l_sess_r\":states('sensor.claude_usage_matthias_pro_session_reset_time'),"
      "\"l_week\":states('sensor.claude_usage_matthias_pro_week_usage'),"
      "\"l_week_all\":states('sensor.claude_usage_matthias_pro_weekly_all_models_limit_usage'),"
      "\"l_week_r\":states('sensor.claude_usage_matthias_pro_weekly_reset_time'),"
      "\"l_credits\":states('sensor.claude_usage_matthias_pro_extra_usage_credits'),"
      "\"l_pace\":states('sensor.claude_usage_matthias_pro_week_usage_pace'),"
      "\"l_err\":states('sensor.claude_usage_matthias_pro_api_error')"
      "} | tojson }}";

  String body;
  {
    JsonDocument req;
    req["template"] = kTemplate;
    serializeJson(req, body);
  }

  loopWatchPump();
  HTTPClient http;
  WiFiClient *plain = nullptr;
  WiFiClientSecure *secure = nullptr;
  bool begun = false;
  if (tls) {
    secure = new WiFiClientSecure();
    if (!secure) { error = "TLS client alloc failed"; return false; }
    secure->setInsecure();
    secure->setHandshakeTimeout(6);
    secure->setTimeout(8);
    begun = http.begin(*secure, url);
  } else {
    plain = new WiFiClient();
    if (!plain) { error = "HTTP client alloc failed"; return false; }
    plain->setTimeout(8);
    begun = http.begin(*plain, url);
  }
  if (!begun) {
    error = "HA connection setup failed";
    httpDiagRecord("hass", -101, error);
    delete plain; delete secure;
    return false;
  }
  // UniFi client isolation often blackholes HA; keep the stall short so :80 stays alive.
  http.setConnectTimeout(1500);
  http.setTimeout(4000);
  http.setReuse(false);
  http.addHeader("Authorization", "Bearer " + cfg.ha.token);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json, text/plain");
  http.addHeader("Connection", "close");
  int code = http.POST(body);
  loopWatchPump();
  if (code < 0) {
    error = "HA transport " + String(code) + ": " + HTTPClient::errorToString(code);
    httpDiagRecord("hass", code, error);
    http.end();
    if (plain) { plain->stop(); delete plain; }
    if (secure) { secure->stop(); delete secure; }
    return false;
  }
  if (code < 200 || code >= 300) {
    error = "HA HTTP " + String(code);
    httpDiagRecord("hass", code, error);
    http.end();
    if (plain) { plain->stop(); delete plain; }
    if (secure) { secure->stop(); delete secure; }
    return false;
  }
  String payload = http.getString();
  http.end();
  if (plain) { plain->stop(); delete plain; }
  if (secure) { secure->stop(); delete secure; }
  payload.trim();
  if (!payload.length()) {
    error = "HA empty body";
    httpDiagRecord("hass", code, error);
    return false;
  }
  out.clear();
  DeserializationError parse = deserializeJson(out, payload);
  if (parse && payload.startsWith("\"")) {
    // HA sometimes JSON-encodes the template result as a string.
    JsonDocument wrapped;
    if (!deserializeJson(wrapped, payload) && wrapped.is<const char *>()) {
      parse = deserializeJson(out, wrapped.as<const char *>());
    }
  }
  if (parse) {
    error = String("HA JSON: ") + parse.c_str();
    httpDiagRecord("hass", code, error);
    return false;
  }
  httpDiagRecord("hass", code, "ok");
  return true;
}

static String capitalizeFirst(String s) {
  s.trim();
  if (!s.length() || s == "unknown") return s;
  s.toLowerCase();
  s.setCharAt(0, (char)toupper((unsigned char)s.charAt(0)));
  return s;
}

static void fillCursor(JsonObjectConst d, UsageSnapshot &out) {
  out.provider = "Cursor";
  out.plan = capitalizeFirst(strVal(d["c_plan"]));
  if (!out.plan.length() || out.plan == "Unknown") out.plan = "Pro";
  const time_t nowOv = nowFromDoc(d);
  // Prefer verbraucht %; fallback from verbraucht/verbleibend pair.
  float models = -1, other = -1;
  if (!parseNumber(strVal(d["c_models_u"]), models) || models < 0 || models > 100.5f)
    models = usedFromPair(strVal(d["c_models_u"]), strVal(d["c_models_r"]));
  if (!parseNumber(strVal(d["c_other_u"]), other) || other < 0 || other > 100.5f)
    other = usedFromPair(strVal(d["c_other_u"]), strVal(d["c_other_r"]));
  setWindow(out.primary, "CUR", models, strVal(d["c_reset"]), nowOv);
  setWindow(out.secondary, "OTH", other, strVal(d["c_reset"]), nowOv);
  out.tertiary.label = "ON DEMAND";
  float odUsed = -1, odLim = -1, odRem = -1;
  bool hasU = parseNumber(strVal(d["c_od_u"]), odUsed);
  bool hasL = parseNumber(strVal(d["c_od_l"]), odLim);
  bool hasR = parseNumber(strVal(d["c_od_r"]), odRem);
  if (hasU || hasL || hasR) {
    out.tertiary.monetary = true;
    out.tertiary.currencySymbol = "$";
    if (hasU) out.tertiary.usedAmount = odUsed;
    if (hasL) out.tertiary.limitAmount = odLim;
    if (hasU && hasL && odLim > 0) out.tertiary.usedPercent = constrain(100.0f * odUsed / odLim, 0.0f, 100.0f);
    else if (hasR && hasL && odLim > 0) {
      out.tertiary.usedAmount = odLim - odRem;
      out.tertiary.usedPercent = constrain(100.0f * (odLim - odRem) / odLim, 0.0f, 100.0f);
    }
  }
  String reset = prettyReset(strVal(d["c_reset"]), nowOv);
  if (reset.length()) {
    out.primary.resetText = reset;
    out.secondary.resetText = reset;
    out.tertiary.resetText = reset;
  }
  float forcedElapsed = -1;
  if (!d["c_elapsed"].isNull()) parseNumber(strVal(d["c_elapsed"]), forcedElapsed);
  applyElapsed(out.primary, strVal(d["c_start"]), strVal(d["c_reset"]), 0, forcedElapsed, nowOv);
  applyElapsed(out.secondary, strVal(d["c_start"]), strVal(d["c_reset"]), 0, forcedElapsed, nowOv);
  applyElapsed(out.tertiary, strVal(d["c_start"]), strVal(d["c_reset"]), 0, forcedElapsed, nowOv);
  out.ok = out.primary.usedPercent >= 0 || out.secondary.usedPercent >= 0;
  out.status = out.ok ? "online (Home Assistant)" : "HA: Cursor sensors missing";
}

static void fillCodex(JsonObjectConst d, UsageSnapshot &out) {
  out.provider = "Codex";
  out.plan = capitalizeFirst(strVal(d["x_plan"]));
  if (!out.plan.length() || out.plan == "Unknown") out.plan = "Plus";
  const time_t nowOv = nowFromDoc(d);
  float five = -1, week = -1, credits = -1;
  parseNumber(strVal(d["x_5h"]), five);
  parseNumber(strVal(d["x_week"]), week);
  parseNumber(strVal(d["x_credits"]), credits);
  if (five > 100.5f) five = -1;
  if (week > 100.5f) week = -1;
  setWindow(out.primary, "5H", five, strVal(d["x_5h_r"]), nowOv);
  setWindow(out.secondary, "WEEK", week, strVal(d["x_week_r"]), nowOv);
  applyElapsed(out.primary, "", strVal(d["x_5h_r"]), 5UL * 3600UL, -1, nowOv);
  applyElapsed(out.secondary, "", strVal(d["x_week_r"]), 7UL * 86400UL, -1, nowOv);
  if (credits >= 0) out.credits = credits;
  applyPace(out.recent30m, strVal(d["x_pace"]));
  if (isTruthy(strVal(d["x_err"]))) {
    out.ok = false;
    out.status = "HA: Codex API Error";
    return;
  }
  out.ok = five >= 0 || week >= 0;
  out.status = out.ok ? "online (Home Assistant)" : "HA: Codex sensors missing";
}

static void fillClaude(JsonObjectConst d, UsageSnapshot &out) {
  out.provider = "Claude";
  out.plan = "Pro";
  const time_t nowOv = nowFromDoc(d);
  float sess = -1, week = -1, weekAll = -1, credits = -1;
  parseNumber(strVal(d["l_sess"]), sess);
  parseNumber(strVal(d["l_week"]), week);
  parseNumber(strVal(d["l_week_all"]), weekAll);
  parseNumber(strVal(d["l_credits"]), credits);
  if (sess > 100.5f) sess = -1;
  if (week > 100.5f) week = -1;
  if (weekAll > 100.5f) weekAll = -1;
  // Spec: week_usage preferred; fall back to weekly_all_models_limit_usage.
  float weekly = week >= 0 ? week : weekAll;
  setWindow(out.primary, "5H", sess, strVal(d["l_sess_r"]), nowOv);
  setWindow(out.secondary, "WEEK", weekly, strVal(d["l_week_r"]), nowOv);
  applyElapsed(out.primary, "", strVal(d["l_sess_r"]), 5UL * 3600UL, -1, nowOv);
  applyElapsed(out.secondary, "", strVal(d["l_week_r"]), 7UL * 86400UL, -1, nowOv);
  if (credits >= 0) out.credits = credits;
  applyPace(out.recent30m, strVal(d["l_pace"]));
  if (isTruthy(strVal(d["l_err"]))) {
    out.ok = false;
    out.status = "HA: Claude API Error";
    return;
  }
  out.ok = sess >= 0 || weekly >= 0;
  out.status = out.ok ? "online (Home Assistant)" : "HA: Claude sensors missing";
}

bool haUsageApplyDocument(JsonObjectConst root, UsageSnapshot &cursor, UsageSnapshot &codex,
                          UsageSnapshot &claude) {
  if (root.isNull()) return false;
  fillCursor(root, cursor);
  fillCodex(root, codex);
  fillClaude(root, claude);
  cursor.receivedAtMs = millis();
  codex.receivedAtMs = millis();
  claude.receivedAtMs = millis();
  return cursor.ok || codex.ok || claude.ok;
}

static void putMapped(JsonObject dst, const char *key, JsonVariantConst v) {
  if (v.isNull()) return;
  if (v.is<const char *>()) {
    const char *s = v.as<const char *>();
    if (!s || !s[0]) return;
    if (!strcmp(s, "unavailable") || !strcmp(s, "unknown") || !strcmp(s, "None") || !strcmp(s, "none"))
      return;
    dst[key] = s;
    return;
  }
  if (v.is<bool>()) {
    dst[key] = v.as<bool>() ? "true" : "false";
    return;
  }
  if (v.is<float>() || v.is<double>() || v.is<int>() || v.is<long>() || v.is<unsigned>()) {
    dst[key] = v;
    return;
  }
  String s = strVal(v);
  if (s.length()) dst[key] = s;
}

static void mapCursorMqtt(JsonObjectConst src, JsonObject dst) {
  putMapped(dst, "c_plan", src["tarif"]);
  if (dst["c_plan"].isNull()) putMapped(dst, "c_plan", src["plan"]);
  if (dst["c_plan"].isNull()) putMapped(dst, "c_plan", src["plan_type"]);
  putMapped(dst, "c_start", src["abrechnungsbeginn"]);
  putMapped(dst, "c_reset", src["abrechnungsende"]);
  putMapped(dst, "c_models_u", src["cursor_models_verbraucht"]);
  putMapped(dst, "c_models_r", src["cursor_models_verbleibend"]);
  putMapped(dst, "c_other_u", src["other_models_verbraucht"]);
  putMapped(dst, "c_other_r", src["other_models_verbleibend"]);
  putMapped(dst, "c_od_u", src["on_demand_verbraucht"]);
  putMapped(dst, "c_od_r", src["on_demand_verbleibend"]);
  putMapped(dst, "c_od_l", src["on_demand_limit"]);
}

static void mapCodexMqtt(JsonObjectConst src, JsonObject dst) {
  putMapped(dst, "x_plan", src["plan_type"]);
  if (dst["x_plan"].isNull()) putMapped(dst, "x_plan", src["plan"]);
  if (dst["x_plan"].isNull()) putMapped(dst, "x_plan", src["tarif"]);
  putMapped(dst, "x_5h", src["5_hour_usage"]);
  putMapped(dst, "x_5h_r", src["5_hour_usage_reset_time"]);
  putMapped(dst, "x_week", src["weekly_usage"]);
  putMapped(dst, "x_week_r", src["weekly_usage_reset_time"]);
  putMapped(dst, "x_pace", src["week_usage_pace"]);
  // Yellow ring uses limit_reset_credits; keep credit_balance as fallback.
  putMapped(dst, "x_credits", src["limit_reset_credits"]);
  if (dst["x_credits"].isNull()) putMapped(dst, "x_credits", src["credit_balance"]);
  putMapped(dst, "x_err", src["api_error"]);
}

static void mapClaudeMqtt(JsonObjectConst src, JsonObject dst) {
  putMapped(dst, "l_sess", src["session_usage"]);
  putMapped(dst, "l_sess_r", src["session_reset_time"]);
  putMapped(dst, "l_week", src["week_usage"]);
  putMapped(dst, "l_week_all", src["weekly_all_models_limit_usage"]);
  putMapped(dst, "l_week_r", src["weekly_reset_time"]);
  putMapped(dst, "l_pace", src["week_usage_pace"]);
  putMapped(dst, "l_credits", src["extra_usage_credits"]);
  putMapped(dst, "l_err", src["api_error"]);
}

static void markMqttStatus(UsageSnapshot &out) {
  if (out.ok && out.status.startsWith("online")) out.status = "online (MQTT)";
}

bool haUsageApplyMqttJson(const char *provider, JsonObjectConst root, UsageSnapshot &out) {
  if (!provider || root.isNull()) return false;
  JsonDocument mapped;
  JsonObject dst = mapped.to<JsonObject>();
  if (!strcasecmp(provider, "cursor")) {
    mapCursorMqtt(root, dst);
    fillCursor(dst, out);
    // HA MQTT On-Demand values are cents; display as euros.
    if (out.tertiary.monetary) {
      if (out.tertiary.usedAmount >= 0) out.tertiary.usedAmount /= 100.0f;
      if (out.tertiary.limitAmount >= 0) out.tertiary.limitAmount /= 100.0f;
      out.tertiary.currencySymbol = "€";
    }
    markMqttStatus(out);
  } else if (!strcasecmp(provider, "codex")) {
    mapCodexMqtt(root, dst);
    fillCodex(dst, out);
    markMqttStatus(out);
  } else if (!strcasecmp(provider, "claude")) {
    mapClaudeMqtt(root, dst);
    fillClaude(dst, out);
    markMqttStatus(out);
  } else {
    return false;
  }
  out.receivedAtMs = millis();
  return out.ok || out.primary.usedPercent >= 0 || out.secondary.usedPercent >= 0 || out.credits >= 0;
}

bool haUsageFetchAll(const AppConfig &cfg, UsageSnapshot &cursor, UsageSnapshot &codex,
                     UsageSnapshot &claude, String &error) {
  JsonDocument doc;
  if (!haRequestTemplate(cfg, doc, error)) return false;
  JsonObjectConst root = doc.as<JsonObjectConst>();
  if (root.isNull()) {
    error = "HA template did not return an object";
    return false;
  }
  return haUsageApplyDocument(root, cursor, codex, claude);
}
