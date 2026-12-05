# Shelly BLU H&T AMS Humidity – Design

## Goal
Show AMS humidity and temperature from a Shelly BLU H&T on the Bambu print screen, configured via the web UI, using Shelly Cloud.

## Decisions
- Shelly Cloud API (not local BLE/HA proxy)
- Display humidity + temperature (not battery)
- Poll/fetch only while print screen is active
- Color thresholds configurable; defaults: &lt;32 green, 32–40 light green, 40–45 orange, &gt;45 red
- Device ID default: `XB137192906598743` (SBHT-003C / MAC `7c:c6:b6:76:a9:57`)

## Architecture
1. **ShellyConfig** in NVS: enabled, device id, auth key, server host, optional MAC, three threshold edges (32/40/45), poll seconds (default 60).
2. **ShellyProvider** HTTPS POST `https://{server}/device/status` with `id` + `auth_key`; parse `humidity:0.rh` and `temperature:0.tC`.
3. **main.cpp** calls provider only when print screen active; merges into print UI update.
4. **Display** print screen shows `AMS xx%` + `yy.y C` with humidity-driven color.
5. **Web UI** section under Bambu: enable, server, device id, auth key (empty keeps), MAC (info), thresholds.

## Non-goals
- BLE direct from ESP
- Multiple Shelly sensors
- Controlling Shelly devices
