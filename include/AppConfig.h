#pragma once
#include <Arduino.h>

struct ProviderConfig {
  bool enabled = false;
  String endpoint;
  String token;
  String session;
  String accountId;
};

struct BambuConfig {
  bool enabled = false;
  uint8_t mode = 0;   // 0=local, 1=cloud
  uint8_t region = 0; // 0=global, 1=cn
  String host;
  String serial;
  String accessCode;
  String account;      // cloud email / username
  String password;     // cloud password
  String verifyCode;   // one-time email/SMS code when Bambu asks for verifyCode
  String userId;       // cached MQTT uid (from login)
  String cloudToken;   // cached access token (from login)
};

struct HaUsageConfig {
  bool enabled = false;  // deprecated: AI usage is MQTT-only
  String url = "http://192.168.178.110:8123";
  String token;
};

struct MqttConfig {
  bool enabled = true;
  bool discovery = true;
  uint16_t port = 1883;
  String host = "192.168.178.110";
  String user;
  String password;
  String prefix = "espusage";
};

struct ShellyConfig {
  bool enabled = false;
  String deviceId = "XB137192906598743";
  String mac = "7c:c6:b6:76:a9:57";
  String server;       // e.g. shelly-42-eu.shelly.cloud (no https://)
  String authKey;
  uint8_t okMax = 32;      // < okMax: green
  uint8_t goodMax = 40;    // < goodMax: light green
  uint8_t warnMax = 45;    // < warnMax: orange; else red
  uint16_t pollSeconds = 60;
};

struct ShellyPowerConfig {
  bool enabled = true;
  String printerHost = "192.168.178.27";
  String printerId = "e465b8b149b4";
  uint8_t printerChannel = 0;
  String dryerHost = "192.168.178.197";
  String dryerId = "d0cf13c7fdc8";
  uint8_t dryerChannel = 0;
  uint16_t pollSeconds = 15;
};

struct AppConfig {
  String wifiSsid;
  String wifiPassword;
  bool wifiProvisioned = false;
  String hostname = "espusage";
  ProviderConfig codex;
  ProviderConfig cursor;
  ProviderConfig claude;
  String claudePlan;  // cached PRO/MAX badge across reboots
  BambuConfig bambu;
  HaUsageConfig ha;
  MqttConfig mqtt;
  ShellyConfig shelly;
  ShellyPowerConfig power;
  String tokenApiKey;
  bool codexCreditsFallback = false;
  uint8_t brightness = 85;
  uint16_t refreshSeconds = 15;
  uint8_t warningPercent = 70;
  uint8_t criticalPercent = 90;
  uint32_t overpaceColor = 0xDDF542;
  uint32_t warningColor = 0xF0A020;
  uint32_t backgroundColor = 0x000000;
  uint32_t paceIndicatorColor = 0xFFFFFF;
  uint32_t paceIndicatorGlowColor = 0xFFFFFF;
  bool paceIndicatorGlow = false;
  bool verifyTls = true;
  uint8_t displayStyle = 0;
  bool displayAvailable = false;
  bool displayOffEnabled = false;
  bool automaticRebootEnabled = false;
  uint16_t automaticRebootHours = 2;
  uint16_t displayOffFromMinutes = 22 * 60;
  uint16_t displayOffUntilMinutes = 7 * 60;
  bool showCursorModels = true;
  bool showCursorOther = true;
  bool showCursorOnDemand = false;
  bool showCursorThirtyMinute = false;
  bool showCodexFiveHour = true;
  bool showCodexWeekly = true;
  bool showCodexThirtyMinute = false;
};

bool loadConfig(AppConfig &cfg);
bool saveConfig(const AppConfig &cfg);
bool saveWifiConfig(AppConfig &cfg, const String &ssid, const String &password);
bool eraseWifiConfig(AppConfig &cfg);
void eraseConfig();

