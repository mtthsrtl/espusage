#include "AppConfig.h"
#include <Preferences.h>

static Preferences prefs;
static constexpr uint8_t UI_CONFIG_VERSION = 4;

bool loadConfig(AppConfig &c) {
  if (!prefs.begin("espusage", true)) return false;
  c.wifiSsid = prefs.getString("ssid", "");
  c.wifiPassword = prefs.getString("wifi_pw", "");
  c.wifiProvisioned = prefs.getBool("wifi_saved", false);
  c.hostname = prefs.getString("host", "espusage");
  c.codex.enabled = prefs.getBool("codex_on", false);
  c.codex.endpoint = prefs.getString("codex_url", "");
  c.codex.token = prefs.getString("codex_tok", "");
  c.codex.session = prefs.getString("codex_sess", "");
  c.codex.accountId = prefs.getString("codex_acct", "");
  c.codexCreditsFallback = prefs.getBool("cdx_credits", false);
  c.tokenApiKey = prefs.getString("token_api_key", "");
  c.cursor.enabled = prefs.getBool("cursor_on", false);
  c.cursor.endpoint = prefs.getString("cursor_url", "https://cursor.com/api/usage-summary");
  c.cursor.token = prefs.getString("cursor_tok", "");
  c.cursor.session = prefs.getString("cursor_sess", "");
  c.claude.enabled = prefs.getBool("claude_on", false);
  c.claude.endpoint = prefs.getString("claude_url", "");
  c.claude.token = prefs.getString("claude_tok", "");
  c.claude.session = prefs.getString("claude_sess", "");
  c.claude.accountId = prefs.getString("claude_acct", "");
  c.claudePlan = prefs.getString("claude_plan", "");
  c.brightness = prefs.getUChar("bright", 85);
  // MQTT-only: refresh is seconds (default 15). Old minute key is ignored.
  c.refreshSeconds = constrain(prefs.getUShort("refresh_s", 15), (uint16_t)5, (uint16_t)3600);
  c.warningPercent = prefs.getUChar("warn_pct", 70);
  c.criticalPercent = prefs.getUChar("crit_pct", 90);
  c.overpaceColor = prefs.getUInt("over_color", 0xDDF542) & 0xFFFFFF;
  c.warningColor = prefs.getUInt("warn_color", 0xF0A020) & 0xFFFFFF;
  c.backgroundColor = prefs.getUInt("bg_color", 0x000000) & 0xFFFFFF;
  c.paceIndicatorColor = prefs.getUInt("pace_color", 0xFFFFFF) & 0xFFFFFF;
  c.paceIndicatorGlowColor = prefs.getUInt("pace_glow_color", c.paceIndicatorColor) & 0xFFFFFF;
  c.paceIndicatorGlow = prefs.getBool("pace_glow", false);
  c.verifyTls = prefs.getBool("tls", true);
  c.displayStyle = prefs.getUChar("ui_style", 0);
  if (c.displayStyle > 4) c.displayStyle = 0;
  c.displayAvailable = prefs.getBool("ui_remaining", false);
  c.displayOffEnabled = prefs.getBool("off_on", false);
  c.automaticRebootEnabled = prefs.getBool("reboot_on", false);
  c.automaticRebootHours = constrain(prefs.getUShort("reboot_hours", 2), (uint16_t)1, (uint16_t)168);
  c.displayOffFromMinutes = prefs.getUShort("off_from", 22 * 60);
  c.displayOffUntilMinutes = prefs.getUShort("off_until", 7 * 60);
  if (c.displayOffFromMinutes > 1439) c.displayOffFromMinutes = 22 * 60;
  if (c.displayOffUntilMinutes > 1439) c.displayOffUntilMinutes = 7 * 60;
  c.showCursorModels = prefs.getBool("show_cur_main", true);
  c.showCursorOther = prefs.getBool("show_cur_other", true);
  c.showCursorOnDemand = prefs.getBool("show_cur_od", false);
  c.showCursorThirtyMinute = prefs.getBool("show_cur_30m", false);
  uint8_t uiConfigVersion = prefs.getUChar("ui_ver", 0);
  c.showCodexFiveHour = prefs.getBool("show_cdx_5h", true);
  c.showCodexWeekly = prefs.getBool("show_cdx_7d", true);
  c.showCodexThirtyMinute = prefs.getBool("show_cdx_30m", false);
  c.bambu.enabled = prefs.getBool("bambu_on", false);
  c.bambu.mode = prefs.getUChar("bambu_mode", 0) ? 1 : 0;
  c.bambu.region = prefs.getUChar("bambu_region", 0) ? 1 : 0;
  c.bambu.host = prefs.getString("bambu_host", "");
  c.bambu.serial = prefs.getString("bambu_serial", "");
  c.bambu.accessCode = prefs.getString("bambu_code", "");
  c.bambu.account = prefs.getString("bambu_acct", "");
  c.bambu.password = prefs.getString("bambu_pw", "");
  c.bambu.verifyCode = prefs.getString("bambu_vcode", "");
  c.bambu.userId = prefs.getString("bambu_user", "");
  c.bambu.cloudToken = prefs.getString("bambu_token", "");
  c.ha.enabled = prefs.getBool("ha_on", false);
  c.ha.url = prefs.getString("ha_url", "http://192.168.178.110:8123");
  if (!c.ha.url.length()) c.ha.url = "http://192.168.178.110:8123";
  c.ha.token = prefs.getString("ha_tok", "");
  c.mqtt.enabled = prefs.getBool("mqtt_on", true);
  c.mqtt.discovery = prefs.getBool("mqtt_disc", true);
  c.mqtt.port = prefs.getUShort("mqtt_port", 1883);
  if (c.mqtt.port == 0) c.mqtt.port = 1883;
  c.mqtt.host = prefs.getString("mqtt_host", "192.168.178.110");
  if (!c.mqtt.host.length()) c.mqtt.host = "192.168.178.110";
  c.mqtt.user = prefs.getString("mqtt_user", "");
  c.mqtt.password = prefs.getString("mqtt_pw", "");
  c.mqtt.prefix = prefs.getString("mqtt_prefix", "espusage");
  if (!c.mqtt.prefix.length()) c.mqtt.prefix = "espusage";
  c.shelly.enabled = prefs.getBool("shelly_on", false);
  c.shelly.deviceId = prefs.getString("shelly_id", "XB137192906598743");
  if (!c.shelly.deviceId.length()) c.shelly.deviceId = "XB137192906598743";
  c.shelly.mac = prefs.getString("shelly_mac", "7c:c6:b6:76:a9:57");
  c.shelly.server = prefs.getString("shelly_srv", "");
  c.shelly.authKey = prefs.getString("shelly_key", "");
  c.shelly.okMax = prefs.getUChar("shelly_ok", 32);
  c.shelly.goodMax = prefs.getUChar("shelly_good", 40);
  c.shelly.warnMax = prefs.getUChar("shelly_warn", 45);
  c.shelly.pollSeconds = constrain(prefs.getUShort("shelly_poll", 60), (uint16_t)15, (uint16_t)3600);
  if (c.shelly.okMax >= c.shelly.goodMax) c.shelly.goodMax = constrain((uint8_t)(c.shelly.okMax + 1), (uint8_t)1, (uint8_t)99);
  if (c.shelly.goodMax >= c.shelly.warnMax) c.shelly.warnMax = constrain((uint8_t)(c.shelly.goodMax + 1), (uint8_t)2, (uint8_t)100);
  c.power.enabled = prefs.getBool("power_on", false);
  c.power.printerHost = prefs.getString("power_a1_ip", "192.168.178.27");
  if (!c.power.printerHost.length()) c.power.printerHost = "192.168.178.27";
  c.power.printerId = prefs.getString("power_a1_id", "e465b8b149b4");
  c.power.printerChannel = prefs.getUChar("power_a1_ch", 0);
  c.power.dryerHost = prefs.getString("power_dry_ip", "192.168.178.197");
  if (!c.power.dryerHost.length()) c.power.dryerHost = "192.168.178.197";
  c.power.dryerId = prefs.getString("power_dry_id", "d0cf13c7fdc8");
  c.power.dryerChannel = prefs.getUChar("power_dry_ch", 0);
  c.power.pollSeconds = constrain(prefs.getUShort("power_poll", 15), (uint16_t)5, (uint16_t)600);
  prefs.end();
  if (uiConfigVersion < UI_CONFIG_VERSION && prefs.begin("espusage", false)) {
    prefs.remove("codex_evt_url");
    prefs.putUChar("ui_ver", UI_CONFIG_VERSION);
    prefs.end();
    Serial.println("[config][nvs] Display settings migrated; Codex 5-hour row enabled");
  }
  return true;
}

bool saveConfig(const AppConfig &c) {
  if (!prefs.begin("espusage", false)) return false;
  prefs.putString("ssid", c.wifiSsid); prefs.putString("wifi_pw", c.wifiPassword);
  prefs.putBool("wifi_saved", c.wifiProvisioned && c.wifiSsid.length() > 0);
  prefs.putString("host", c.hostname);
  prefs.putBool("codex_on", c.codex.enabled); prefs.putString("codex_url", c.codex.endpoint);
  prefs.putString("codex_tok", c.codex.token); prefs.putString("codex_sess", c.codex.session);
  prefs.putString("codex_acct", c.codex.accountId);
  prefs.putBool("cdx_credits", c.codexCreditsFallback);
  prefs.putString("token_api_key", c.tokenApiKey);
  prefs.putBool("cursor_on", c.cursor.enabled); prefs.putString("cursor_url", c.cursor.endpoint);
  prefs.putString("cursor_tok", c.cursor.token); prefs.putString("cursor_sess", c.cursor.session);
  prefs.putBool("claude_on", c.claude.enabled); prefs.putString("claude_url", c.claude.endpoint);
  prefs.putString("claude_tok", c.claude.token); prefs.putString("claude_sess", c.claude.session);
  prefs.putString("claude_acct", c.claude.accountId);
  prefs.putString("claude_plan", c.claudePlan);
  prefs.putUChar("bright", c.brightness);
  prefs.putUShort("refresh_s", constrain(c.refreshSeconds, (uint16_t)5, (uint16_t)3600));
  prefs.putUChar("warn_pct", c.warningPercent); prefs.putUChar("crit_pct", c.criticalPercent);
  prefs.putUInt("over_color", c.overpaceColor & 0xFFFFFF); prefs.putUInt("warn_color", c.warningColor & 0xFFFFFF);
  prefs.putUInt("bg_color", c.backgroundColor & 0xFFFFFF);
  prefs.putUInt("pace_color", c.paceIndicatorColor & 0xFFFFFF);
  prefs.putUInt("pace_glow_color", c.paceIndicatorGlowColor & 0xFFFFFF);
  prefs.putBool("pace_glow", c.paceIndicatorGlow);
  prefs.putBool("tls", c.verifyTls);
  prefs.putUChar("ui_style", c.displayStyle);
  prefs.putBool("ui_remaining", c.displayAvailable);
  prefs.putBool("off_on", c.displayOffEnabled);
  prefs.putBool("reboot_on", c.automaticRebootEnabled);
  prefs.putUShort("reboot_hours", constrain(c.automaticRebootHours, (uint16_t)1, (uint16_t)168));
  prefs.putUShort("off_from", c.displayOffFromMinutes > 1439 ? 1439 : c.displayOffFromMinutes);
  prefs.putUShort("off_until", c.displayOffUntilMinutes > 1439 ? 1439 : c.displayOffUntilMinutes);
  prefs.putBool("show_cur_main", c.showCursorModels); prefs.putBool("show_cur_other", c.showCursorOther);
  prefs.putBool("show_cur_od", c.showCursorOnDemand); prefs.putBool("show_cur_30m", c.showCursorThirtyMinute);
  prefs.remove("codex_evt_url");
  prefs.putBool("show_cdx_5h", c.showCodexFiveHour); prefs.putBool("show_cdx_7d", c.showCodexWeekly); prefs.putBool("show_cdx_30m", c.showCodexThirtyMinute);
  prefs.putBool("bambu_on", c.bambu.enabled);
  prefs.putUChar("bambu_mode", c.bambu.mode ? 1 : 0);
  prefs.putUChar("bambu_region", c.bambu.region ? 1 : 0);
  prefs.putString("bambu_host", c.bambu.host);
  prefs.putString("bambu_serial", c.bambu.serial);
  prefs.putString("bambu_code", c.bambu.accessCode);
  prefs.putString("bambu_acct", c.bambu.account);
  prefs.putString("bambu_pw", c.bambu.password);
  prefs.putString("bambu_vcode", c.bambu.verifyCode);
  prefs.putString("bambu_user", c.bambu.userId);
  prefs.putString("bambu_token", c.bambu.cloudToken);
  prefs.putBool("ha_on", c.ha.enabled);
  prefs.putString("ha_url", c.ha.url.length() ? c.ha.url : "http://192.168.178.110:8123");
  prefs.putString("ha_tok", c.ha.token);
  prefs.putBool("mqtt_on", c.mqtt.enabled);
  prefs.putBool("mqtt_disc", c.mqtt.discovery);
  prefs.putUShort("mqtt_port", c.mqtt.port ? c.mqtt.port : 1883);
  prefs.putString("mqtt_host", c.mqtt.host);
  prefs.putString("mqtt_user", c.mqtt.user);
  prefs.putString("mqtt_pw", c.mqtt.password);
  prefs.putString("mqtt_prefix", c.mqtt.prefix.length() ? c.mqtt.prefix : "espusage");
  prefs.putBool("shelly_on", c.shelly.enabled);
  prefs.putString("shelly_id", c.shelly.deviceId.length() ? c.shelly.deviceId : "XB137192906598743");
  prefs.putString("shelly_mac", c.shelly.mac);
  prefs.putString("shelly_srv", c.shelly.server);
  prefs.putString("shelly_key", c.shelly.authKey);
  prefs.putUChar("shelly_ok", c.shelly.okMax);
  prefs.putUChar("shelly_good", c.shelly.goodMax);
  prefs.putUChar("shelly_warn", c.shelly.warnMax);
  prefs.putUShort("shelly_poll", constrain(c.shelly.pollSeconds, (uint16_t)15, (uint16_t)3600));
  prefs.putBool("power_on", c.power.enabled);
  prefs.putString("power_a1_ip", c.power.printerHost.length() ? c.power.printerHost : "192.168.178.27");
  prefs.putString("power_a1_id", c.power.printerId.length() ? c.power.printerId : "e465b8b149b4");
  prefs.putUChar("power_a1_ch", c.power.printerChannel);
  prefs.putString("power_dry_ip", c.power.dryerHost.length() ? c.power.dryerHost : "192.168.178.197");
  prefs.putString("power_dry_id", c.power.dryerId.length() ? c.power.dryerId : "d0cf13c7fdc8");
  prefs.putUChar("power_dry_ch", c.power.dryerChannel);
  prefs.putUShort("power_poll", constrain(c.power.pollSeconds, (uint16_t)5, (uint16_t)600));
  prefs.putUChar("ui_ver", UI_CONFIG_VERSION);
  prefs.end();
  return true;
}

bool saveWifiConfig(AppConfig &c, const String &ssid, const String &password) {
  String cleanSsid = ssid;
  cleanSsid.trim();
  if (!cleanSsid.length() || cleanSsid.length() > 32 || password.length() > 64) return false;
  if (!prefs.begin("espusage", false)) return false;
  bool ok = prefs.putString("ssid", cleanSsid) > 0;
  prefs.putString("wifi_pw", password);
  ok = prefs.putBool("wifi_saved", true) && ok;
  prefs.end();
  if (ok) { c.wifiSsid = cleanSsid; c.wifiPassword = password; c.wifiProvisioned = true; }
  return ok;
}

bool eraseWifiConfig(AppConfig &c) {
  if (!prefs.begin("espusage", false)) return false;
  bool ok = prefs.remove("ssid") || !prefs.isKey("ssid");
  prefs.remove("wifi_pw");
  prefs.remove("wifi_saved");
  prefs.end();
  c.wifiSsid = ""; c.wifiPassword = ""; c.wifiProvisioned = false;
  return ok;
}

void eraseConfig() { if (prefs.begin("espusage", false)) { prefs.clear(); prefs.end(); } }

