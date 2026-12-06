#include "WebPortal.h"
#include "Display.h"
#include "BuildInfo.h"
#include "HaSensors.h"
#include "HaMqtt.h"
#include "providers/ClaudeProvider.h"
#include "providers/HttpJson.h"
#include "LoopWatch.h"
#include <WebServer.h>
#include <Update.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <esp_system.h>

static WebServer server(80);
static AppConfig *cfg;
static bool isSetupMode;
static UsageRefreshHandler requestUsageRefresh;
static ViewChangeHandler requestViewChange;
static BambuSessionHandler applyBambuSession;
static ShellySessionHandler applyShellySession;
static ShellyRefreshHandler requestShellyRefresh;
static ShellyStatus latestShelly;
static bool hasShellySnapshot = false;
static UsageSnapshot latestCodex;
static UsageSnapshot latestCursor;
static UsageSnapshot latestClaude;
static BambuStatus latestPrint;
static bool hasUsageSnapshot = false;
static bool hasPrintSnapshot = false;

static bool hasArgValue(const String &name, const String &value) {
  for (uint8_t i = 0; i < server.args(); ++i)
    if (server.argName(i) == name && server.arg(i) == value) return true;
  return false;
}

static bool isPrivateLanClient() {
  IPAddress ip = server.client().remoteIP();
  // RFC1918 + link-local: home-lab token sync without remembering the webhook key.
  if (ip[0] == 10) return true;
  if (ip[0] == 192 && ip[1] == 168) return true;
  if (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) return true;
  if (ip[0] == 127) return true;
  return false;
}

static bool authorizeSensitiveApi() {
  String provided = server.arg("api_key");
  provided.trim();
  const bool keyConfigured = cfg && cfg->tokenApiKey.length() >= 12;
  if (provided.length()) {
    if (!keyConfigured || provided != cfg->tokenApiKey) {
      server.send(401,"application/json","{\"ok\":false,\"error\":\"invalid API key\"}");
      return false;
    }
    return true;
  }
  // No key in request: allow from private LAN so sync-tokens.ps1 is one click.
  if (isPrivateLanClient()) return true;
  if (!keyConfigured) {
    server.send(403,"application/json","{\"ok\":false,\"error\":\"API key is not configured\"}");
    return false;
  }
  server.send(401,"application/json","{\"ok\":false,\"error\":\"api_key required outside LAN\"}");
  return false;
}

static void writeBigEndian32(uint32_t value, uint8_t *out) {
  out[0] = value >> 24; out[1] = value >> 16; out[2] = value >> 8; out[3] = value;
}

static uint32_t pngCrcUpdate(uint32_t crc, const uint8_t *data, size_t length) {
  while (length--) {
    crc ^= *data++;
    for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320UL & (0U - (crc & 1U)));
  }
  return crc;
}

static void sendDisplayScreenshot() {
  const uint16_t *framebuffer = displayGetFramebuffer();
  if (!framebuffer) { server.send(503, "text/plain", "Display framebuffer unavailable."); return; }
  constexpr uint16_t width = 480, height = 480;
  constexpr uint32_t rowSize = 1 + width * 3;
  constexpr uint32_t rawSize = rowSize * height;
  constexpr uint32_t blockCount = (rawSize + 65534) / 65535;
  constexpr uint32_t idatSize = 2 + blockCount * 5 + rawSize + 4;
  constexpr uint32_t fileSize = 8 + 12 + 13 + 12 + idatSize + 12;
  server.sendHeader("Content-Disposition", "attachment; filename=espusage-live.png");
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(fileSize); server.send(200, "image/png", "");
  WiFiClient client = server.client();
  const uint8_t signature[8] = {137,80,78,71,13,10,26,10}; client.write(signature, 8);
  uint8_t ihdr[25] = {}; writeBigEndian32(13, ihdr); memcpy(ihdr + 4, "IHDR", 4);
  writeBigEndian32(width, ihdr + 8); writeBigEndian32(height, ihdr + 12); ihdr[16] = 8; ihdr[17] = 2;
  uint32_t ihdrCrc = pngCrcUpdate(0xFFFFFFFF, ihdr + 4, 17) ^ 0xFFFFFFFF; writeBigEndian32(ihdrCrc, ihdr + 21); client.write(ihdr, 25);
  uint8_t idatHeader[8]; writeBigEndian32(idatSize, idatHeader); memcpy(idatHeader + 4, "IDAT", 4); client.write(idatHeader, 8);
  uint32_t crc = pngCrcUpdate(0xFFFFFFFF, idatHeader + 4, 4), adlerA = 1, adlerB = 0;
  const uint8_t zlibHeader[2] = {0x78,0x01}; client.write(zlibHeader, 2); crc = pngCrcUpdate(crc, zlibHeader, 2);
  uint8_t output[1024]; uint32_t rawOffset = 0;
  while (rawOffset < rawSize && client.connected()) {
    uint16_t blockLength = min((uint32_t)65535, rawSize - rawOffset);
    uint8_t blockHeader[5] = {uint8_t(rawOffset + blockLength == rawSize), uint8_t(blockLength), uint8_t(blockLength >> 8), uint8_t(~blockLength), uint8_t((~blockLength) >> 8)};
    client.write(blockHeader, 5); crc = pngCrcUpdate(crc, blockHeader, 5);
    uint32_t blockRemaining = blockLength;
    while (blockRemaining && client.connected()) {
      size_t count = min((uint32_t)sizeof(output), blockRemaining);
      for (size_t i = 0; i < count; ++i) {
        uint32_t position = rawOffset + i, column = position % rowSize;
        uint8_t value = 0;
        if (column) {
          uint32_t y = position / rowSize, component = column - 1, x = component / 3;
          uint16_t pixel = framebuffer[y * width + x];
          switch (component % 3) {
            case 0: value = ((pixel >> 11) & 0x1F) * 255 / 31; break;
            case 1: value = ((pixel >> 5) & 0x3F) * 255 / 63; break;
            default: value = (pixel & 0x1F) * 255 / 31;
          }
        }
        output[i] = value; adlerA = (adlerA + value) % 65521; adlerB = (adlerB + adlerA) % 65521;
      }
      client.write(output, count); crc = pngCrcUpdate(crc, output, count); rawOffset += count; blockRemaining -= count;
    }
  }
  uint8_t trailer[16]; writeBigEndian32((adlerB << 16) | adlerA, trailer); client.write(trailer, 4); crc = pngCrcUpdate(crc, trailer, 4) ^ 0xFFFFFFFF;
  writeBigEndian32(crc, trailer); client.write(trailer, 4); writeBigEndian32(0, trailer); memcpy(trailer + 4, "IEND", 4);
  uint32_t iendCrc = pngCrcUpdate(0xFFFFFFFF, trailer + 4, 4) ^ 0xFFFFFFFF; writeBigEndian32(iendCrc, trailer + 8); client.write(trailer, 12);
}

static String formatClockMinutes(uint16_t minutes) {
  char value[6];
  snprintf(value, sizeof(value), "%02u:%02u", minutes / 60, minutes % 60);
  return String(value);
}

static bool parseClockMinutes(const String &value, uint16_t &minutes) {
  if (value.length() != 5 || value[2] != ':' || !isDigit(value[0]) || !isDigit(value[1]) ||
      !isDigit(value[3]) || !isDigit(value[4])) return false;
  int hour = value.substring(0, 2).toInt(), minute = value.substring(3, 5).toInt();
  if (hour > 23 || minute > 59) return false;
  minutes = hour * 60 + minute;
  return true;
}

static bool parseHtmlColor(String value, uint32_t &color) {
  value.trim();
  if (value.startsWith("#")) value.remove(0, 1);
  if (value.length() != 6) return false;
  for (uint8_t i = 0; i < 6; ++i) if (!isHexadecimalDigit(value[i])) return false;
  color = strtoul(value.c_str(), nullptr, 16) & 0xFFFFFF;
  return true;
}

static String formatHtmlColor(uint32_t color) {
  char value[8];
  snprintf(value, sizeof(value), "#%06lX", (unsigned long)(color & 0xFFFFFF));
  return String(value);
}

static const char OTA_SUCCESS_PAGE[] PROGMEM = R"HTML(
<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1"><title>ESP Usage update</title>
<style>:root{color-scheme:dark}body{font:16px system-ui;background:#090c11;color:#edf2f7;max-width:620px;margin:40px auto;padding:20px}main{background:#131820;border:1px solid #2a323d;border-radius:16px;padding:24px}p{color:#aeb8c4;line-height:1.55}a{display:inline-block;margin-top:12px;padding:12px 18px;border-radius:9px;background:#10a37f;color:#fff;text-decoration:none;font-weight:700}</style></head>
<body><main><h1>Firmware update complete</h1><p>ESP Usage is restarting. Wait a few seconds, then return to the web UI.</p><a href="/">Back to ESP Usage</a></main></body></html>
)HTML";

static const char OTA_FAILURE_PAGE[] PROGMEM = R"HTML(
<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1"><title>ESP Usage update</title>
<style>:root{color-scheme:dark}body{font:16px system-ui;background:#090c11;color:#edf2f7;max-width:620px;margin:40px auto;padding:20px}main{background:#131820;border:1px solid #2a323d;border-radius:16px;padding:24px}p{color:#f2b8b5;line-height:1.55}a{display:inline-block;margin-top:12px;padding:12px 18px;border-radius:9px;background:#263241;color:#fff;text-decoration:none;font-weight:700}</style></head>
<body><main><h1>Firmware update failed</h1><p>The firmware could not be installed. The current firmware remains active.</p><a href="/">Back to ESP Usage</a></main></body></html>
)HTML";

static const char CONFIG_SUCCESS_PAGE[] PROGMEM = R"HTML(
<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1"><title>ESP Usage settings</title>
<style>:root{color-scheme:dark}body{font:16px system-ui;background:#090c11;color:#edf2f7;max-width:620px;margin:40px auto;padding:20px}main{background:#131820;border:1px solid #2a323d;border-radius:16px;padding:24px}p{color:#aeb8c4;line-height:1.55}a{display:inline-block;margin-top:12px;padding:12px 18px;border-radius:9px;background:#10a37f;color:#fff;text-decoration:none;font-weight:700}</style></head>
<body><main><h1>Settings saved</h1><p>ESP Usage is restarting. Wait a few seconds, then return to the web UI.</p><a href="/">Back to ESP Usage</a></main></body></html>
)HTML";

static const char PAGE[] PROGMEM=R"HTML(
<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1"><title>ESP Usage</title>
<style>
  :root{color-scheme:dark}*{box-sizing:border-box}body{font:15px system-ui;background:#090c11;color:#edf2f7;max-width:920px;margin:30px auto;padding:18px}section{background:#131820;border:1px solid #2a323d;border-radius:16px;padding:20px;margin:14px 0}h1{font-size:26px;margin-bottom:6px}h2{font-size:18px}p{color:#aeb8c4;line-height:1.5}label{display:block;color:#aeb8c4;margin:12px 0 5px}input,select{width:100%;padding:12px;border-radius:9px;border:1px solid #354153;background:#0d1117;color:#fff}select[multiple]{min-height:190px;padding:6px}select[multiple] option{padding:9px;border-radius:6px}input[type=checkbox]{width:auto}button,.button{display:inline-block;padding:12px 18px;border:0;border-radius:9px;background:#10a37f;color:#fff;font-weight:700;margin-top:16px;cursor:pointer;text-decoration:none}button.secondary,.button.secondary{background:#263241}button.danger{background:#2a323d;color:#f2b8b5}.row{display:flex;gap:10px;align-items:end}.row>div{flex:1}.grid,.settings-grid,.utility-grid{display:grid;grid-template-columns:1fr 1fr;gap:14px}.settings-grid,.utility-grid{align-items:start}.msg{min-height:20px;color:#72d7b5}.warn{color:#f4a62a}.command{background:#090c11;border:1px solid #2a323d;border-radius:8px;color:#c9d5e3;font:12px ui-monospace,Consolas,monospace;line-height:1.5;overflow:auto;padding:10px;white-space:pre-wrap;user-select:all}.usage-card{background:#0d1117;border:1px solid #2a323d;border-radius:11px;padding:14px}.usage-card h3{margin:0 0 8px}.usage-main{font-size:20px;color:#fff;margin:4px 0}.usage-detail{white-space:pre-line;color:#aeb8c4;line-height:1.55;min-height:92px}.mini{height:36px;display:flex;gap:5px;align-items:end;margin:12px 0 5px}.mini span{display:block;flex:1;min-height:2px;background:#35d078;border-radius:2px 2px 0 0}.usage-card.codex .mini span{background:#8295a8}.partial{color:#f4a62a}.diag{background:#0d1117;border:1px solid #2a323d;border-radius:11px;padding:14px;white-space:pre-wrap;color:#aeb8c4;line-height:1.55;overflow:auto}.ok{color:#72d7b5}.bad{color:#f4a62a}.nav{display:flex;gap:8px;flex-wrap:wrap;margin:20px 0}.nav a{padding:10px 14px;border-radius:9px;background:#171d26;color:#aeb8c4;text-decoration:none}.nav a.active{background:#263241;color:#fff}.switch{display:flex;align-items:center;gap:12px}.switch input{appearance:none;width:46px;height:26px;padding:0;border:0;border-radius:20px;background:#354153;position:relative}.switch input:after{content:'';position:absolute;width:20px;height:20px;left:3px;top:3px;border-radius:50%;background:#fff;transition:.2s}.switch input:checked{background:#10a37f}.switch input:checked:after{transform:translateX(20px)}body:not(.page-wifi)>body,body:not(.page-wifi){}.save-bar{position:sticky;bottom:12px;z-index:5;background:#131820;border:1px solid #2a323d;border-radius:16px;padding:16px 20px;margin:18px 0;display:flex;gap:12px;align-items:center;justify-content:space-between;flex-wrap:wrap}.save-bar p{margin:0;color:#aeb8c4}.save-bar button{margin-top:0}
body .panel{display:none}
body.page-general .panel-general,body.page-display .panel-display,body.page-shelly .panel-shelly,body.page-wifi .panel-wifi,body.page-debug .panel-debug{display:block}
body.page-general .settings-grid,body.page-display .settings-grid,body.page-shelly .settings-grid{display:grid}
body.page-wifi form,body.page-debug form,body.page-wifi .save-bar,body.page-debug .save-bar{display:none}
.setup .advanced,.setup form,.setup .nav,.setup .save-bar{display:none}.setup .panel-wifi{display:block!important}
@media(max-width:760px){.grid,.settings-grid,.utility-grid{display:block}.row{display:block}.usage-card{margin:10px 0}.save-bar{position:static}}
</style></head><body><h1>ESP Usage</h1><p id=intro>Configure the device on your local network.</p><nav class=nav><a href=/ data-page=general>General</a><a href=/display data-page=display>Display</a><a href=/shelly data-page=shelly>Shelly</a><a href=/wifi data-page=wifi>WiFi</a><a href=/debug data-page=debug>Debug</a></nav>
<section class="panel panel-wifi"><h2>Settings / WiFi</h2><p>Choose a detected network, enter its password, then save. Credentials are stored only in ESP32 NVS.</p>
<div class=row><div><label for=networks>Available networks</label><select id=networks><option value="">Scan for networks...</option></select></div><button class=secondary type=button onclick=scan()>Scan again</button></div>
<label for=manual>SSID (or enter a hidden network)</label><input id=manual maxlength=32 autocomplete=off>
<label for=wifi_pw>WiFi password</label><input id=wifi_pw type=password maxlength=64 autocomplete=new-password>
<button type=button onclick=saveWifi()>Save WiFi &amp; restart</button> <button class=danger type=button onclick=resetWifi()>Delete WiFi configuration</button><p class=msg id=wifiMsg></p></section>
<div class="advanced panel panel-debug"><section><h2>Live usage</h2><p>Current provider values and activity for the last 30 minutes. This view contains no access tokens or account identifiers. When Codex and Claude are both configured, the physical display rotates between them every 5 seconds.</p><div class=grid><div class=usage-card><h3>Cursor</h3><div class=usage-main id=cursorMain>Waiting...</div><div class=mini id=cursorChart></div><div class=usage-detail id=cursorDetail></div></div><div class="usage-card codex"><h3>Codex</h3><div class=usage-main id=codexMain>Waiting...</div><div class=mini id=codexChart></div><div class=usage-detail id=codexDetail></div></div><div class="usage-card codex"><h3>Claude</h3><div class=usage-main id=claudeMain>Waiting...</div><div class=mini id=claudeChart></div><div class=usage-detail id=claudeDetail></div></div></div></section></div>
  <form method=post action=/api/config><div class=settings-grid><section class="panel panel-general"><h2>Codex</h2><p class=warn>Codex limit usage uses the current Codex account endpoint. The local access token still expires and must be synced again when authentication fails.</p><label><input type=checkbox name=codex_on> Enabled</label><label class=switch><input type=checkbox name=codex_credits_fallback><span>Show credit balance when a limit is exhausted</span></label><p>An exhausted 5-hour or weekly row switches to credits and automatically returns after its limit resets.</p><label>Codex access_token (empty keeps current)</label><input type=password name=codex_tok autocomplete=new-password><p>PowerShell: copy the local Codex access token:</p><pre class=command>(Get-Content "$env:USERPROFILE\.codex\auth.json" -Raw | ConvertFrom-Json).tokens.access_token | Set-Clipboard</pre><label>ChatGPT account_id, optional (empty keeps current)</label><input type=password name=codex_acct autocomplete=off><p>PowerShell: copy the matching account ID:</p><pre class=command>(Get-Content "$env:USERPROFILE\.codex\auth.json" -Raw | ConvertFrom-Json).tokens.account_id | Set-Clipboard</pre><label>Token webhook API key (empty keeps current)</label><input type=password name=token_api_key autocomplete=new-password minlength=12><p>Required by <code>POST /api/tokens</code>. One-shot PC sync: <code>powershell -File tools\sync-tokens.ps1</code> (Codex+Cursor+Claude). Diagnose: <code>GET /api/diagnostics</code>.</p><label>Custom limit adapter URL (empty uses Codex app token)</label><input name=codex_url></section>
  <section class="panel panel-general"><h2>Claude</h2><p class=warn>claude.ai browser sessionKey cookies are blocked by Cloudflare outside Chrome/Edge (HTTP 403). Use a Claude Code OAuth access token (<code>sk-ant-oat...</code>) instead.</p><label><input type=checkbox name=claude_on> Enabled</label>
  <p><button class=secondary type=button onclick=claudeGoogleLogin()>Open Claude Code login</button></p>
  <p id=claudeLoginMsg class=msg></p>
  <label>Claude Code OAuth access token (empty keeps current)</label><input type=password name=claude_tok autocomplete=new-password>
  <p>PowerShell helper (refreshes <code>%USERPROFILE%\.claude\.credentials.json</code> and pushes the token):</p>
  <pre class=command>.\tools\sync-tokens.ps1</pre>
  <p>First-time Claude OAuth only: <code>.\tools\claude-google-login.ps1</code></p>
  <p>If refresh fails: open Claude Code, complete Google login once, then re-run the helper.</p>
  <p>When Codex and Claude are both enabled with credentials, the display panel rotates every 5 seconds.</p></section>
  <section class="panel panel-general"><h2>Cursor personal</h2><p class=warn>Unofficial read-only dashboard API; may change.</p><label><input type=checkbox name=cursor_on> Enabled</label><label>Usage URL</label><input name=cursor_url value="https://cursor.com/api/usage-summary"><label>Cursor access token (empty keeps current)</label><input type=password name=cursor_tok autocomplete=new-password><p>PowerShell (uses Python included on this computer):</p><pre class=command>python -c 'import os,sqlite3; db=os.path.join(os.environ["APPDATA"],r"Cursor\User\globalStorage\state.vscdb"); print(sqlite3.connect(db).execute("SELECT value FROM ItemTable WHERE key=''cursorAuth/accessToken''").fetchone()[0])' | Set-Clipboard</pre><p>Treat copied tokens as account credentials and use them only on a trusted network.</p></section>
  <section class="panel panel-general"><h2>Bambu Lab A1</h2><p class=warn>Cloudflare often blocks direct ESP login. Prefer PC login script <code>tools/bambu-cloud-login.ps1</code>, which pushes the cloud session to this device. Printer MQTT and AMS stay warm in the background so switching screens is instant.</p><label><input type=checkbox name=bambu_on> Enable print screen</label><label>Connection mode</label><select name=bambu_mode><option value=cloud>Bambu Cloud</option><option value=local>Local MQTT (LAN Only)</option></select><label>Cloud region</label><select name=bambu_region><option value=global>Global</option><option value=cn>China</option></select><label>Bambu account email</label><input name=bambu_acct type=email autocomplete=username placeholder="you@example.com"><label>Bambu password (empty keeps current; ESP login may be blocked)</label><input type=password name=bambu_pw autocomplete=current-password><label>Email verification code (only if Bambu asks)</label><input name=bambu_vcode autocomplete=one-time-code placeholder="6-digit code"><label>Printer serial (optional)</label><input name=bambu_serial autocomplete=off><label>Local printer IP</label><input name=bambu_host autocomplete=off placeholder="only for local mode"><label>Local access code (empty keeps current)</label><input type=password name=bambu_code autocomplete=new-password><p>PC helper: <code>.\tools\bambu-cloud-login.ps1</code> · Screen switch: <code>/api/view?screen=usage|print|toggle</code></p></section>
  <section class="panel panel-shelly"><h2>Shelly BLU H&amp;T (AMS)</h2><p>Cloud humidity/temperature for the AMS on the print screen. Auth key: Shelly App → User settings → Authorization cloud key. Server host looks like <code>shelly-42-eu.shelly.cloud</code>.</p><label><input type=checkbox name=shelly_on> Enable AMS climate</label><label>Cloud server host</label><input name=shelly_srv autocomplete=off placeholder="shelly-XX-eu.shelly.cloud"><label>Device ID</label><input name=shelly_id value="XB137192906598743" autocomplete=off><label>Device MAC (optional)</label><input name=shelly_mac value="7c:c6:b6:76:a9:57" autocomplete=off><label>Cloud auth key (empty keeps current)</label><input type=password name=shelly_key autocomplete=new-password><div class=row><div><label>Green below %</label><input name=shelly_ok type=number min=1 max=98 value=32></div><div><label>Light green below %</label><input name=shelly_good type=number min=2 max=99 value=40></div></div><div class=row><div><label>Orange below % (else red)</label><input name=shelly_warn type=number min=3 max=100 value=45></div><div><label>Poll seconds</label><input name=shelly_poll type=number min=15 max=3600 value=60></div></div></section>
  <section class="panel panel-shelly"><h2>Shelly Power (Print)</h2><p>Power watts on the Bambu print screen. Tries local Plug RPC first, then Shelly cloud with the AMS auth key (needed when UniFi IoT isolation blocks device-to-device LAN).</p><label><input type=checkbox name=power_on checked> Enable power watts</label><div class=row><div><label>A1 printer IP</label><input name=power_a1_ip value="192.168.178.27" autocomplete=off></div><div><label>A1 device ID</label><input name=power_a1_id value="e465b8b149b4" autocomplete=off></div></div><div class=row><div><label>Dryer IP</label><input name=power_dry_ip value="192.168.178.197" autocomplete=off></div><div><label>Dryer device ID</label><input name=power_dry_id value="d0cf13c7fdc8" autocomplete=off></div></div><div class=row><div><label>Poll seconds</label><input name=power_poll type=number min=5 max=600 value=15></div><div><label>Channel</label><input name=power_ch type=number min=0 max=3 value=0></div></div></section>
  <section class="panel panel-general"><h2>Home Assistant MQTT</h2><p>Publish flat usage sensors to your existing broker. HTTP mirrors: <code>/api/ha/sensors</code>, <code>/api/ha/cursor</code>, <code>/api/ha/codex</code>, <code>/api/ha/claude</code>, <code>/api/ha/device</code>.</p><label><input type=checkbox name=mqtt_on> Enable MQTT publish</label><label class=switch><input type=checkbox name=mqtt_disc checked><span>Home Assistant MQTT Discovery</span></label><label>Broker host</label><input name=mqtt_host autocomplete=off placeholder="192.168.1.10"><div class=row><div><label>Port</label><input name=mqtt_port type=number min=1 max=65535 value=1883></div><div><label>Topic prefix</label><input name=mqtt_prefix value=espusage></div></div><label>Username (optional)</label><input name=mqtt_user autocomplete=username><label>Password (empty keeps current)</label><input name=mqtt_pw type=password autocomplete=new-password></section>
  <section class="panel panel-general"><h2>Build</h2><p>Version <strong id=buildVersion>0.9.8.3</strong></p><p>Beta · build date and time use CEST.</p></section>
  <section class="panel panel-display"><h2>Background</h2><p>Choose the base color behind the dashboard panels.</p><label>Background color</label><input name=background_color type=color value="#000000"></section>
  <section class="panel panel-display"><h2>Display</h2><p>Usage screen shows Cursor, Codex and Claude stacked on one view (Models/Other + 5h/Weekly). On Demand and 30-minute charts are removed.</p><label>Dashboard design</label><select name=display_style><option value=panels>Panels - framed sections</option><option value=open>Flat - open sections and larger</option><option value=telemetry>Telemetry - layered signal cards</option></select><label>Displayed values</label><select name=display_mode><option value=used>Used</option><option value=remaining>Remaining</option></select><input type=hidden name=usage_rows value=cursor_models><input type=hidden name=usage_rows value=cursor_other><input type=hidden name=usage_rows value=codex_5h><input type=hidden name=usage_rows value=codex_weekly><h2>Pace indicator</h2><div class=row><div><label>Indicator color</label><input name=pace_indicator_color type=color value="#FFFFFF"></div><div><label>Glow color</label><input name=pace_indicator_glow_color type=color value="#FFFFFF"></div></div><label class=switch><input type=checkbox name=pace_indicator_glow><span>Glow enabled</span></label><h2>Display off schedule</h2><label class=switch><input type=checkbox name=display_off_enabled><span>Display off enabled</span></label><div class=row><div><label>Display off from</label><input name=display_off_from type=time value="22:00"></div><div><label>Display off until</label><input name=display_off_until type=time value="07:00"></div></div><p>Uses Europe/Berlin local time. Touch wakes the display for one minute.</p><h2>Automatic reboot</h2><label class=switch><input type=checkbox name=automatic_reboot_enabled><span>Automatic reboot enabled</span></label><label>Reboot every hours</label><input name=automatic_reboot_hours type=number min=1 max=168 value=2><p>The interval starts again after every reboot.</p><h2>Device and refresh</h2><label>Hostname</label><input name=host value=espusage><div class=row><div><label>Brightness %</label><input name=bright type=number min=1 max=100 value=85></div><div><label>Refresh minutes</label><input name=refresh type=number min=1 max=1440 value=5></div></div><h2>Status thresholds</h2><p>Critical overrides Warning, which overrides Overpace.</p><div class=row><div><label>Overpace color</label><input name=overpace_color type=color value="#DDF542"></div><div><label>Warning color</label><input name=warning_color type=color value="#F0A020"></div></div><div class=row><div><label>Warning from used %</label><input name=warning type=number min=1 max=98 value=70></div><div><label>Critical from used %</label><input name=critical type=number min=2 max=100 value=90></div></div><a class="button secondary" href=/api/screenshot>Download live screenshot</a></section></div>
  <div class=save-bar><p>Speichert alle Einstellungen in NVS und startet neu.</p><button type=submit>Save all settings &amp; restart</button></div></form>
  <div class=utility-grid><section class="panel panel-debug"><h2>Touch diagnostics</h2><p>Live GT911 and I²C data, refreshed every two seconds. Tap the display once and watch whether the counters change.</p><div class=usage-main id=touchMain>Loading...</div><pre class=diag id=touchDetail>Waiting for diagnostics...</pre></section>
  <section class="panel panel-general"><h2>Firmware update</h2><form method=post action=/api/ota enctype=multipart/form-data><input type=file name=firmware accept=.bin><button>Install OTA</button></form></section></div>
<script>
const page=location.pathname=='/display'?'display':location.pathname=='/shelly'?'shelly':location.pathname=='/wifi'?'wifi':location.pathname=='/debug'?'debug':'general';document.body.classList.add('page-'+page);document.querySelector(`[data-page=${page}]`)?.classList.add('active');
const q=s=>document.querySelector(s), msg=t=>q('#wifiMsg').textContent=t;
q('#networks').onchange=()=>{if(q('#networks').value)q('#manual').value=q('#networks').value};
async function scan(){msg('Scanning...');q('#networks').innerHTML='<option value="">Scanning...</option>';try{let r=await fetch('/api/wifi/scan'),a=await r.json();q('#networks').innerHTML='<option value="">Select a network</option>';a.forEach(n=>{let o=document.createElement('option');o.value=n.ssid;o.textContent=`${n.secure?'🔒 ':' '}${n.ssid} (${n.rssi} dBm)`;q('#networks').append(o)});msg(a.length?`${a.length} network(s) found`:'No networks found; you can enter the SSID manually.')}catch(e){msg('Scan failed. Try again.')}}
async function saveWifi(){let ssid=q('#manual').value.trim(),password=q('#wifi_pw').value;if(!ssid){msg('Select or enter a network first.');return}msg('Saving...');let b=new URLSearchParams({ssid,password});let r=await fetch('/api/wifi',{method:'POST',body:b});msg(await r.text())}
async function resetWifi(){if(!confirm('Delete the saved WiFi configuration and start setup mode?'))return;msg('Deleting...');let r=await fetch('/api/wifi',{method:'DELETE'});msg(await r.text())}
const fmt=n=>{n=Number(n||0);return n>=1e9?(n/1e9).toFixed(2)+'B':n>=1e6?(n/1e6).toFixed(2)+'M':n>=1e3?(n/1e3).toFixed(1)+'K':String(n)};
function usageValue(w){if(w.monetary){let c=w.currency||'$',u=Number(w.used_amount||0),l=Number(w.limit_amount);return l>=0?`${c}${u.toFixed(2)} / ${c}${l.toFixed(2)}`:`${c}${u.toFixed(2)}`}return w.used_percent<0?'--':w.used_percent.toFixed(1)+'%'}
function chart(id,buckets,field){let root=q(id),max=Math.max(0,...buckets.map(b=>b.valid?Number(b[field]||0):0));root.replaceChildren();buckets.forEach(b=>{let bar=document.createElement('span'),v=Number(b[field]||0);bar.style.height=(b.valid&&max?Math.max(2,Math.round(34*v/max)):2)+'px';bar.style.opacity=b.valid?'1':'.25';bar.title=b.valid?String(v):'No sample';root.append(bar)})}
function renderCursor(c){let r=c.recent_30m||{},tokens=Number(r.total_tokens||0),partial=r.tokenized_calls<r.calls||r.partial;q('#cursorMain').textContent=!r.available?'NO DATA':r.calls?(r.token_data?`${fmt(tokens)}${partial?'+':''} TOK | ${r.calls} CALLS`:`${r.calls} CALLS | TOK N/A`):'0 CALLS';q('#cursorDetail').textContent=`Models ${c.primary.used_percent<0?'--':c.primary.used_percent.toFixed(1)}% used | Other ${c.secondary.used_percent<0?'--':c.secondary.used_percent.toFixed(1)}% | On Demand ${usageValue(c.tertiary)}\nInput ${fmt(r.input_tokens)} | Output ${fmt(r.output_tokens)}\nCache read ${fmt(r.cache_read_tokens)} | Cache write ${fmt(r.cache_write_tokens)}\nTop model ${r.top_model||'n/a'} | Type ${r.top_kind||'n/a'} | Max Mode ${r.max_mode_calls||0}${r.cost_cents>=0?' | Cost $'+(r.cost_cents/100).toFixed(4):''}\n${partial?'Partial token coverage: some calls did not report tokens.':(r.status||c.status)}`;q('#cursorDetail').classList.toggle('partial',partial);chart('#cursorChart',r.buckets||[],r.token_data&&tokens>0?'tokens':'calls')}
function renderCodex(c){let h=c.primary||{},w=c.secondary||{},r=c.recent_30m||{},valid=(r.buckets||[]).filter(b=>b.valid).length;q('#codexMain').textContent=!r.available?'NO DATA':r.ready?`+${Number(r.delta_pp||0).toFixed(2)} PP`:`COLLECTING 1/2`;q('#codexDetail').textContent=`5-hour ${h.used_percent<0?'--':h.used_percent.toFixed(0)}% used | Weekly ${w.used_percent<0?'--':w.used_percent.toFixed(0)}% used\n5-hour: ${h.reset||'Reset unavailable'}\nWeekly: ${w.reset||'Reset unavailable'}\nMeasurements ${r.samples||0} | Filled 5-minute buckets ${valid}/6\n${r.status||c.status}`;chart('#codexChart',r.buckets||[],'delta_pp')}
function renderClaude(c){let h=c.primary||{},w=c.secondary||{},r=c.recent_30m||{},valid=(r.buckets||[]).filter(b=>b.valid).length;q('#claudeMain').textContent=!r.available?'NO DATA':r.ready?`+${Number(r.delta_pp||0).toFixed(2)} PP`:`COLLECTING 1/2`;q('#claudeDetail').textContent=`5-hour ${h.used_percent<0?'--':h.used_percent.toFixed(0)}% used | Weekly ${w.used_percent<0?'--':w.used_percent.toFixed(0)}% used\n5-hour: ${h.reset||'Reset unavailable'}\nWeekly: ${w.reset||'Reset unavailable'}\nMeasurements ${r.samples||0} | Filled 5-minute buckets ${valid}/6\n${r.status||c.status}`;chart('#claudeChart',r.buckets||[],'delta_pp')}
function claudeGoogleLogin(){window.open('https://claude.ai/code','claude_login');q('#claudeLoginMsg').textContent='Finish Google login in Claude Code / claude.ai/code, then run tools/claude-google-login.ps1 to push the OAuth token.';}
async function loadUsage(){try{let r=await fetch('/api/usage'),u=await r.json();if(u.ready){renderCursor(u.cursor);renderCodex(u.codex);renderClaude(u.claude||{})}}catch(e){q('#cursorMain').textContent=q('#codexMain').textContent=q('#claudeMain').textContent='Unavailable'}}
const hx=n=>'0x'+Number(n||0).toString(16).toUpperCase().padStart(2,'0');
async function loadTouch(){try{let r=await fetch('/api/touch',{cache:'no-store'}),t=await r.json(),working=t.point_frames>0||t.tap_events>0;q('#touchMain').textContent=t.status;q('#touchMain').className='usage-main '+(working?'ok':'bad');q('#touchDetail').textContent=`Controller: ${t.controller}${t.address?' @ '+hx(t.address):''}\nI2C: SDA ${t.sda}, SCL ${t.scl}, 50 kHz | devices: ${t.bus_devices}\nDisplay: RGB 480 x 480 | pixel clock: 10 MHz\nRaw size: ${t.raw_width} x ${t.raw_height}\nLVGL callbacks: ${t.callback_calls} | fallback reads: ${t.fallback_reads} | GT911 polls: ${t.polls}\nState reads: ${t.state_reads} | errors: ${t.state_read_errors} | last state: ${hx(t.last_state)} | touches: ${t.last_touch_count}\nReady frames: ${t.ready_frames} | point frames: ${t.point_frames} | ACK errors: ${t.ack_errors}\nLast point raw: ${t.raw_x}, ${t.raw_y} | display: ${t.display_x}, ${t.display_y} | pressed: ${t.pressed}\nGestures down/up/tap/toggle: ${t.down_events}/${t.up_events}/${t.tap_events}/${t.toggle_events}\nLast event: ${t.last_event} at ${t.last_event_ms} ms\nLast error: ${t.last_error}\nPossible GSL3680 at 0x40: ${t.possible_gsl3680?'yes':'no'} | view: ${t.remaining_view?'remaining':'used'}`;}catch(e){q('#touchMain').textContent='Touch diagnostics unavailable';q('#touchMain').className='usage-main bad'}}
  fetch('/api/status').then(r=>r.json()).then(s=>{if(s.setup_mode){document.body.classList.add('setup');q('#intro').textContent='Setup mode: choose your WiFi network to continue.'}else if(s.ssid){q('#manual').value=s.ssid}q('[name=codex_on]').checked=!!s.codex_configured;q('[name=codex_credits_fallback]').checked=!!s.codex_credits_fallback;q('[name=cursor_on]').checked=!!s.cursor_configured;q('[name=claude_on]').checked=!!s.claude_configured;q('[name=codex_url]').value=s.codex_endpoint||'';q('[name=cursor_url]').value=s.cursor_endpoint||'https://cursor.com/api/usage-summary';q('[name=bambu_on]').checked=!!s.bambu_configured;q('[name=bambu_mode]').value=s.bambu_mode||'cloud';q('[name=bambu_region]').value=s.bambu_region||'global';q('[name=bambu_serial]').value=s.bambu_serial||'';q('[name=bambu_host]').value=s.bambu_host||'';q('[name=bambu_acct]').value=s.bambu_account||'';q('[name=shelly_on]').checked=!!s.shelly_enabled;q('[name=shelly_srv]').value=s.shelly_server||'';q('[name=shelly_id]').value=s.shelly_id||'XB137192906598743';q('[name=shelly_mac]').value=s.shelly_mac||'7c:c6:b6:76:a9:57';q('[name=shelly_ok]').value=s.shelly_ok_max||32;q('[name=shelly_good]').value=s.shelly_good_max||40;q('[name=shelly_warn]').value=s.shelly_warn_max||45;q('[name=shelly_poll]').value=s.shelly_poll_seconds||60;q('[name=power_on]').checked=s.power_enabled!==false;q('[name=power_a1_ip]').value=s.power_a1_ip||'192.168.178.27';q('[name=power_a1_id]').value=s.power_a1_id||'e465b8b149b4';q('[name=power_dry_ip]').value=s.power_dry_ip||'192.168.178.197';q('[name=power_dry_id]').value=s.power_dry_id||'d0cf13c7fdc8';q('[name=power_poll]').value=s.power_poll_seconds||15;q('[name=power_ch]').value=s.power_channel||0;q('[name=mqtt_on]').checked=!!s.mqtt_enabled;q('[name=mqtt_disc]').checked=s.mqtt_discovery!==false;q('[name=mqtt_host]').value=s.mqtt_host||'';q('[name=mqtt_port]').value=s.mqtt_port||1883;q('[name=mqtt_prefix]').value=s.mqtt_prefix||'espusage';q('[name=mqtt_user]').value=s.mqtt_user||'';q('[name=display_style]').value=s.display_style||'panels';q('[name=display_mode]').value=s.display_mode||'used';q('[name=pace_indicator_color]').value=s.pace_indicator_color||'#FFFFFF';q('[name=pace_indicator_glow_color]').value=s.pace_indicator_glow_color||s.pace_indicator_color||'#FFFFFF';q('[name=pace_indicator_glow]').checked=!!s.pace_indicator_glow;q('[name=display_off_enabled]').checked=!!s.display_off_enabled;q('[name=display_off_from]').value=s.display_off_from||'22:00';q('[name=display_off_until]').value=s.display_off_until||'07:00';q('[name=automatic_reboot_enabled]').checked=!!s.automatic_reboot_enabled;q('[name=automatic_reboot_hours]').value=s.automatic_reboot_hours||2;q('[name=host]').value=s.hostname||'espusage';q('[name=bright]').value=s.brightness||85;q('[name=refresh]').value=s.refresh_minutes||5;q('[name=overpace_color]').value=s.overpace_color||'#DDF542';q('[name=warning_color]').value=s.warning_color||'#F0A020';q('[name=warning]').value=s.warning_percent||70;q('[name=critical]').value=s.critical_percent||90;if(s.setup_mode||page==='wifi')scan();if(page==='debug'){loadUsage();loadTouch();setInterval(loadUsage,15000);setInterval(loadTouch,2000)}}).catch(()=>{q('#intro').textContent='Device status unavailable. Reload the page.'});
fetch('/api/status').then(r=>r.json()).then(s=>{q('[name=background_color]').value=s.background_color||'#000000';if(q('#buildVersion'))q('#buildVersion').textContent=s.version||'0.9.8.3'});
</script></body></html>)HTML";

static void addWindowJson(JsonObject target, const UsageWindow &window) {
  target["label"] = window.label;
  target["used_percent"] = window.usedPercent;
  target["elapsed_percent"] = window.elapsedPercent;
  target["monetary"] = window.monetary;
  target["used_amount"] = window.usedAmount;
  target["limit_amount"] = window.limitAmount;
  target["currency"] = window.currencySymbol;
  target["reset"] = window.resetText;
}

static void addRecentJson(JsonObject target, const RecentUsage30m &recent) {
  target["available"] = recent.available;
  target["ready"] = recent.ready;
  target["partial"] = recent.partial;
  target["token_data"] = recent.tokenData;
  target["calls"] = recent.calls;
  target["tokenized_calls"] = recent.tokenizedCalls;
  target["max_mode_calls"] = recent.maxModeCalls;
  target["samples"] = recent.samples;
  target["input_tokens"] = recent.inputTokens;
  target["output_tokens"] = recent.outputTokens;
  target["cache_read_tokens"] = recent.cacheReadTokens;
  target["cache_write_tokens"] = recent.cacheWriteTokens;
  target["total_tokens"] = recent.inputTokens + recent.outputTokens + recent.cacheReadTokens + recent.cacheWriteTokens;
  target["cost_cents"] = recent.costCents;
  target["delta_pp"] = recent.deltaPercent;
  target["top_model"] = recent.topModel;
  target["top_kind"] = recent.topKind;
  target["status"] = recent.status;
  JsonArray buckets = target["buckets"].to<JsonArray>();
  for (const RecentUsageBucket &bucket : recent.buckets) {
    JsonObject item = buckets.add<JsonObject>();
    item["valid"] = bucket.valid;
    item["tokens"] = bucket.tokens;
    item["calls"] = bucket.calls;
    item["delta_pp"] = bucket.deltaPercent;
  }
}

static void addSnapshotJson(JsonObject target, const UsageSnapshot &snapshot) {
  target["ok"] = snapshot.ok;
  target["status"] = snapshot.status;
  target["plan"] = snapshot.plan;
  target["updated"] = snapshot.updated;
  target["credits"] = snapshot.credits;
  addWindowJson(target["primary"].to<JsonObject>(), snapshot.primary);
  addWindowJson(target["secondary"].to<JsonObject>(), snapshot.secondary);
  addWindowJson(target["tertiary"].to<JsonObject>(), snapshot.tertiary);
  addRecentJson(target["recent_30m"].to<JsonObject>(), snapshot.recent30m);
}

static HaDeviceMeta currentDeviceMeta() {
  HaDeviceMeta meta;
  meta.ready = hasUsageSnapshot;
  meta.ip = isSetupMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  meta.hostname = cfg ? cfg->hostname : "espusage";
  meta.uptimeMs = millis();
  meta.freeHeap = ESP.getFreeHeap();
  meta.rssi = isSetupMode ? 0 : WiFi.RSSI();
  meta.displayMode = displayGetTouchDiagnostics().remainingView ? "remaining" : "used";
  meta.displayOn = displayIsOn();
  meta.refreshMinutes = cfg ? cfg->refreshMinutes : 5;
  uint32_t newest = 0;
  if (latestCursor.receivedAtMs) newest = latestCursor.receivedAtMs;
  if (latestCodex.receivedAtMs && latestCodex.receivedAtMs > newest) newest = latestCodex.receivedAtMs;
  if (latestClaude.receivedAtMs && latestClaude.receivedAtMs > newest) newest = latestClaude.receivedAtMs;
  meta.usageAgeMs = newest ? millis() - newest : 0;
  meta.version = BUILD_VERSION;
  return meta;
}

static void sendHaJson(const JsonDocument &doc) {
  String s;
  serializeJson(doc, s);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", s);
}

static void restartAfterResponse(const String &message) {
  server.send(200,"text/plain",message);
  delay(500);
  ESP.restart();
}

void webBegin(AppConfig &c, bool setupMode, UsageRefreshHandler refreshHandler, ViewChangeHandler viewHandler, BambuSessionHandler sessionHandler, ShellySessionHandler shellyHandler, ShellyRefreshHandler shellyRefresh){
 cfg=&c; isSetupMode=setupMode; requestUsageRefresh=refreshHandler; requestViewChange=viewHandler; applyBambuSession=sessionHandler; applyShellySession=shellyHandler; requestShellyRefresh=shellyRefresh;
 server.on("/",HTTP_GET,[]{server.send_P(200,"text/html",PAGE);});
 server.on("/display",HTTP_GET,[]{server.send_P(200,"text/html",PAGE);});
 server.on("/shelly",HTTP_GET,[]{server.send_P(200,"text/html",PAGE);});
 server.on("/wifi",HTTP_GET,[]{server.send_P(200,"text/html",PAGE);});
 server.on("/debug",HTTP_GET,[]{server.send_P(200,"text/html",PAGE);});
 server.on("/api/screenshot",HTTP_GET,[]{sendDisplayScreenshot();});
 server.on("/api/status",HTTP_GET,[]{
   JsonDocument d;
   d["firmware"]="espusage"; d["setup_mode"]=isSetupMode; d["ssid"]=cfg->wifiProvisioned?cfg->wifiSsid:"";
   d["ip"]=isSetupMode?WiFi.softAPIP().toString():WiFi.localIP().toString(); d["rssi"]=isSetupMode?0:WiFi.RSSI();
   d["uptime_ms"]=millis(); d["free_heap"]=ESP.getFreeHeap(); d["psram_free"]=ESP.getFreePsram(); d["hostname"]=cfg->hostname;
   {
     esp_reset_reason_t rr = esp_reset_reason();
     const char *name = "unknown";
     switch (rr) {
       case ESP_RST_POWERON: name="power_on"; break;
       case ESP_RST_EXT: name="external"; break;
       case ESP_RST_SW: name="software"; break;
       case ESP_RST_PANIC: name="panic"; break;
       case ESP_RST_INT_WDT: name="int_wdt"; break;
       case ESP_RST_TASK_WDT: name="task_wdt"; break;
       case ESP_RST_WDT: name="wdt"; break;
       case ESP_RST_DEEPSLEEP: name="deep_sleep"; break;
       case ESP_RST_BROWNOUT: name="brownout"; break;
       case ESP_RST_SDIO: name="sdio"; break;
       default: break;
     }
     d["reset_reason"]=name;
     d["reset_reason_code"]=(int)rr;
   }
   d["codex_configured"]=cfg->codex.enabled; d["codex_token_stored"]=cfg->codex.token.length()>0; d["codex_endpoint"]=cfg->codex.endpoint;
   d["codex_credits_fallback"]=cfg->codexCreditsFallback;
   d["token_api_configured"]=cfg->tokenApiKey.length()>=12;
   d["cursor_configured"]=cfg->cursor.enabled; d["cursor_token_stored"]=cfg->cursor.token.length()>0; d["cursor_endpoint"]=cfg->cursor.endpoint;
   d["claude_configured"]=cfg->claude.enabled; d["claude_token_stored"]=cfg->claude.token.length()>0; d["claude_org_stored"]=cfg->claude.accountId.length()>0;
   d["bambu_configured"]=cfg->bambu.enabled; d["bambu_mode"]=cfg->bambu.mode==1?"cloud":"local";
   d["bambu_region"]=cfg->bambu.region==1?"cn":"global"; d["bambu_host"]=cfg->bambu.host; d["bambu_serial"]=cfg->bambu.serial;
   d["bambu_account"]=cfg->bambu.account; d["bambu_password_stored"]=cfg->bambu.password.length()>0;
   d["bambu_user"]=cfg->bambu.userId; d["bambu_code_stored"]=cfg->bambu.accessCode.length()>0; d["bambu_token_stored"]=cfg->bambu.cloudToken.length()>0;
   d["shelly_enabled"]=cfg->shelly.enabled; d["shelly_configured"]=cfg->shelly.enabled&&cfg->shelly.server.length()>0&&cfg->shelly.authKey.length()>0;
   d["shelly_server"]=cfg->shelly.server; d["shelly_id"]=cfg->shelly.deviceId; d["shelly_mac"]=cfg->shelly.mac;
   d["shelly_key_stored"]=cfg->shelly.authKey.length()>0;
   d["shelly_ok_max"]=cfg->shelly.okMax; d["shelly_good_max"]=cfg->shelly.goodMax; d["shelly_warn_max"]=cfg->shelly.warnMax;
   d["shelly_poll_seconds"]=cfg->shelly.pollSeconds;
   d["power_enabled"]=cfg->power.enabled;
   d["power_a1_ip"]=cfg->power.printerHost; d["power_a1_id"]=cfg->power.printerId;
   d["power_dry_ip"]=cfg->power.dryerHost; d["power_dry_id"]=cfg->power.dryerId;
   d["power_poll_seconds"]=cfg->power.pollSeconds;
   d["power_channel"]=cfg->power.printerChannel;
   d["printer_power_w"]=hasPrintSnapshot?latestPrint.printerPowerW:-1;
   d["dryer_power_w"]=hasPrintSnapshot?latestPrint.dryerPowerW:-1;
   d["ams_humidity"]=hasShellySnapshot?latestShelly.humidity:(hasPrintSnapshot?latestPrint.amsHumidity:-1);
   d["ams_temperature_c"]=hasShellySnapshot?latestShelly.temperatureC:(hasPrintSnapshot?latestPrint.amsTemperatureC:-1);
   d["ams_ok"]=hasShellySnapshot?latestShelly.ok:(hasPrintSnapshot&&latestPrint.amsOk);
   d["ams_status"]=hasShellySnapshot?latestShelly.status:(hasPrintSnapshot?latestPrint.amsStatus:"");
   d["ams_http_code"]=hasShellySnapshot?latestShelly.lastHttpCode:0;
   d["ams_online"]=hasShellySnapshot&&latestShelly.online;
   d["mqtt_enabled"]=cfg->mqtt.enabled;
   d["mqtt_configured"]=cfg->mqtt.enabled&&cfg->mqtt.host.length()>0;
   d["mqtt_connected"]=haMqttConnected();
   d["mqtt_host"]=cfg->mqtt.host; d["mqtt_port"]=cfg->mqtt.port; d["mqtt_prefix"]=cfg->mqtt.prefix;
   d["mqtt_user"]=cfg->mqtt.user; d["mqtt_password_stored"]=cfg->mqtt.password.length()>0;
   d["mqtt_discovery"]=cfg->mqtt.discovery;
   d["screen"]=displayGetScreen()==DisplayScreen::Print?"print":"usage";
   d["display_style"]=cfg->displayStyle==4?"vertical":cfg->displayStyle==3?"matrix":cfg->displayStyle==2?"telemetry":cfg->displayStyle==1?"open":"panels";
   d["display_mode"]=cfg->displayAvailable?"remaining":"used";
   d["show_cursor_models"]=cfg->showCursorModels; d["show_cursor_other"]=cfg->showCursorOther; d["show_cursor_ondemand"]=cfg->showCursorOnDemand;
   d["show_cursor_30m"]=cfg->showCursorThirtyMinute; d["show_codex_5h"]=cfg->showCodexFiveHour; d["show_codex_weekly"]=cfg->showCodexWeekly;
   d["show_codex_30m"]=cfg->showCodexThirtyMinute;
   d["display_off_enabled"]=cfg->displayOffEnabled;
   d["display_off_from"]=formatClockMinutes(cfg->displayOffFromMinutes);
   d["display_off_until"]=formatClockMinutes(cfg->displayOffUntilMinutes);
   d["automatic_reboot_enabled"]=cfg->automaticRebootEnabled;
   d["automatic_reboot_hours"]=cfg->automaticRebootHours;
   d["brightness"]=cfg->brightness; d["refresh_minutes"]=cfg->refreshMinutes;
   d["display_on"]=displayIsOn();
   d["warning_percent"]=cfg->warningPercent; d["critical_percent"]=cfg->criticalPercent;
   d["overpace_color"]=formatHtmlColor(cfg->overpaceColor); d["warning_color"]=formatHtmlColor(cfg->warningColor);
   d["background_color"]=formatHtmlColor(cfg->backgroundColor);
   d["pace_indicator_color"]=formatHtmlColor(cfg->paceIndicatorColor);
   d["pace_indicator_glow_color"]=formatHtmlColor(cfg->paceIndicatorGlowColor);
   d["pace_indicator_glow"]=cfg->paceIndicatorGlow;
   d["version"]=BUILD_VERSION;
   String s; serializeJson(d,s); server.send(200,"application/json",s);
 });
 server.on("/api/usage",HTTP_GET,[]{
   JsonDocument d; d["ready"]=hasUsageSnapshot;
   addSnapshotJson(d["cursor"].to<JsonObject>(), latestCursor);
   addSnapshotJson(d["codex"].to<JsonObject>(), latestCodex);
   addSnapshotJson(d["claude"].to<JsonObject>(), latestClaude);
   String s; serializeJson(d,s); server.send(200,"application/json",s);
 });
 server.on("/api/ha/sensors",HTTP_GET,[]{
   JsonDocument d;
   haBuildSensors(d, latestCursor, latestCodex, latestClaude, currentDeviceMeta());
   sendHaJson(d);
 });
 server.on("/api/ha/cursor",HTTP_GET,[]{
   JsonDocument all, d;
   haBuildSensors(all, latestCursor, latestCodex, latestClaude, currentDeviceMeta());
   haFilterPrefix(all, d, "cursor_");
   sendHaJson(d);
 });
 server.on("/api/ha/codex",HTTP_GET,[]{
   JsonDocument all, d;
   haBuildSensors(all, latestCursor, latestCodex, latestClaude, currentDeviceMeta());
   haFilterPrefix(all, d, "codex_");
   sendHaJson(d);
 });
 server.on("/api/ha/claude",HTTP_GET,[]{
   JsonDocument all, d;
   haBuildSensors(all, latestCursor, latestCodex, latestClaude, currentDeviceMeta());
   haFilterPrefix(all, d, "claude_");
   sendHaJson(d);
 });
 server.on("/api/ha/device",HTTP_GET,[]{
   JsonDocument all, d;
   haBuildSensors(all, latestCursor, latestCodex, latestClaude, currentDeviceMeta());
   haFilterDevice(all, d);
   sendHaJson(d);
 });
 auto handleUsageRefresh=[](){
   if(!requestUsageRefresh){server.send(503,"application/json","{\"ok\":false,\"error\":\"refresh unavailable\"}");return;}
   requestUsageRefresh();
   server.sendHeader("Cache-Control","no-store");
   server.send(202,"application/json","{\"ok\":true,\"status\":\"refresh_queued\"}");
 };
 server.on("/api/usage/refresh",HTTP_GET,handleUsageRefresh);
 server.on("/api/usage/refresh",HTTP_POST,handleUsageRefresh);
 server.on("/api/tokens",HTTP_POST,[]{
   if(!authorizeSensitiveApi())return;
   String codexToken=server.arg("codex_token"),accountId=server.arg("codex_account_id"),cursorToken=server.arg("cursor_token");
   String claudeToken=server.arg("claude_token"); if(!claudeToken.length())claudeToken=server.arg("oauth_token");
   String claudeOrg=server.arg("claude_org"); if(!claudeOrg.length())claudeOrg=server.arg("org_id");
   codexToken.trim(); accountId.trim(); cursorToken.trim(); claudeToken.trim(); claudeOrg.trim();
   if(codexToken.startsWith("Bearer "))codexToken.remove(0,7);
   if(claudeToken.startsWith("Bearer "))claudeToken.remove(0,7);
   if(claudeToken.startsWith("sessionKey="))claudeToken.remove(0,11);
   int cut=claudeToken.indexOf(';'); if(cut>=0)claudeToken=claudeToken.substring(0,cut); claudeToken.trim();
   bool updateCodex=codexToken.length()>0,updateAccount=accountId.length()>0,updateCursor=cursorToken.length()>0;
   bool updateClaude=claudeToken.length()>0,updateClaudeOrg=claudeOrg.length()>0;
   if(!updateCodex&&!updateAccount&&!updateCursor&&!updateClaude&&!updateClaudeOrg){
     server.send(400,"application/json","{\"ok\":false,\"error\":\"no token values supplied\"}");return;
   }
   if(claudeToken.startsWith("sk-ant-sid")){
     server.send(400,"application/json","{\"ok\":false,\"error\":\"sessionKey blocked - push sk-ant-oat via sync-tokens.ps1\"}");return;
   }
   if(codexToken.length()>4096||cursorToken.length()>4096||claudeToken.length()>3500||accountId.length()>256||claudeOrg.length()>128){
     server.send(413,"application/json","{\"ok\":false,\"error\":\"credential value too long\"}");return;
   }
   if(updateCodex){cfg->codex.token=codexToken;cfg->codex.enabled=true;}
   if(updateAccount)cfg->codex.accountId=accountId;
   if(updateCursor){cfg->cursor.token=cursorToken;cfg->cursor.enabled=true;}
   if(updateClaude){cfg->claude.token=claudeToken;cfg->claude.enabled=true;ClaudeProvider::clearCooldown();}
   if(updateClaudeOrg)cfg->claude.accountId=claudeOrg;
   if(!saveConfig(*cfg)){server.send(500,"application/json","{\"ok\":false,\"error\":\"could not save credentials\"}");return;}
   if(requestUsageRefresh)requestUsageRefresh();
   JsonDocument d;d["ok"]=true;
   d["codex_token_updated"]=updateCodex;d["codex_account_updated"]=updateAccount;
   d["cursor_token_updated"]=updateCursor;d["claude_token_updated"]=updateClaude;d["claude_org_updated"]=updateClaudeOrg;
   d["refresh_queued"]=requestUsageRefresh!=nullptr;
   String s;serializeJson(d,s);server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",s);
 });
 server.on("/api/diagnostics",HTTP_GET,[]{
   JsonDocument d;
   d["ok"]=true;
   d["firmware"]="espusage";
   d["version"]=BUILD_VERSION;
   d["uptime_ms"]=millis();
   d["free_heap"]=ESP.getFreeHeap();
   d["psram_free"]=ESP.getFreePsram();
   d["rssi"]=isSetupMode?0:WiFi.RSSI();
   d["ip"]=isSetupMode?WiFi.softAPIP().toString():WiFi.localIP().toString();
   d["refresh_minutes"]=cfg?cfg->refreshMinutes:0;
   d["wifi_connected"]=WiFi.status()==WL_CONNECTED;
   d["mqtt_enabled"]=cfg&&cfg->mqtt.enabled;
   d["mqtt_connected"]=haMqttConnected();
   {
     esp_reset_reason_t rr=esp_reset_reason();
     const char *name="unknown";
     switch(rr){
       case ESP_RST_POWERON: name="power_on"; break;
       case ESP_RST_EXT: name="external"; break;
       case ESP_RST_SW: name="software"; break;
       case ESP_RST_PANIC: name="panic"; break;
       case ESP_RST_INT_WDT: name="int_wdt"; break;
       case ESP_RST_TASK_WDT: name="task_wdt"; break;
       case ESP_RST_WDT: name="wdt"; break;
       case ESP_RST_DEEPSLEEP: name="deep_sleep"; break;
       case ESP_RST_BROWNOUT: name="brownout"; break;
       default: break;
     }
     d["reset_reason"]=name;
     d["reset_reason_code"]=(int)rr;
   }
   auto fillProvider=[&](JsonObject o, const UsageSnapshot &snap, const ProviderConfig *pcfg, bool hasToken){
     o["ok"]=snap.ok;
     o["status"]=snap.status;
     o["plan"]=snap.plan;
     o["configured"]=pcfg?pcfg->enabled:false;
     o["token_stored"]=hasToken;
     o["age_ms"]=snap.receivedAtMs?(millis()-snap.receivedAtMs):0;
     o["primary_pct"]=snap.primary.usedPercent;
     o["secondary_pct"]=snap.secondary.usedPercent;
     o["needs_token_sync"]=snap.status.indexOf("401")>=0||snap.status.indexOf("403")>=0||
                           snap.status.indexOf("expired")>=0||snap.status.indexOf("missing")>=0;
     o["rate_limited"]=snap.status.indexOf("429")>=0||snap.status.indexOf("cooldown")>=0||snap.status.indexOf("rate limited")>=0;
   };
   if(cfg){
     fillProvider(d["cursor"].to<JsonObject>(), latestCursor, &cfg->cursor, cfg->cursor.token.length()>0);
     fillProvider(d["codex"].to<JsonObject>(), latestCodex, &cfg->codex, cfg->codex.token.length()>0);
     fillProvider(d["claude"].to<JsonObject>(), latestClaude, &cfg->claude, cfg->claude.token.length()>0);
     d["claude"]["cooldown_ms"]=ClaudeProvider::cooldownRemainingMs();
     d["claude"]["plan_cached"]=cfg->claudePlan;
   }
   d["usage_ready"]=hasUsageSnapshot;
   d["token_api_configured"]=cfg&&cfg->tokenApiKey.length()>=12;
   d["sync_hint"]="powershell -File tools/sync-tokens.ps1";
   httpDiagFill(d["http"].to<JsonArray>());
   loopWatchFill(d["loop"].to<JsonObject>());
   String advice;
   if(latestCodex.status.indexOf("401")>=0||latestCodex.status.indexOf("403")>=0)
     advice+="Codex token expired — run sync-tokens.ps1. ";
   if(latestClaude.status.indexOf("429")>=0||latestClaude.status.indexOf("cooldown")>=0)
     advice+="Claude rate-limited — wait or sync fresh OAuth token. ";
   if(latestClaude.status.indexOf("transport")>=0||latestClaude.status.indexOf("timeout")>=0)
     advice+="Claude transport timeout — retry after WiFi settles. ";
   if(latestCursor.status.indexOf("transport")>=0||latestCursor.status.indexOf("401")>=0)
     advice+="Cursor auth/transport issue — run sync-tokens.ps1. ";
   uint32_t maxGap=d["loop"]["loop_max_gap_ms"]|0;
   uint32_t stalls=d["loop"]["loop_stalls"]|0;
   if(maxGap>=5000||stalls>0)
     advice+="UI stalls detected (HTTPS blocking) — check loop_max_gap_ms/loop_phase. ";
   if(!advice.length()) advice="Providers look healthy or still loading.";
   d["advice"]=advice;
   String s; serializeJson(d,s);
   server.sendHeader("Cache-Control","no-store");
   server.send(200,"application/json",s);
 });
 server.on("/api/reboot",HTTP_POST,[]{
   if(!authorizeSensitiveApi())return;
   server.sendHeader("Cache-Control","no-store");
   server.send(200,"application/json","{\"ok\":true,\"status\":\"restarting\"}");
   Serial.println("[system][api] Authenticated reboot requested");
   delay(500);
   ESP.restart();
 });
 server.on("/api/bambu/session",HTTP_POST,[]{
   // Trusted LAN helper: push a cloud session obtained on a PC (Cloudflare often blocks ESP login).
   if(!cfg){server.send(500,"application/json","{\"ok\":false,\"error\":\"config unavailable\"}");return;}
   String token=server.arg("bambu_token"); token.trim();
   String userId=server.arg("bambu_user"); userId.trim();
   String serial=server.arg("bambu_serial"); serial.trim();
   String account=server.arg("bambu_acct"); account.trim();
   String region=server.arg("bambu_region"); region.toLowerCase();
   if(!token.length()){server.send(400,"application/json","{\"ok\":false,\"error\":\"bambu_token required\"}");return;}
   if(token.length()>3500){server.send(413,"application/json","{\"ok\":false,\"error\":\"bambu_token too long for NVS\"}");return;}
   cfg->bambu.enabled=true;
   cfg->bambu.mode=1;
   if(region=="cn")cfg->bambu.region=1;
   else if(region=="global"||region.length())cfg->bambu.region=0;
   if(account.length())cfg->bambu.account=account;
   if(userId.length())cfg->bambu.userId=userId;
   if(serial.length())cfg->bambu.serial=serial;
   cfg->bambu.cloudToken=token;
   cfg->bambu.verifyCode="";
   if(!saveConfig(*cfg)){server.send(500,"application/json","{\"ok\":false,\"error\":\"could not save bambu session\"}");return;}
   if(applyBambuSession)applyBambuSession();
   JsonDocument d;d["ok"]=true;d["bambu_mode"]="cloud";d["bambu_user"]=cfg->bambu.userId;d["bambu_serial"]=cfg->bambu.serial;
   d["token_stored"]=cfg->bambu.cloudToken.length()>0;d["applied"]=applyBambuSession!=nullptr;
   String s;serializeJson(d,s);server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",s);
 });
 server.on("/api/shelly",HTTP_GET,[]{
   JsonDocument d;
   d["ok"]=hasShellySnapshot&&latestShelly.ok;
   d["enabled"]=cfg&&cfg->shelly.enabled;
   d["configured"]=cfg&&cfg->shelly.enabled&&cfg->shelly.server.length()>0&&cfg->shelly.authKey.length()>0;
   d["server"]=cfg?cfg->shelly.server:"";
   d["device_id"]=cfg?cfg->shelly.deviceId:"";
   d["humidity"]=hasShellySnapshot?latestShelly.humidity:-1;
   d["temperature_c"]=hasShellySnapshot?latestShelly.temperatureC:-1;
   d["battery_percent"]=hasShellySnapshot?latestShelly.batteryPercent:-1;
   d["online"]=hasShellySnapshot&&latestShelly.online;
   d["status"]=hasShellySnapshot?latestShelly.status:"no sample";
   d["http_code"]=hasShellySnapshot?latestShelly.lastHttpCode:0;
   d["updated"]=hasShellySnapshot?latestShelly.updated:"";
   d["age_ms"]=hasShellySnapshot&&latestShelly.receivedAtMs?millis()-latestShelly.receivedAtMs:0;
   String s;serializeJson(d,s);server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",s);
 });
 auto handleShellyRefresh=[](){
   if(!cfg||!cfg->shelly.enabled){server.send(409,"application/json","{\"ok\":false,\"error\":\"shelly disabled\"}");return;}
   if(!requestShellyRefresh){server.send(503,"application/json","{\"ok\":false,\"error\":\"refresh unavailable\"}");return;}
   bool ok=requestShellyRefresh();
   JsonDocument d;d["ok"]=ok;d["humidity"]=hasShellySnapshot?latestShelly.humidity:-1;
   d["temperature_c"]=hasShellySnapshot?latestShelly.temperatureC:-1;d["status"]=hasShellySnapshot?latestShelly.status:"";
   d["http_code"]=hasShellySnapshot?latestShelly.lastHttpCode:0;d["online"]=hasShellySnapshot&&latestShelly.online;
   String s;serializeJson(d,s);server.sendHeader("Cache-Control","no-store");server.send(ok?200:502,"application/json",s);
 };
 server.on("/api/shelly/refresh",HTTP_GET,handleShellyRefresh);
 server.on("/api/shelly/refresh",HTTP_POST,handleShellyRefresh);
 server.on("/api/shelly/session",HTTP_POST,[]{
   if(!cfg){server.send(500,"application/json","{\"ok\":false,\"error\":\"config unavailable\"}");return;}
   String serverHost=server.arg("shelly_srv"); serverHost.trim();
   String authKey=server.arg("shelly_key"); authKey.trim();
   String deviceId=server.arg("shelly_id"); deviceId.trim();
   String mac=server.arg("shelly_mac"); mac.trim();
   if(!serverHost.length()){server.send(400,"application/json","{\"ok\":false,\"error\":\"shelly_srv required\"}");return;}
   if(!authKey.length()&&!cfg->shelly.authKey.length()){server.send(400,"application/json","{\"ok\":false,\"error\":\"shelly_key required\"}");return;}
   cfg->shelly.enabled=true;
   cfg->shelly.server=serverHost;
   if(authKey.length())cfg->shelly.authKey=authKey;
   if(deviceId.length())cfg->shelly.deviceId=deviceId;
   else if(!cfg->shelly.deviceId.length())cfg->shelly.deviceId="XB137192906598743";
   if(mac.length())cfg->shelly.mac=mac;
   if(server.hasArg("shelly_ok"))cfg->shelly.okMax=constrain(server.arg("shelly_ok").toInt(),1,98);
   if(server.hasArg("shelly_good"))cfg->shelly.goodMax=constrain(server.arg("shelly_good").toInt(),cfg->shelly.okMax+1,99);
   if(server.hasArg("shelly_warn"))cfg->shelly.warnMax=constrain(server.arg("shelly_warn").toInt(),cfg->shelly.goodMax+1,100);
   if(server.hasArg("shelly_poll"))cfg->shelly.pollSeconds=constrain(server.arg("shelly_poll").toInt(),15,3600);
   if(!saveConfig(*cfg)){server.send(500,"application/json","{\"ok\":false,\"error\":\"could not save shelly session\"}");return;}
   if(applyShellySession)applyShellySession();
   JsonDocument d;d["ok"]=true;d["shelly_enabled"]=true;d["shelly_server"]=cfg->shelly.server;d["shelly_id"]=cfg->shelly.deviceId;
   d["key_stored"]=cfg->shelly.authKey.length()>0;d["applied"]=applyShellySession!=nullptr;
   String s;serializeJson(d,s);server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",s);
 });
 server.on("/api/claude/session",HTTP_OPTIONS,[]{
   server.sendHeader("Access-Control-Allow-Origin","*");
   server.sendHeader("Access-Control-Allow-Methods","POST, OPTIONS");
   server.sendHeader("Access-Control-Allow-Headers","Content-Type");
   server.send(204);
 });
 server.on("/api/claude/session",HTTP_POST,[]{
   server.sendHeader("Access-Control-Allow-Origin","*");
   if(!cfg){server.send(500,"application/json","{\"ok\":false,\"error\":\"config unavailable\"}");return;}
   String sessionKey=server.arg("oauth_token");
   if(!sessionKey.length())sessionKey=server.arg("access_token");
   if(!sessionKey.length())sessionKey=server.arg("session_key");
   if(!sessionKey.length())sessionKey=server.arg("sessionKey");
   sessionKey.trim();
   if(sessionKey.startsWith("Bearer "))sessionKey.remove(0,7);
   if(sessionKey.startsWith("sessionKey="))sessionKey.remove(0,11);
   int cut=sessionKey.indexOf(';'); if(cut>=0)sessionKey=sessionKey.substring(0,cut); sessionKey.trim();
   String orgId=server.arg("org_id"); if(!orgId.length())orgId=server.arg("orgId"); orgId.trim();
   if(!sessionKey.length()){server.send(400,"application/json","{\"ok\":false,\"error\":\"oauth_token required\"}");return;}
   if(sessionKey.length()>3500||orgId.length()>128){server.send(413,"application/json","{\"ok\":false,\"error\":\"credential value too long\"}");return;}
   if(sessionKey.startsWith("sk-ant-sid")){
     server.send(400,"application/json","{\"ok\":false,\"error\":\"sessionKey blocked by Cloudflare - push Claude Code OAuth token (sk-ant-oat) via tools/claude-google-login.ps1\"}");
     return;
   }
   cfg->claude.enabled=true;
   cfg->claude.token=sessionKey;
   if(orgId.length())cfg->claude.accountId=orgId;
   if(!saveConfig(*cfg)){server.send(500,"application/json","{\"ok\":false,\"error\":\"could not save claude session\"}");return;}
   ClaudeProvider::clearCooldown();
   if(requestUsageRefresh)requestUsageRefresh();
   JsonDocument d;d["ok"]=true;d["claude_enabled"]=true;d["session_stored"]=true;d["org_stored"]=cfg->claude.accountId.length()>0;
   d["refresh_queued"]=requestUsageRefresh!=nullptr;
   String s;serializeJson(d,s);server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",s);
 });
 server.on("/api/touch",HTTP_GET,[]{
   TouchDiagnostics t=displayGetTouchDiagnostics(); JsonDocument d;
   d["status"]=t.status; d["controller"]=t.controller; d["address"]=t.address;
   d["sda"]=19; d["scl"]=45; d["bus_devices"]=t.busDevices; d["possible_gsl3680"]=t.possibleGsl3680;
   d["raw_width"]=t.rawWidth; d["raw_height"]=t.rawHeight; d["raw_x"]=t.rawX; d["raw_y"]=t.rawY;
   d["display_x"]=t.displayX; d["display_y"]=t.displayY; d["pressed"]=t.pressed;
   d["callback_calls"]=t.callbackCalls; d["fallback_reads"]=t.fallbackReads; d["probe_attempts"]=t.probeAttempts; d["polls"]=t.polls;
   d["state_reads"]=t.stateReads; d["state_read_errors"]=t.stateReadErrors;
   d["last_state"]=t.lastState; d["last_touch_count"]=t.lastTouchCount;
   d["ready_frames"]=t.readyFrames; d["point_frames"]=t.pointFrames; d["ack_errors"]=t.acknowledgeErrors;
   d["down_events"]=t.downEvents; d["up_events"]=t.upEvents; d["tap_events"]=t.tapEvents; d["toggle_events"]=t.toggleEvents;
   d["last_event"]=t.lastEvent; d["last_event_ms"]=t.lastEventMs; d["last_error"]=t.lastError;
   d["remaining_view"]=t.remainingView;
   String s; serializeJson(d,s); server.sendHeader("Cache-Control","no-store"); server.send(200,"application/json",s);
 });

 server.on("/api/display",HTTP_GET,[]{
   String mode=server.arg("mode"); mode.toLowerCase();
   bool remaining;
   if(mode=="toggle") remaining=displayToggleRemainingView();
   else if(mode=="used") remaining=displaySetRemainingView(false);
   else if(mode=="remaining") remaining=displaySetRemainingView(true);
   else {
     server.sendHeader("Cache-Control","no-store");
     server.send(400,"application/json","{\"ok\":false,\"error\":\"mode must be toggle, used, or remaining\"}");
     return;
   }
   JsonDocument d; d["ok"]=true; d["mode"]=remaining?"remaining":"used";
   String s; serializeJson(d,s); server.sendHeader("Cache-Control","no-store"); server.send(200,"application/json",s);
 });
 server.on("/api/view",HTTP_GET,[]{
   String screen=server.arg("screen"); screen.toLowerCase();
   bool changed=true;
   if(screen.length()){
     if(!requestViewChange){server.send(503,"application/json","{\"ok\":false,\"error\":\"view switch unavailable\"}");return;}
     if(screen!="usage"&&screen!="print"&&screen!="toggle"){
       server.sendHeader("Cache-Control","no-store");
       server.send(400,"application/json","{\"ok\":false,\"error\":\"screen must be usage, print, or toggle\"}");
       return;
     }
     changed=requestViewChange(screen.c_str());
     if(!changed){server.send(409,"application/json","{\"ok\":false,\"error\":\"print screen not configured or unavailable\"}");return;}
   }
   JsonDocument d; d["ok"]=true; d["screen"]=displayGetScreen()==DisplayScreen::Print?"print":"usage";
   d["bambu_enabled"]=cfg&&cfg->bambu.enabled; d["bambu_mode"]=cfg&&cfg->bambu.mode==1?"cloud":"local";
   d["mqtt_connected"]=hasPrintSnapshot&&latestPrint.connected; d["mqtt_active"]=hasPrintSnapshot&&latestPrint.active;
   d["needs_verify_code"]=hasPrintSnapshot&&latestPrint.needsVerifyCode;
   d["print_status"]=hasPrintSnapshot?latestPrint.status:"";
   d["print_state"]=hasPrintSnapshot?latestPrint.state:"";
   d["print_percent"]=hasPrintSnapshot?latestPrint.percent:-1;
   d["print_eta_min"]=hasPrintSnapshot?latestPrint.remainingMinutes:-1;
   d["print_speed_pct"]=hasPrintSnapshot?latestPrint.speedPercent:-1;
   d["print_stage"]=hasPrintSnapshot?latestPrint.stage:"";
   d["nozzle_c"]=hasPrintSnapshot?latestPrint.nozzleTemp:-1;
   d["bed_c"]=hasPrintSnapshot?latestPrint.bedTemp:-1;
   d["printer_wifi"]=hasPrintSnapshot?latestPrint.wifiSignal:"";
   d["printer_rssi"]=hasPrintSnapshot&&latestPrint.wifiSignalValid?latestPrint.wifiRssi:0;
   d["printer_link"]=hasPrintSnapshot?latestPrint.linkQuality:"";
   d["esp_rssi"]=WiFi.RSSI();
   d["print_age_ms"]=hasPrintSnapshot&&latestPrint.lastMessageMs?millis()-latestPrint.lastMessageMs:0;
   String s; serializeJson(d,s); server.sendHeader("Cache-Control","no-store"); server.send(200,"application/json",s);
 });
 auto handleDisplayPowerToggle=[](){
   bool on=displayTogglePower();
   JsonDocument d; d["ok"]=true; d["display_on"]=on; d["state"]=on?"on":"off";
   String s; serializeJson(d,s); server.sendHeader("Cache-Control","no-store"); server.send(200,"application/json",s);
 };
 server.on("/api/display/toggle",HTTP_GET,handleDisplayPowerToggle);
 server.on("/api/display/toggle",HTTP_POST,handleDisplayPowerToggle);
 server.on("/api/health",HTTP_GET,[]{server.send(200,"application/json","{\"ok\":true}");});
 server.on("/api/wifi/scan",HTTP_GET,[]{
   Serial.println("[wifi][scan] Scanning for access points");
   int count=WiFi.scanNetworks(false,true);JsonDocument d;JsonArray a=d.to<JsonArray>();
   for(int i=0;i<count;i++){String ssid=WiFi.SSID(i);bool duplicate=false;for(JsonObject n:a){if(n["ssid"].as<String>()==ssid){duplicate=true;break;}}if(!ssid.length()||duplicate)continue;JsonObject n=a.add<JsonObject>();n["ssid"]=ssid;n["rssi"]=WiFi.RSSI(i);n["secure"]=WiFi.encryptionType(i)!=WIFI_AUTH_OPEN;}
   WiFi.scanDelete();String s;serializeJson(d,s);Serial.printf("[wifi][scan] Found %u unique networks\n",a.size());server.send(200,"application/json",s);
 });
 server.on("/api/wifi",HTTP_POST,[]{String ssid=server.arg("ssid"),password=server.arg("password");if(!saveWifiConfig(*cfg,ssid,password)){server.send(400,"text/plain","Invalid WiFi data or NVS write failed.");return;}Serial.printf("[wifi][nvs] Saved credentials for SSID '%s'; restarting\n",cfg->wifiSsid.c_str());restartAfterResponse("WiFi saved. Restarting...");});
 server.on("/api/wifi",HTTP_DELETE,[]{if(!eraseWifiConfig(*cfg)){server.send(500,"text/plain","Could not clear WiFi configuration.");return;}Serial.println("[wifi][nvs] WiFi credentials deleted; restarting into setup mode");restartAfterResponse("WiFi configuration deleted. Restarting...");});
 server.on("/api/config",HTTP_POST,[]{
   cfg->hostname=server.arg("host"); cfg->codex.enabled=server.hasArg("codex_on"); cfg->codex.endpoint=server.arg("codex_url");
   cfg->codexCreditsFallback=server.hasArg("codex_credits_fallback");
   String tokenApiKey=server.arg("token_api_key");tokenApiKey.trim();if(tokenApiKey.length()>=12)cfg->tokenApiKey=tokenApiKey;
   String codexToken=server.arg("codex_tok"); codexToken.trim(); if(codexToken.startsWith("Bearer "))codexToken.remove(0,7); if(codexToken.length())cfg->codex.token=codexToken;
   String accountId=server.arg("codex_acct"); accountId.trim(); if(accountId.length())cfg->codex.accountId=accountId;
   cfg->cursor.enabled=server.hasArg("cursor_on"); cfg->cursor.endpoint=server.arg("cursor_url"); String cursorToken=server.arg("cursor_tok"); cursorToken.trim(); if(cursorToken.length())cfg->cursor.token=cursorToken;
   cfg->claude.enabled=server.hasArg("claude_on");
   String claudeTok=server.arg("claude_tok"); claudeTok.trim(); if(claudeTok.startsWith("sessionKey="))claudeTok.remove(0,11); if(claudeTok.length())cfg->claude.token=claudeTok;
   String claudeOrg=server.arg("claude_acct"); claudeOrg.trim(); if(claudeOrg.length())cfg->claude.accountId=claudeOrg;
   cfg->bambu.enabled=server.hasArg("bambu_on");
   cfg->bambu.mode=server.arg("bambu_mode")=="local"?0:1;
   cfg->bambu.region=server.arg("bambu_region")=="cn"?1:0;
   cfg->bambu.host=server.arg("bambu_host"); cfg->bambu.host.trim();
   cfg->bambu.serial=server.arg("bambu_serial"); cfg->bambu.serial.trim();
   String bambuAcct=server.arg("bambu_acct"); bambuAcct.trim(); if(bambuAcct.length())cfg->bambu.account=bambuAcct;
   String bambuPw=server.arg("bambu_pw"); if(bambuPw.length())cfg->bambu.password=bambuPw;
   cfg->bambu.verifyCode=server.arg("bambu_vcode"); cfg->bambu.verifyCode.trim();
   String bambuCode=server.arg("bambu_code"); bambuCode.trim(); if(bambuCode.length())cfg->bambu.accessCode=bambuCode;
   cfg->shelly.enabled=server.hasArg("shelly_on");
   cfg->shelly.server=server.arg("shelly_srv"); cfg->shelly.server.trim();
   if(cfg->shelly.server.startsWith("https://"))cfg->shelly.server.remove(0,8);
   if(cfg->shelly.server.startsWith("http://"))cfg->shelly.server.remove(0,7);
   while(cfg->shelly.server.endsWith("/"))cfg->shelly.server.remove(cfg->shelly.server.length()-1);
   cfg->shelly.deviceId=server.arg("shelly_id"); cfg->shelly.deviceId.trim();
   if(!cfg->shelly.deviceId.length())cfg->shelly.deviceId="XB137192906598743";
   cfg->shelly.mac=server.arg("shelly_mac"); cfg->shelly.mac.trim();
   String shellyKey=server.arg("shelly_key"); if(shellyKey.length())cfg->shelly.authKey=shellyKey;
   cfg->shelly.okMax=constrain(server.arg("shelly_ok").toInt(),1,98);
   cfg->shelly.goodMax=constrain(server.arg("shelly_good").toInt(),cfg->shelly.okMax+1,99);
   cfg->shelly.warnMax=constrain(server.arg("shelly_warn").toInt(),cfg->shelly.goodMax+1,100);
   cfg->shelly.pollSeconds=constrain(server.arg("shelly_poll").toInt(),15,3600);
   cfg->power.enabled=server.hasArg("power_on");
   cfg->power.printerHost=server.arg("power_a1_ip"); cfg->power.printerHost.trim();
   if(!cfg->power.printerHost.length())cfg->power.printerHost="192.168.178.27";
   cfg->power.printerId=server.arg("power_a1_id"); cfg->power.printerId.trim();
   if(!cfg->power.printerId.length())cfg->power.printerId="e465b8b149b4";
   cfg->power.dryerHost=server.arg("power_dry_ip"); cfg->power.dryerHost.trim();
   if(!cfg->power.dryerHost.length())cfg->power.dryerHost="192.168.178.197";
   cfg->power.dryerId=server.arg("power_dry_id"); cfg->power.dryerId.trim();
   if(!cfg->power.dryerId.length())cfg->power.dryerId="d0cf13c7fdc8";
   uint8_t powerCh=constrain(server.arg("power_ch").toInt(),0,3);
   cfg->power.printerChannel=powerCh; cfg->power.dryerChannel=powerCh;
   cfg->power.pollSeconds=constrain(server.arg("power_poll").toInt(),5,600);
   cfg->mqtt.enabled=server.hasArg("mqtt_on");
   cfg->mqtt.discovery=server.hasArg("mqtt_disc");
   cfg->mqtt.host=server.arg("mqtt_host"); cfg->mqtt.host.trim();
   cfg->mqtt.port=constrain(server.arg("mqtt_port").toInt(),1,65535);
   cfg->mqtt.prefix=server.arg("mqtt_prefix"); cfg->mqtt.prefix.trim();
   if(!cfg->mqtt.prefix.length())cfg->mqtt.prefix="espusage";
   String mqttUser=server.arg("mqtt_user"); mqttUser.trim(); cfg->mqtt.user=mqttUser;
   String mqttPw=server.arg("mqtt_pw"); if(mqttPw.length())cfg->mqtt.password=mqttPw;
   cfg->displayStyle=server.arg("display_style")=="vertical"?4:server.arg("display_style")=="matrix"?3:server.arg("display_style")=="telemetry"?2:server.arg("display_style")=="open"?1:0; cfg->displayAvailable=server.arg("display_mode")=="remaining";
   cfg->showCursorModels=true; cfg->showCursorOther=true;
   cfg->showCursorOnDemand=false; cfg->showCursorThirtyMinute=false;
   cfg->showCodexFiveHour=true; cfg->showCodexWeekly=true; cfg->showCodexThirtyMinute=false;
   uint16_t offFrom=cfg->displayOffFromMinutes,offUntil=cfg->displayOffUntilMinutes;
   bool validFrom=parseClockMinutes(server.arg("display_off_from"),offFrom),validUntil=parseClockMinutes(server.arg("display_off_until"),offUntil);
   cfg->displayOffEnabled=server.hasArg("display_off_enabled")&&validFrom&&validUntil&&offFrom!=offUntil;
   cfg->displayOffFromMinutes=offFrom; cfg->displayOffUntilMinutes=offUntil;
   cfg->automaticRebootEnabled=server.hasArg("automatic_reboot_enabled");
   cfg->automaticRebootHours=constrain(server.arg("automatic_reboot_hours").toInt(),1,168);
   cfg->brightness=constrain(server.arg("bright").toInt(),1,100); cfg->refreshMinutes=constrain(server.arg("refresh").toInt(),1,1440);
   cfg->warningPercent=constrain(server.arg("warning").toInt(),1,98); cfg->criticalPercent=constrain(server.arg("critical").toInt(),cfg->warningPercent+1,100);
   parseHtmlColor(server.arg("overpace_color"),cfg->overpaceColor); parseHtmlColor(server.arg("warning_color"),cfg->warningColor);
   parseHtmlColor(server.arg("background_color"),cfg->backgroundColor);
   parseHtmlColor(server.arg("pace_indicator_color"),cfg->paceIndicatorColor);
   parseHtmlColor(server.arg("pace_indicator_glow_color"),cfg->paceIndicatorGlowColor);
   cfg->paceIndicatorGlow=server.hasArg("pace_indicator_glow");
   Serial.printf("[config][nvs] Saving Cursor: enabled=%s, token=%s\n",cfg->cursor.enabled?"yes":"no",cfg->cursor.token.length()?"stored":"missing");
   Serial.printf("[config][nvs] Saving Codex: enabled=%s, access_token=%s, account_id=%s\n",cfg->codex.enabled?"yes":"no",cfg->codex.token.length()?"stored":"missing",cfg->codex.accountId.length()?"stored":"missing");
   Serial.printf("[config][nvs] Saving Claude: enabled=%s, session=%s, org=%s\n",cfg->claude.enabled?"yes":"no",cfg->claude.token.length()?"stored":"missing",cfg->claude.accountId.length()?"stored":"missing");
   Serial.printf("[config][nvs] Saving Bambu: enabled=%s, mode=%s, serial=%s\n",cfg->bambu.enabled?"yes":"no",cfg->bambu.mode==1?"cloud":"local",cfg->bambu.serial.c_str());
   Serial.printf("[config][nvs] Saving Shelly AMS: enabled=%s, id=%s, server=%s\n",cfg->shelly.enabled?"yes":"no",cfg->shelly.deviceId.c_str(),cfg->shelly.server.c_str());
   Serial.printf("[config][nvs] Saving Shelly Power: enabled=%s, a1=%s, dry=%s\n",cfg->power.enabled?"yes":"no",cfg->power.printerHost.c_str(),cfg->power.dryerHost.c_str());
   Serial.printf("[config][nvs] Saving MQTT: enabled=%s, host=%s, port=%u, discovery=%s\n",cfg->mqtt.enabled?"yes":"no",cfg->mqtt.host.c_str(),cfg->mqtt.port,cfg->mqtt.discovery?"yes":"no");
   Serial.printf("[config][nvs] Display style=%s, mode=%s, rows: Cursor=%u/%u/%u/%u, Codex=%u/%u/%u\n",cfg->displayStyle==4?"vertical":cfg->displayStyle==3?"matrix":cfg->displayStyle==2?"telemetry":cfg->displayStyle==1?"open":"panels",cfg->displayAvailable?"remaining":"used",cfg->showCursorModels,cfg->showCursorOther,cfg->showCursorOnDemand,cfg->showCursorThirtyMinute,cfg->showCodexFiveHour,cfg->showCodexWeekly,cfg->showCodexThirtyMinute);
   Serial.printf("[config][nvs] Display off time: %s, %02u:%02u-%02u:%02u Europe/Berlin\n",cfg->displayOffEnabled?"enabled":"disabled",cfg->displayOffFromMinutes/60,cfg->displayOffFromMinutes%60,cfg->displayOffUntilMinutes/60,cfg->displayOffUntilMinutes%60);
   if(!saveConfig(*cfg)){server.send(500,"text/plain","Could not save settings.");return;}
   server.send_P(200,"text/html",CONFIG_SUCCESS_PAGE); delay(750); ESP.restart();
 });
 server.on("/api/ota",HTTP_POST,[]{
   bool ok=!Update.hasError();
   server.send_P(ok?200:500,"text/html",ok?OTA_SUCCESS_PAGE:OTA_FAILURE_PAGE);
   delay(750);
   if(ok)ESP.restart();
 },[]{HTTPUpload &u=server.upload();if(u.status==UPLOAD_FILE_START)Update.begin(UPDATE_SIZE_UNKNOWN,U_FLASH);else if(u.status==UPLOAD_FILE_WRITE)Update.write(u.buf,u.currentSize);else if(u.status==UPLOAD_FILE_END)Update.end(true);});
 server.onNotFound([](){if(isSetupMode){server.sendHeader("Location","http://192.168.4.1/",true);server.send(302,"text/plain","");}else server.send(404,"text/plain","Not found");});
 server.begin();
}
void webLoop(){server.handleClient();}
void webUpdateUsage(const UsageSnapshot &codex, const UsageSnapshot &cursor, const UsageSnapshot &claude) {
  latestCodex = codex;
  latestCursor = cursor;
  latestClaude = claude;
  hasUsageSnapshot = true;
}
void webUpdateShelly(const ShellyStatus &status) {
  latestShelly = status;
  hasShellySnapshot = true;
}
void webUpdatePrint(const BambuStatus &status) {
  latestPrint = status;
  hasPrintSnapshot = true;
}
