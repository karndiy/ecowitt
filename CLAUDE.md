# CLAUDE.md — WS90 Weather Dashboard

> Context file for Claude Code. Read this first before changing anything.
> **Language:** The owner (Karn) is Thai. Reply in Thai; code, identifiers and commit messages in English.
> UI text in `templates/index.html` is Thai.

## 1. What this project is

A local weather dashboard for an **Ecowitt WS90** 7-in-1 sensor array (manufactured by Fine Offset), **433 MHz** (Thailand).
There is no Ecowitt gateway. An RTL-SDR dongle and `rtl_433` receive the radio packets directly.

```
WS90 ))) 433.92 MHz ))) RTL-SDR → rtl_433 -F json → app.py → SQLite (ws90.db)
                                                        └→ Flask-SocketIO → browser (Chart.js)
```

- Sensor sends a packet about every **8.8 s**, roughly 9,800 rows/day (about 1.5 MB/day).
- WS90 measures: temperature, humidity, wind avg/gust/direction (ultrasonic), piezo rain, UVI, light (lux). It does **not** measure barometric pressure.
- Runs on Windows (cmd) during development. Target deployment is Raspberry Pi 5 (systemd).
- **Second data path (RS485):** a wired shutter-box Modbus RTU sensor is read by an **ESP8266 NodeMCU + XY-485**
  module. The ESP8266 posts raw registers over WiFi to `POST /api/ingest`. The server decodes them with `rs485_map.json`.
  ```
  RS485 sensor ─A/B─ XY-485 ─TTL─ ESP8266 (firmware/esp8266_rs485) ─WiFi HTTP─ /api/ingest → rs485_readings
  ```

## 2. Files

| File | Purpose |
|---|---|
| `app.py` | Backend core: argument parsing, data sources, SQLite store, Flask routes, Socket.IO, offline watcher |
| `weather_calc.py` | Pure functions (no I/O): dew point, heat index + Thai heat levels, Thai AQI (PCD 2023), pressure trend, `rain_total`, wind rose, calibration, `derive()`, `version_tuple()` |
| `maintenance.py` | Daily DB job thread: downsample RS485 rows older than `--keep-days` into `rs485_hourly`, WAL checkpoint, sqlite backup API to `backups/`, VACUUM on Sundays |
| `integrations.py` | Optional outputs: `Webhook` (queued POST), `MqttBridge` (paho-mqtt imported lazily, HA discovery), `Uploader` (Weather Underground + Windy v2, stdlib urllib) |
| `templates/summary.html` | `/summary`: daily max/min temp, daily + monthly rain (Chart.js), SVG wind rose (single-hue blue ramp by speed), min/avg/max table |
| `templates/devices.html` | `/devices`: device table (online, fw + update badge, read %, queue, links), calibration editor, system status |
| `static/sw.js`, `static/icon-*.png` | PWA service worker (network-first, never caches `/api`, `/socket.io`, `/firmware`) and icons; manifest served by `/manifest.webmanifest` |
| `tests/` | pytest suite (43 tests, incl. MQTT): `weather_calc`, API with Flask test client + temp DB, maintenance, firmware manifest, integrations params |
| `.github/workflows/ci.yml` | pytest on Ubuntu (3.10, 3.12) + Windows, and arduino-cli compile of the firmware (artifact .bin) |
| `publish_firmware.bat/.ps1` | Compile and copy to `firmware_bin/esp8266_rs485-<FW_VERSION>.bin` (keeps 3) for ESP auto-update |
| `install_autostart.bat`, `run_server.bat`, `run_hidden.vbs` | Windows autostart via schtasks (ONLOGON, or ONSTART as SYSTEM with `system`); loop restarts the server; args from `server_args.txt`. Batch files are ASCII + CRLF on purpose (UTF-8 Thai in .bat is unreliable); `run_server.bat` uses `ping` as a delay because `timeout` fails without a console |
| `requirements-optional.txt`, `requirements-dev.txt` | paho-mqtt (only for `--mqtt`), pytest |
| `templates/index.html` | Single-page dashboard: vanilla JS, Chart.js 4.4.1 and socket.io 4.7.5 loaded from cdnjs |
| `requirements.txt` | `flask>=3.0`, `flask-socketio>=5.3` |
| `ws90.service` | systemd unit for the Pi |
| `rs485_map.json` | Register → value map for the RS485 sensor. Hot-reloaded on mtime change |
| `firmware/esp8266_rs485/esp8266_rs485.ino` | ESP8266 Arduino sketch: Modbus RTU master (own CRC, no libs) + HTTP POST + serial `scan`/`dump` tools |
| `firmware/wiring.svg` / `.png` | Wiring diagram |
| `flash_esp8266.bat` + `.ps1` | Windows one-shot: downloads arduino-cli to `tools/`, installs esp8266 core, asks WiFi/server IP, writes patched sketch to `build/` (source keeps placeholders), compiles, uploads (default COM8), opens monitor. Not yet run on a real Windows machine |
| `ota_update.bat` + `.ps1` | Compile current firmware and upload via WiFi with `curl.exe -F firmware=@bin http://IP/update`, then poll `/api/status` until the ESP is back. Remembers `esp_ip` in `tools/esp_config.json` |
| `start_server.bat` | Creates venv, installs deps, runs `app.py --source none` (or passes args) |
| `README.md` | User-facing setup guide (Thai) |
| `templates/help.html` | Full user manual + FAQ in TH/EN/ZH (`/help`). Shares the `lang`/`theme` localStorage keys with the dashboard; has a TOC, FAQ search and print CSS. Each language is one `<section data-lang>`: when adding content, add it to all three |
| `static/wiring_large.png`, `static/wiring_max485_large.png` | Wiring images used by the manual (copies of the files in `firmware/`) |
| `ws90.db` | Runtime data. **Never commit it.** |

## 3. Running

### Windows (cmd)
```cmd
python -m venv venv
venv\Scripts\activate
pip install -r requirements.txt

python app.py --source demo                                  :: fake data, no SDR needed
rtl_433.exe -f 433.92M -F json | findstr WS90                :: check reception, note "id"
python app.py --rtl-bin rtl_433.exe --sensor-id <id>         :: real use
rtl_433.exe -f 433.92M -F json | python app.py --source stdin
```
On Windows the RTL-SDR needs the WinUSB driver, installed with Zadig on "Bulk-In, Interface (Interface 0)".

### Linux / Pi
```bash
sudo apt install rtl-433
python3 -m venv venv && venv/bin/pip install -r requirements.txt
venv/bin/python app.py --sensor-id <id>
```

Dashboard: `http://localhost:5000`

### CLI options
`--source rtl|stdin|demo|none` (default `rtl`; `none` = RS485 only),
`--rs485-map rs485_map.json`, `--ingest-token <secret>` (ESP must send header `X-Token`), `--db ws90.db`, `--host 0.0.0.0`, `--port 5000`,
`--freq 433.92M`, `--rtl-bin rtl_433`, `--rtl-args "-d 1 -g 40"`, `--sensor-id`, `-v`,
`--admin-token`, `--calibration calibration.json`, `--stale-min 5`, `--alert-webhook URL`, `--keep-days 30`, `--backup-dir backups`,
`--keep-backups 7`, `--no-maintenance`, `--firmware-dir firmware_bin`, `--mqtt host[:port]`, `--mqtt-user`, `--mqtt-password`,
`--mqtt-prefix ecowitt`, `--wu-id`, `--wu-key`, `--windy-id`, `--windy-password`, `--upload-device`, `--upload-interval 300`,
`--rs485-demo` (simulated ESP posting CWT-UWD registers every 10 s through the test client), `--log-file`.
`main(argv=None)` accepts an argv list so tests can call it (with `socketio.run` monkeypatched).

## 4. Architecture of `app.py`

- **Sources** each run in one daemon thread:
  - `source_rtl()` spawns rtl_433 with `-F json -M level` and restarts it after 5 s if it exits. stderr lines containing usb/error go to `status["error"]`.
  - `source_stdin()` reads piped JSON.
  - `source_demo()` produces Bangkok-like synthetic data every 8.8 s.
- `process_line()` parses the JSON line and calls `handle_packet()`. That function filters `model == "Fineoffset-WS90"` and the optional `--sensor-id`, inserts the row, emits Socket.IO `reading`, and logs it.
- `Store` wraps SQLite with `check_same_thread=False`, a single `threading.Lock`, and WAL mode.
- `enrich(row)` adds derived values: `dew_point_c` (Magnus), `feels_like_c` (NOAA heat index, only when T ≥ 27 °C), `wind_compass` (16-point), and `*_kmh`.
- Socket.IO runs with `async_mode="threading"` and `allow_unsafe_werkzeug=True` (dev server). Keep the threading mode unless you replace the server.

### Database: table `readings`
`id, ts TEXT (local naive ISO8601, no TZ), sensor_id INTEGER, temperature_c, humidity, wind_dir_deg,
wind_avg_ms, wind_max_ms, uvi, light_lux, rain_mm, battery_mv, battery_ok, supercap_v, rssi, snr, raw TEXT`
plus an index on `ts`.

The column-to-JSON-key mapping lives in the `FIELDS` dict. **To add a field, add it to `FIELDS`.** The schema is generated from that dict, but existing DBs need an `ALTER TABLE` migration (there is no migration system yet).

### rtl_433 WS90 JSON keys
`model, id, battery_ok, battery_mV, temperature_C, humidity, wind_dir_deg, wind_avg_m_s,
wind_max_m_s, uvi, light_lux, flags, rain_mm, supercap_V, firmware, data, mic, rssi, snr`

### RS485 path
- Table `rs485_readings(id, ts, device, start, regs JSON, "values" JSON, error)`. Note that `values` is quoted in SQL.
- `load_map()` caches `rs485_map.json` by mtime. `decode_regs(regs, start, fields)` supports field keys
  `name, label, unit, reg (absolute address), words 1|2, word_order hi_lo|lo_hi, signed, scale, offset, decimals`.
- **RS485 graphs:** small multiples, one Chart.js line per field (own y-axis, no dual axis), built dynamically from the map's fields. `field_meta()` adds `color` (default from `DEFAULT_COLORS` by name: wind blue, temp orange, humid aqua, light/solar yellow, noise magenta, pm red, press violet, rain green, all from the validated dark-mode categorical palette), `chart` (`dots` for direction) and `agg`. Map fields may override `color`/`chart`/`agg`. Live points are appended on Socket.IO `rs485` for ranges ≤24 h. The WS90 cards, charts and status stay hidden until WS90 data exists.
- **i18n + themes (dashboard):** the `I18N` dict in `templates/index.html` has `th`/`en`/`zh` (add a language by adding an object and an `<option>` in `#lang`). Static text uses `data-i18n`; dynamic text goes through `t(key, ...args)`. Map `label` may be a string or `{th, en, zh}`, resolved by `fieldLabel()`. Themes are dark (default) / light / warm via `html[data-theme]` CSS variables, applied before first paint by an inline head script. Choices are saved in localStorage (`lang`, `theme`) with try/catch. `seriesColor()` maps the server's dark-palette colors to the light column of the same validated palette in the light and warm themes (validator: no fails on #ffffff or #fffaf2; contrast WARNs are relieved by chart titles, cards and CSV). Responsive breakpoints: ≤640 px gives 2-column cards and 1-column charts, 641–1100 px gives 2 chart columns, ≤360 px gives 1-column cards.
- Global `rs485_latest[device]`. When the ESP reports an error with no regs, the last good values are kept and the error is shown (`last_ok`). On startup it is loaded from the row with the **max ts** per device (not max id: backfilled rows have new ids but old timestamps).
- **Ingest pipeline:** `decode_regs` → `wc.apply_calibration(values, calibration_for(device))` (`calibration.json` = `{"*": {...}, "<device>": {field: {factor, offset}}}`, mtime-cached, device overrides `*`) → `wc.derive()` adds `heat_index_c` and `dew_point_c`. Stored `values` are calibrated; `regs` stay raw.
- **Backfill:** payload `ts` (epoch) more than 120 s in the past → row stored at that local time, deduplicated on (device, ts), not emitted live and not written to `rs485_latest`. Returns `{backfill: true}` or `{duplicate: true}`.
- **Offline detection:** `stale_watcher()` thread every 30 s; a device silent longer than `--stale-min` → `mark_online(dev, False)` → Socket.IO `device_status`, webhook, MQTT availability offline. The next ingest marks it online. `rs485_latest[dev]["seen"]` is the wall-clock time of the last live ingest.
- **Insights:** `compute_insights(device)` (60 s cache): Thai AQI from 24-h PM averages, `aqi_hours`, pressure trend from the last 3 h, `rain_today_mm`, `rain_1h_mm`, heat level. Included in every `rs485` payload as `insights`, plus `online`.
- **Fields:** `all_fields()` = map fields + `DERIVED_META` (heat index, dew point) when temperature and humidity exist. Use it (not `load_map()`) for history, CSV, summary, maintenance and MQTT.
- `_rs485_rows()` merges `rs485_hourly` (downsampled) and raw rows, ordered by ts; `/api/rs485/history` accepts up to 366 days.
- **Dashboard additions:** insight cards (`#rsIns`), device `<select id="rsSel">` (localStorage `rsdev`, shared with `/summary`), red offline banner, 🔔 browser notifications (hidden unless `isSecureContext`, i.e. localhost/https), kiosk mode (`html.kiosk`, `?kiosk=1` or 🖥, sessionStorage, Wake Lock, reload every 6 h), PWA manifest + service worker (registers only on localhost/https).
- ESP payload: `{"device","slave","func","baud","start","regs":[uint16...],"rssi","uptime","error":null|"text"}`.
- **Firmware v2.9.0: MQTT client** hand-rolled MQTT 3.1.1 QoS 0 (no library). Protocol code sits between `// MQTT-PROTO-BEGIN` / `// MQTT-PROTO-END` as templates over a writer/reader, so it is host-testable with POSIX sockets against a real mosquitto (done: CONNACK, auth, 2-byte remaining length, SUBACK, incoming PUBLISH, PINGRESP, LWT on abrupt close, and end to end with `app.py --mqtt`). Config keys `mqhost` (empty = off), `mqport`, `mquser`, `mqpass`, `mqprefix` (default `ecowitt`), `via` (0 = HTTP, 1 = MQTT). Topics `<prefix>/<device>/raw` (same JSON as HTTP ingest), `/status` (retained `online`, LWT `offline`), `/event` (`{cmd, ok, msg, fw}`), subscribe `/cmd` (`read`, `info`, `fwcheck`, `reboot`, `interval N`). `mqLoop()` reconnects with backoff 5→60 s, pings every 30 s, drops after 95 s silence; commands are stored in `mqPendingCmd` and run by `mqRunCmd()` from `loop()`. `sendBody()` routes live and queued data by `cfg.via`. Serial `mqtt <host>|off`, `set via|mqport N`.
  - **Link-time gotcha (core 3.1.2):** `__wrap_system_restart_local` tail-jumps (`j`, ±128 KB) to `postmortem_report`; sketch code that ends up between them breaks the link with "dangerous relocation: j: cannot encode". Fix in the sketch: big functions carry `APPFN` (`section(".irom0.text.app")`, placed after all core code by the linker script) and `#pragma GCC optimize("no-optimize-sibling-calls")`. Gap is now ~100 KB. **Tag new large functions with `APPFN`.** RAM 54.2 KB static, binary ~494 KB.
- **Server MQTT (two-way):** `MqttBridge` subscribes `<prefix>/+/raw|status|event` on connect (re-subscribes and re-announces HA discovery after reconnect), routes via `handle(topic, payload)` to `on_mqtt_raw` (→ `ingest_payload(d, "mqtt")`, the same function the HTTP route uses; token not checked, broker auth is the gate), `on_mqtt_status` (LWT `offline` → `mark_online(dev, False)` at once) and `on_mqtt_event` (Socket.IO `device_event`, kept in `esp_mqtt[dev]`). `POST /api/devices/<device>/cmd {"cmd"}` (admin token, whitelist) → `send_cmd`. `/api/devices` adds `via` and `mqtt`; `/api/system` `mqtt` is `{host, connected, prefix, raw, bad, cmd}` or null. Tests: `tests/test_mqtt.py` (fake client + real mosquitto if installed; CI installs it).
- **Firmware v2.8.1** fixes blank (white) `/config` and `/log` pages on hardware: pages were built as one big String and `sendPage()` then copied it (`html + PAGE_TAIL`); with ~26 KB heap the allocation failed and an empty body was sent. Now `sendPage()` sends chunked (`pageStart()`, no copy), big handlers call `pageFlush(h)` between sections, the log page body is `LOG_HTML` in PROGMEM sent with `sendContent_P`, and config-page literals use `F()`. RAM 52.2 KB static. **Rule: never build a whole page in one String; flush in parts.**
- **Firmware v2.8.0** (`FW_VERSION`), built against the real core 3.1.2: RAM 53.7 KB static, binary ~484 KB. New in 2.8.0:
  - **Offline queue** `/queue.txt` (lines `epoch,start,r1,...`, cap 64 KB): `queueAdd()` when POST fails or WiFi is down, at most one record per `cfg.qEvery` s (default 60, config key `qevery`, 0 = off), only when NTP time is valid. `queueDrain()` sends up to 5 records per call (every 1.5 s in `loop()`) with `"ts":epoch` after a successful live POST; file offset `qPos` in RAM, file removed when done (a reboot mid-drain resends; the server dedups). Payload has `"queue": qCount`. Serial `queue`, `queue clear`.
  - **Watchdog** `watchdog()`: re-init RS485 at 20/60/180/540… consecutive failed reads; reboot after WiFi lost > 10 min; reboot after no successful POST for `cfg.wdNet` min (default 60, key `wdnet`, 0 = off).
  - **`/sensor` page**: `mbWriteSingle()` (func 06, echo check), `mbRaw_()` (raw frame + CRC). Read ID via 0xFF enquiry of 0x07D0–0x07D1, set ID (0x07D0), set baud code (0x07D1; ESP follows and saves), zero rain (0x6002 = 0x5A), wind zero frame `<addr> AB 01 06 01 02 00 5A A9 CD` + CRC (verified: addr 1 gives `EA FE` as in the manual), generic register write. All use `confirm()` and log persistently.
  - **Auto update** `checkFirmware()`: GET `<server base>/firmware/manifest.json` every 6 h (first after 2 min uptime; `/fwcheck` and serial `fwcheck` force it), `versionNewer()` numeric compare, then `ESPhttpUpdate.update()`. Key `autoupd` (default 1). The server's manifest picks the highest `esp8266_rs485-<ver>.bin` in `--firmware-dir`.
  - Large constant HTML must use `F()`; plain literals land in RAM (RODATA). Host-tested helpers: `versionNewer`, `jsonField`, the queue line parser.
- **Firmware v2.7.0**: WiFi manager (open AP `RS485-Setup-XXXX` + DNS captive portal at 192.168.4.1 when SSID is empty or the connection fails; reboots every 5 min to retry if an SSID is set). Config lives in LittleFS `/config.txt` as key=value lines and is saved on first boot from the compiled defaults, so OTA builds don't need WiFi credentials in code. Scan is a non-blocking state machine (`startScan`/`scanStep`, one probe per `loop()`); never call `server.handleClient()` inside a handler (re-entrancy crashed v2.1.0). Web UI pages: `/` status, `/config` GET/POST, `/modbus?action=scan|sniff|dump` (sniff = non-blocking raw listener per baud: passive 2.5 s, then Modbus probe to addr 1 and 255 capturing raw bytes, with a Thai summary hint), `/api/status` JSON, `/read`, `/reboot`, `/wifireset`, `/update` (ESP8266HTTPUpdateServer). ArduinoOTA runs on port 8266 with `MDNS.enableArduino`. An optional web password (user `admin`) protects the web UI, `/update` and ArduinoOTA. Holding the FLASH button (GPIO0) for 5 s clears WiFi. The ingest payload now also has `ip` and `fw`, and the dashboard shows a "⚙ ตั้งค่า ESP" link.
- v2.1 was compiled against the **real ESP8266 core 3.1.2** (makeEspArduino, nodemcuv2, 4M2M layout): RAM 38.5 KB/80 KB, binary about 411 KB, OTA slot about 1019 KB. It has not been run on hardware yet.
- Keep the forward declarations (`bool saveConfig();`): not every build system auto-generates Arduino prototypes.
- **ESP help (v2.7.0):** `/help` serves `HELP_HTML` (PROGMEM raw string, TH/EN/ZH with client-side tabs, about 10 KB) via `sendContent_P`, so it uses no RAM, plus a link to the server's `/help` derived from `cfg.server`. New serial commands: `webpass clear` (then reboot) and `factory` (erases config.txt and the logs, then reboots).
- **Diagnostics log (v2.6.0):** `logf(level, cat, persist, fmt, ...)` with `LOGI`/`LOGW`/`LOGE`/`LOGP` (persist). The RAM ring buffer holds `LOG_N`=60 entries (msg 66 chars; kept small because static RAM is ~50 KB). `/log.txt` in LittleFS holds only important events (boot plus reset reason and crash `exccause`/`epc1`, WiFi drop/reconnect, OTA, config saves, a 10-minute `SUM` summary, low heap, 30-fail streaks) and rotates to `/log.1.txt` past 24 KB to limit flash wear. Every Modbus attempt failure is logged to RAM with error type, bytes received/expected, ms and the first raw bytes (from `mbRaw`). `cfg.retries` (default 2, config key `retries`) re-reads with a 60 ms gap. The `st` struct counts errors by type, retry successes, fail streaks, read latency, WiFi drops and POST timeouts. NTP via `configTime("<+07>-7", ...)` gives real timestamps once synced (else `+Ns` uptime). WiFi event callbacks only set flags; logging happens in `loop()`. Web: `/log` (stats, Thai hints, filters, auto-refresh), `/api/log` (chunked JSON), `/log.txt[?f=old]`, `/log/clear`. `/api/status` includes `stats`. The ingest payload includes `diag` {read_ok, read_fail, timeout, crc, short, retry_ok, heap, reset}; the dashboard shows the read success % and a 📋 Log link. Serial: `log`, `logfile`. Context: rs485-2 showed 374 ok / 204 fail (~35% fail) before v2.6.0; the cause is not yet diagnosed.
- **Configurable pins (v2.5.0):** `cfg.rxPin`/`txPin`/`dePin`/`rePin` (config keys rxpin/txpin/depin/repin, serial `set rx|tx|de|re N`). SoftwareSerial is default-constructed and started with `rs.begin(baud, SWSERIAL_8N1, rx, tx)` in `rsBegin()`. Web config has presets: XY-485 (RX D5, TX D6), MAX485 per the CyberTice diagram (RO D7, DI D4, DE D6, RE D5), and MAX485 with bridged DE/RE on D1. DE and RE are driven together (HIGH while transmitting). GPIO16 is not allowed as RX.
- **MAX485 module support (v2.4.0):** optional `cfg.dePin` (-1 = auto-direction XY-485, or GPIO5/4/13), set on the web config page (`depin=` in config.txt, serial `set de 5`). All TX goes through `rsSend()`, which raises DE before writing and lowers it 100 µs after the blocking SoftwareSerial write. MAX485 wiring: VCC→3V (MAX485 is a 5 V part; if 3.3 V is unreliable, use 5 V with a divider on RO), RO→D5, DI→D6, DE+RE bridged→D1.
- Firmware wiring: XY-485 TXD (white)→D6 (GPIO12, ESP TX), RXD (red)→D5 (GPIO14, ESP RX), VCC (yellow)→3V. The XY-485 labels are named from the MCU side; the earlier docs had this backwards, via SoftwareSerial. The XY-485 handles direction automatically.
  Defaults: addr 1, 4800 baud, func 3, start 0, count 10, every 10 s. Serial commands at 115200: `scan`, `dump s n`, `read`, `info`, `set addr|baud|func|start|count n`.
- **Sensor identified:** ComWinTop **CWT-UWD series RS485 Small Weather Station** with optical rain gauge (manual V1.7; the earlier CWT-UWD-SD wind-only manual does not apply). Wires: brown 10–30 V, black GND, yellow A+, blue B-. Defaults 4800 8N1, addr 1, func 03. **Data registers are 0x1F4–0x203 (500–515)**: 500 wind ×0.1 m/s, 501 Beaufort, 502 dir 0–7, 503 dir °, 504 RH ×0.1, 505 temp ×0.1 (signed), 506 noise ×0.1 dB, 507 PM2.5, 508 PM10, 509 pressure ×0.1 kPa (= hPa), 510–511 lux 32-bit hi/lo, 512 lux ×100, 513 rain ×0.1 mm (cumulative, resets at power-off or by writing 0x5A to 0x6002), 514 reserved, 515 solar W/m². Params: 0x07D0 slave ID, 0x07D1 baud (0=2400, 1=4800, 2=9600, 3=19200, 4=38400, 5=57600, 6=115200, 7=1200). ID enquiry: `FF 03 07 D0 00 01 91 59`. **Working as of 2026-12-24:** device `rs485-2` (172.22.1.178, fw 2.5.1) on a MAX485 wired per the CyberTice diagram (RO→D7, DI→D4, DE→D6, RE→D5, VCC from VIN 5 V), reading regs 500–515 at 4800 baud. Sample indoor reading: wind 0.7 m/s, RH 53.0 %, 26.0 °C, noise 54.9 dB, PM2.5 16, PM10 17, 1008 hPa, 175 lux; the map decodes correctly. Root causes of the earlier failures: PSU polarity looked reversed (meter showed −11.72 V), the XY-485 TXD/RXD labels were misread, and the new board was flashed with v2.4.0 (fixed pins) while wired for D7/D4. v2.3.0 scan probes f3 reg0/500/2000 and f4 reg0, sniff queries reg 500 and the 0xFF ID enquiry, and firmware defaults are start=500 count=16. `rs485_map.json` holds the full 12-field map.
- Firmware was verified by compiling on the host against a mock Arduino layer with a simulated Modbus slave (CRC vector 01 03 00 00 00 01 → 84 0A). It has not yet been compiled with the real ESP8266 core.

### HTTP API
| Route | Returns |
|---|---|
| `GET /` | dashboard |
| `GET /api/latest` | `{reading (enriched), today, status}` |
| `GET /api/history?hours=N` | bucketed averages, at most ~720 points, N between 0.25 and 744 |
| `GET /api/export.csv?hours=N` | raw rows as CSV |
| Socket.IO `reading` | `{reading, today, status}` on every packet and on connect |
| Socket.IO `status` | status/error updates |
| `POST /api/ingest` | ESP8266 data (optional `X-Token`) → `{ok, values}` |
| `GET /api/rs485/latest` | latest per device + `meta` (label/unit) |
| `GET /api/rs485/history?hours=N[&device=]` | `{device, fields:[meta], points:[{ts, v}]}`, bucketed to ≤720 points; per-field `agg` is avg, max (rain) or circ (direction, circular mean); defaults to the latest device and skips error rows |
| `GET /api/rs485/export.csv?hours=N` | decoded RS485 rows as CSV |
| Socket.IO `rs485` | push on every ingest |
| Socket.IO `device_status` | `{device, online, last_seen, ip}` when a device goes offline/online |
| `GET /api/rs485/summary?days=N[&device=]` | `{device, fields, daily:[{date, n, <field>:{min,avg,max}, rain_total}], monthly:[{month, rain_total, days}]}` |
| `GET /api/rs485/windrose?hours=N[&device=]` | `{bins, dirs (16), pct[16][6], calm_pct, n}` |
| `GET /api/devices` | per device: online, last_ts, age_s, ip, fw, rssi, diag, queue, rows_24h, errors_24h |
| `GET /api/system` | db size, row counts, last maintenance, upload status, mqtt/webhook flags, firmware info |
| `GET/POST /api/calibration` | read / replace `calibration.json` (POST needs `X-Token` if admin/ingest token set) |
| `GET /firmware/manifest.json`, `/firmware/<bin>` | `{version, file, size, url}` for ESP auto update |
| `POST /api/devices/<device>/cmd` | `{"cmd": "read"|"info"|"fwcheck"|"reboot"|"interval N"}` → MQTT `<prefix>/<device>/cmd` (needs `--mqtt`, admin token if set) |
| Socket.IO `device_mqtt`, `device_event` | ESP MQTT status changes / command results |
| `GET /summary`, `/devices`, `/manifest.webmanifest`, `/sw.js` | pages / PWA |

## 5. Domain rules (important; don't break these)

- **`rain_mm` is cumulative** from the sensor. Rainfall over a period is the sum of positive deltas. A negative delta means a counter reset (battery change or reboot): add the new value and do not subtract. See `Store.rain_since()`, and mirror the same logic in the `rainDeltas()` JS function.
- Rain-chart deltas are computed from the `MAX(rain_mm)` of each bucket.
- Wind direction is the direction the wind blows **from**. The compass needle points to that direction.
- `ts` is stored as **local naive time**. In `history()`, bucketing uses `strftime('%s', ts)` and `datetime(..., 'unixepoch')`. This round-trips the same naive time, so don't "fix" it by adding `'localtime'` without rethinking the whole path.
- W/m² on the UI is approximated as `lux / 126.7`. Label it as approximate.
- UV levels follow the WHO bands: <3 low, <6 moderate, <8 high, <11 very high, ≥11 extreme.

## 6. Conventions

- `app.py` is ~950 lines. Pure calculations, maintenance and integrations already live in their own modules. **Next refactor:** move `Store` to `store.py`, the WS90/RS485 sources to `sources.py`, and routes to `web.py` (keep module-level globals in one place). Put new pure logic in `weather_calc.py` with tests.
- No build step for the frontend. Plain JS and CDN libraries from **cdnjs only**.
- Dark theme uses the CSS variables in `:root`. Each metric has its own colour variable (`--temp`, `--hum`, `--wind`, `--gust`, `--rain`, `--uv`); reuse them.
- Must work on both Windows and Linux. Use no shell features in `subprocess`, pass args as a list (already done via `shlex.split`), and don't hard-code paths.
- Python 3.10+. Standard library preferred. Ask before adding dependencies.

## 7. Testing

`python -m pytest` (requirements-dev.txt): 43 tests, run in CI. The `server` fixture in `tests/conftest.py` calls `app.main([...])` with a temp DB and resets module globals. Manual checks:
1. `python app.py --source demo`, open the page, and confirm the cards update every ~9 s.
2. Pipe sample lines through stdin, including a non-WS90 model, a garbage line and a rain-counter reset. Then check `/api/latest` with `today.rain_today`.

Sample WS90 line:
```json
{"time":"2026-12-17 12:00:00","model":"Fineoffset-WS90","id":51234,"battery_ok":0.88,"battery_mV":3000,"temperature_C":31.2,"humidity":62,"wind_dir_deg":135,"wind_avg_m_s":2.1,"wind_max_m_s":3.4,"uvi":7.1,"light_lux":82000.0,"flags":130,"rain_mm":100.0,"supercap_V":4.9,"firmware":152,"mic":"CRC","rssi":-5.1,"snr":20.3}
```
Rain test: 100.0 → 101.5 → 0.3 (reset) → 0.8 should give a total of **2.3 mm**.

## 8. Known limitations / backlog

Priority order. Confirm with Karn before starting big items.

0. **RS485 bring-up**: get the real register map from `dump`, fill `rs485_map.json`, add RS485 charts (history endpoint exists, no chart yet), add RS485 to CSV export. (ESP settings are now in LittleFS via web config: done in v2.)

1. **pytest for the WS90 path**: `Store.rain_since`, `compass`, `handle_packet` filtering, `/api/latest` (the RS485 path is covered).
2. **Data retention for WS90**: `readings` is not downsampled yet (RS485 is, via `rs485_hourly`).
3. **Pressure**: optional BME280 on Pi I²C (`--bme280`), new `pressure_hpa` column and card. Skip it gracefully on Windows.
4. **Threshold alerts**: gust, rain rate, heat index, UV, AQI → Telegram / LINE Messaging API (offline alerts via webhook exist). Add cooldown.
5. ~~MQTT~~ done for RS485 (`--mqtt`); WS90 readings are not published yet.
6. ~~Stale detection~~ done for RS485; WS90 low `battery_mV` / `supercap_V` warning still open.
7. ~~Summary page~~ done (`/summary`, RS485 only).
8. **Production server**: replace the Werkzeug dev server (e.g. `simple-websocket` + gunicorn threads on Pi, or waitress on Windows). Optional basic auth.
9. **Config file** (`config.toml`) instead of a long CLI.
10. ~~Calibration~~ done for RS485 (`calibration.json`, `/devices`); WS90 not yet.
11. **Hardware UART** for RS485 (no rewiring: RX = UART0 swapped to GPIO13/D7, TX = Serial1 GPIO2/D4; diagram `firmware/wiring_hw_uart.svg`). Proposed to Karn, not chosen yet. Might fix the ~35% read failures if they come from SoftwareSerial timing.
12. Firmware 2.9.0 is compiled (MQTT protocol host-tested against mosquitto) but **not yet run on hardware**. The board reported blank /config and /log pages on 2.8.x (fixed in 2.8.1 by chunked pages).

## 9. Don'ts

- Don't remove the `raw` column; it allows re-processing later.
- Don't switch to UTC storage without migrating existing data.
- Don't load libraries from CDNs other than cdnjs.
- Don't commit `ws90.db`, `venv/` or `rtl_433.exe`.
- Don't commit real WiFi credentials in the `.ino`.
- Don't add a Modbus library to the firmware unless needed: the hand-rolled one is tested and has no dependencies.
- Don't commit `calibration.json`, `server_args.txt`, `firmware_bin/`, `backups/` or `logs/` (runtime, in .gitignore).
- Don't reuse a `FW_VERSION` for a different build: auto update compares versions only.
