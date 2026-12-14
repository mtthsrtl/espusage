# GUITION 4848S040 — Display, Touch, Wi‑Fi & Betriebserkenntnisse

Referenz aus dem Projekt **espusage** (Firmware-Branch `fromHASS`, Stand ~0.13.0.10).  
Ziel: zweites ESP32‑S3‑Panel‑Projekt mit denselben Hardware‑Annahmen aufsetzen können.

---

## 1. Board / Chip

| Item | Wert |
|---|---|
| Modul | **GUITION ESP32‑S3 4848S040** (4″ Round/Square Panel) |
| MCU | ESP32‑S3 (QFN56), Wi‑Fi + BLE |
| Display | **480×480**, RGB parallel |
| Panel‑Controller | **ST7701S** (Init: `st7701_type9_init_operations` in Arduino_GFX) |
| Touch | **GT911** über I²C |
| Flash | **16 MB** |
| PSRAM | **8 MB OPI** (`board_build.psram_type = opi`, `memory_type = qio_opi`) |
| USB‑Serial (Windows) | typisch **CH340 → COMx** (hier oft `COM8`), Upload 921600 |
| USB‑CDC on boot | **aus** (`-DARDUINO_USB_CDC_ON_BOOT=0`) — Serial über CH340, nicht Native USB |

PlatformIO‑Env (Auszug):

```ini
[env:guition-4848s040]
platform = espressif32@6.12.0
board = esp32-s3-devkitc-1
framework = arduino
board_build.flash_size = 16MB
board_build.psram_type = opi
board_build.arduino.memory_type = qio_opi
board_build.partitions = partitions.csv
board_upload.flash_size = 16MB
lib_deps =
  moononournation/GFX Library for Arduino@1.6.0
  lvgl/lvgl@8.4.0
  bblanchon/ArduinoJson@7.4.2
  knolleary/PubSubClient@2.8
```

Getestet: PlatformIO `espressif32@6.12.0`, Arduino‑ESP32 **2.0.17**, Arduino_GFX **1.6.0**, LVGL **8.4.0**.

Partitions (Dual‑OTA, App ~7 MB):

```
nvs, otadata, app0 (ota_0 @ 0x10000), app1 (ota_1), spiffs, coredump
```

---

## 2. Display‑Ansteuerung (Arduino_GFX + LVGL)

### Stack

1. **Arduino_GFX** treibt das RGB‑Panel (ST7701S Init + ESP32 RGB LCD peripheral).
2. **LVGL 8.4** malt UI; Flush schreibt in den GFX‑Framebuffer.
3. Draw‑Buffer: `480 × 32` Zeilen in **PSRAM** (`MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`).

### Instanziierung (wie in `src/Display.cpp`)

```cpp
// Soft‑SPI nur für ST7701‑Command‑Bus (kein paralleles SPI‑Display)
static Arduino_DataBus *bus = new Arduino_SWSPI(
  GFX_NOT_DEFINED, /* DC  */
  39,              /* CS  */
  48,              /* SCK */
  47,              /* MOSI */
  GFX_NOT_DEFINED  /* MISO */
);

static Arduino_ESP32RGBPanel *rgb = new Arduino_ESP32RGBPanel(
  18, 17, 16, 21,           // DE, VSYNC, HSYNC, PCLK
  11, 12, 13, 14, 0,        // R0..R4
  8, 20, 3, 46, 9, 10,      // G0..G5
  4, 5, 6, 7, 15,           // B0..B4
  1, 10, 8, 50,             // hsync_polarity, h_front, h_pulse, h_back
  1, 10, 8, 20,             // vsync_polarity, v_front, v_pulse, v_back
  0,                        // pclk_active_neg
  10000000,                 // prefer_speed / pixel clock ~10 MHz
  false, 0, 0, 0
);

static Arduino_RGB_Display *gfx = new Arduino_RGB_Display(
  480, 480, rgb,
  2, true,                  // rotation=180°, auto_flush
  bus, GFX_NOT_DEFINED,
  st7701_type9_init_operations,
  sizeof(st7701_type9_init_operations)
);
```

Timing (wie README/Code): horizontal porch/pulse **10 / 8 / 50**, vertikal **10 / 8 / 20**, Pixelclock **10 MHz**.

### Boot‑Reihenfolge Display

1. Zuerst **Touch‑Bus** hochfahren (`touchBegin()`).
2. Backlight GPIO **38** `OUTPUT` + `HIGH`.
3. `gfx->begin(10000000)` → `fillScreen(BLACK)`.
4. `lv_init()`, Draw‑Buffer, Display‑Driver (`flush_cb`), Pointer‑Indev (`read_cb`).

### Backlight

| Pin | Funktion |
|---|---|
| **GPIO 38** | Backlight enable |

In dieser Firmware: **einfaches On/Off** (`digitalWrite(38, HIGH/LOW)`), kein PWM in `displaySetBrightness`/`displayTogglePower`.  
(README erwähnt „150 Hz PWM“ als Board‑Fähigkeit; der Code schaltet derzeit nur digital.)

OTA schaltet die Helligkeit oft auf 0 (schwarz); bei Abort muss Backlight wiederhergestellt werden — sonst wirkt das Panel „tot“.

---

## 3. Pin‑Übersicht

### Panel‑Control (ST7701 Command via Soft‑SPI)

| GPIO | Rolle |
|---|---|
| 39 | CS |
| 48 | SCK |
| 47 | MOSI |

### RGB Timing

| GPIO | Rolle |
|---|---|
| 18 | DE |
| 17 | VSYNC |
| 16 | HSYNC |
| 21 | PCLK |

### RGB Daten

| Farbe | GPIOs |
|---|---|
| R0–R4 | 11, 12, 13, 14, **0** |
| G0–G5 | 8, 20, 3, 46, 9, 10 |
| B0–B4 | 4, 5, 6, 7, 15 |

### Touch (GT911)

| GPIO | Rolle |
|---|---|
| **19** | I²C SDA |
| **45** | I²C SCL |
| — | **kein** Reset‑GPIO, **kein** INT‑GPIO belegt |

**Nicht anfassen:** GPIO **41/42** = SD‑Card‑Pins auf diesem Board — niemals für Touch‑Reset missbrauchen.

### Sonstiges

| GPIO | Rolle |
|---|---|
| 38 | Backlight |

---

## 4. Touch (GT911) — Details & Fallen

### Bus

- `Wire.begin(19, 45)`, Clock **50 kHz**, Timeout 50 ms.
- Pullups auf SDA/SCL vor `Wire.begin`.
- Adressen probe: **0x5D** (primär), **0x14** (sekundär). Boot‑Log zeigt oft beide auf dem Bus‑Scan.
- Poll alle **16 ms**.
- Register‑Select und Data‑Read = **getrennte** I²C‑Transaktionen.
- Ready‑Flag (`0x814E` Bit 0x80) zuerst acknowledgen (`write 0`), dann Point‑Buffer (`0x814F`) lesen.

### Koordinaten

- Panel/Framebuffer **nicht** rotiert.
- Touch‑Rohdaten brauchen **180°‑Transform**:
  - `displayX = 479 - rawX`
  - `displayY = 479 - rawY`

### Gesten (unabhängig von LVGL Hit‑Test)

- Short tap **35–650 ms** → z. B. USED/REMAINING Toggle.
- Long press ~900 ms (LVGL `long_press_time`).
- Bei ausgeschaltetem Backlight: erster Touch = **nur Wake** (kein Mode‑Toggle).

### Diagnose

- Live: `GET /api/touch` (I²C‑Scan, Adresse, Poll‑Zähler, Gesten, Koordinaten).
- Nach OTA oft ohne Serial debuggbar.

### Software‑Reset vs. Peripherie

Nach `ESP.restart()` (OTA/Config) können RGB/Touch in kaputtem Zustand hängen.  
Lösung in Firmware: bei `ESP_RST_SW` sofort **100 ms deep sleep** → echter Peripheral‑Reset; nächster Boot `ESP_RST_DEEPSLEEP`.  
Folge: OTA wirkt wie **zwei** kurze Boots, bis das Web‑Portal wieder da ist.

---

## 5. Wi‑Fi / Netz

### Station

- Credentials in **NVS** (nicht als Build‑Flags).
- `WiFi.mode(WIFI_STA)`, `setSleep(false)`, `setAutoReconnect(true)`, TxPower `WIFI_POWER_19_5dBm`.
- Hostname Standard: **`espusage`** → `http://espusage.local/` (mDNS).
- Bis **3** Connect‑Versuche à ~10 s; bei Fail → Setup‑AP.
- Beispiel Homelab: DHCP oft **`192.168.178.123`**.

### Setup / Recovery AP

- SSID: **`ESPUsage-Setup`** (aktuell **ohne** WPA‑Passwort).
- Portal: `http://192.168.4.1/`
- Speichern von SSID/Passwort → Restart in Station.

### NTP / Zeitzone

- `configTime(0, 0, "pool.ntp.org", "time.cloudflare.com")`
- Anzeige‑TZ Europe/Berlin: `CET-1CEST,M3.5.0/2,M10.5.0/3`
- Ohne NTP: relative Restzeiten/Pace‑Marker unzuverlässig (Workaround: Push mit `c_now`).

### UniFi / Isolation (kritische Erkenntnis)

- Panel und Home Assistant können sich **nicht** erreichen (`connection refused` / Timeout), obwohl der PC beide erreicht.
- Typisch: **Client Isolation / IoT‑VLAN Firewall**.
- Symptom: Web‑UI hängt, Usage bleibt auf Cache (`reset time unavailable`, `stale: HA fetch failed`).
- Workaround Firmware: `POST /api/ha/push` (LAN) mit Template‑JSON vom PC; kurz Connect‑Timeouts (1,5 s / 4 s).
- Dauerhaft: Isolation aus oder Firewall‑Regel Panel → HA `:8123`.

### Wi‑Fi Sleep & TLS

- Während OTA: `WiFi.setSleep(false)`.
- Lange HTTPS‑Ketten (Cursor+Codex+Claude) blockieren den Loop → UI/Touch tot.  
  Deshalb: **max. ein Provider pro Loop‑Tick**, `loopWatchPump`/`yield`, Loop‑Task‑Stack **32 KB**.
- TLS‑Pump darf **kein** LVGL/Display nested aufrufen (Stack‑Panic → „NO DATA“).

---

## 6. Loop / Watchdog / OTA

| Thema | Praxis |
|---|---|
| Loop WDT | ~180 s (lange OTA erlauben) |
| OTA | HTTP `:80` + Roh‑TCP **`:8032`**, Chunks klein/paced (z. B. 2–4 KB + Sleep), sonst TCP‑Stall |
| OTA busy | nur `webLoop`, keine HTTPS/MQTT/LVGL |
| Bambu Cloud MQTT | **blockierendes** `mqttClient.connect` — direkt nach Boot keilt `:80` aus → **Deferred Activate nach ~20 s** |
| HA‑Fetch | ebenfalls blockierend; bei Isolation kurz timeouten, bei Fail **Cache nicht überschreiben** |
| Serial‑Flood | nie jeden Loop `clearCooldown()` loggen — blockiert effektiv den HTTP‑Server |

USB‑Flash löscht App‑Partitionen neu; **NVS‑Secrets** bleiben oft erhalten, USB‑Ziehen **resettet Firmware nicht**.

---

## 7. Software‑Stack UI (kurz)

- LVGL 8.4, Color depth 16, Montserrat‑Fonts 12–32.
- Flush: GFX `draw16bitBeRGBBitmap` o. ä. über `flush_cb`.
- Screens: Usage‑Dashboard + Print‑Screen (Bambu).
- Pace‑Marker: `UsageWindow.elapsedPercent` (0–100) über dem Balken; ohne Wert → Marker hidden.
- Reset‑Text: bevorzugt Restzeit (`noch X Tage Y Stunden`), berechnet aus ISO‑Timestamps (+ `c_now` wenn NTP fehlt).

---

## 8. Home Assistant Usage (fromHASS) — fürs zweite Projekt relevant

- Quelle: HA `POST /api/template` mit `| tojson` (ohne `tojson` kommt Python‑Dict mit `'…'` → JSON‑Parse fail).
- Cursor Reset: `sensor.cursor_usage_abrechnungsende` + Start `…_abrechnungsbeginn` für Pace.
- Codex/Claude Reset‑Sensoren analog (5h/Woche bzw. Session/Woche) → Restzeit + `elapsedPercent` mit Fenster 5 h / 7 d.
- Token: Long‑Lived Access Token in NVS (`POST /api/ha/session`), nie committen.

---

## 9. Copy‑Paste Minimal‑Checklist neues Projekt

1. PlatformIO Env wie oben (16 MB, OPI‑PSRAM, Dual‑OTA).
2. Libs: Arduino_GFX 1.6.0 + LVGL 8.4 (+ Json nach Bedarf).
3. Display‑Objekte exakt mit Pin‑Constructor aus Abschnitt 2 übernehmen.
4. Touch: Wire 19/45 @ 50 kHz, GT911 0x5D/0x14, 180°‑Map, kein RST/INT.
5. Backlight GPIO 38 HIGH vor `gfx->begin`.
6. Nach Software‑Reset: Deep‑Sleep‑Trick für saubere RGB/Touch‑Peripherie.
7. Wi‑Fi: NVS‑Credentials, `setSleep(false)`, mDNS, Setup‑AP Fallback.
8. Nie blockierende Cloud‑TLS/MQTT unmittelbar im Boot ohne Grace; HTTP `:80` priorisieren.
9. UniFi Isolation prüfen, bevor „Panel erreicht HA nicht“ debuggt wird.
10. COM‑Port (CH340) für ersten Flash; OTA danach über TCP `:8032` oder HTTP‑Chunks.

---

## 10. Wichtige Quelldateien in espusage

| Datei | Inhalt |
|---|---|
| `src/Display.cpp` / `include/Display.h` | Pins, GFX, LVGL, GT911, UI |
| `src/main.cpp` | Wi‑Fi, Boot‑Reset, Loop, Provider‑Scheduling, Bambu‑Defer |
| `src/WebPortal.cpp` | HTTP UI, OTA `:8032`, `/api/touch`, HA Push |
| `src/providers/HaUsage.cpp` | HA Template, Reset/Pace‑Mapping |
| `platformio.ini` | Board/Flash/PSRAM/Libs |
| `partitions.csv` | Dual OTA Layout |
| `README.md` | Öffentliche Hardware‑Doku (engl.) |

---

*Erzeugt als Arbeitsreferenz aus dem laufenden Homelab‑Betrieb (IP `192.168.178.123`, Upload `COM8`).*
