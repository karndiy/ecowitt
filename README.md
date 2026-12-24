# WS90 Weather Dashboard

รับข้อมูล Ecowitt WS90 (433 MHz) ผ่าน RTL-SDR + `rtl_433` → เก็บลง SQLite → แสดงผล realtime ด้วย Flask + Socket.IO

```
WS90 ))) 433.92 MHz ))) RTL-SDR → rtl_433 -F json → app.py → ws90.db
                                                        └→ Socket.IO → เบราว์เซอร์
```

## ติดตั้งบน Raspberry Pi

```bash
sudo apt update && sudo apt install -y rtl-433 python3-venv
# กันไม่ให้ไดรเวอร์ DVB-T แย่งดองเกิล
echo 'blacklist dvb_usb_rtl28xxu' | sudo tee /etc/modprobe.d/blacklist-rtl.conf
sudo modprobe -r dvb_usb_rtl28xxu

cd ~/ws90-dashboard
python3 -m venv venv && venv/bin/pip install -r requirements.txt
```

### ทดสอบว่าได้ยิน WS90 ไหม
```bash
rtl_433 -f 433.92M -F json | grep WS90
```
ควรเห็นบรรทัด JSON `"model":"Fineoffset-WS90"` ประมาณทุก 8.8 วินาที จด `id` ไว้ใช้กับ `--sensor-id`

## รัน

```bash
venv/bin/python app.py                       # รัน rtl_433 ให้อัตโนมัติ
venv/bin/python app.py --sensor-id 51234     # รับเฉพาะตัวเรา
venv/bin/python app.py --source demo         # ทดสอบโดยไม่มี SDR
rtl_433 -F json | venv/bin/python app.py --source stdin   # ป้อนเอง
```
เปิด `http://<ip-ของ-pi>:5000`

| ตัวเลือก | ค่าเริ่มต้น | คำอธิบาย |
|---|---|---|
| `--source` | `rtl` | `rtl` / `stdin` / `demo` |
| `--db` | `ws90.db` | ไฟล์ SQLite |
| `--port` | `5000` | พอร์ตเว็บ |
| `--freq` | `433.92M` | ความถี่ |
| `--rtl-args` | | อาร์กิวเมนต์เพิ่ม เช่น `"-d 1 -g 40"` (เลือกดองเกิล / gain) |
| `--sensor-id` | | กรองเฉพาะ WS90 ID |

## รันอัตโนมัติเมื่อบูต
```bash
sudo cp ws90.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now ws90
journalctl -u ws90 -f
```
(แก้ `User` และ path ในไฟล์ให้ตรงกับเครื่อง)

## API

| Endpoint | คืนค่า |
|---|---|
| `GET /api/latest` | ค่าล่าสุด + ค่าคำนวณ (จุดน้ำค้าง, รู้สึกเหมือน, ทิศ) + สถิติวันนี้ |
| `GET /api/history?hours=24` | ย้อนหลัง (เฉลี่ยเป็นช่วงอัตโนมัติ สูงสุด ~720 จุด) |
| `GET /api/export.csv?hours=24` | ดาวน์โหลด CSV ข้อมูลดิบ |
| Socket.IO event `reading` | push ทุกครั้งที่ได้รับแพ็กเก็ต |

## หมายเหตุข้อมูล
- `rain_mm` จากเซ็นเซอร์เป็น **ค่าสะสม** — ฝนรายวัน/รายชั่วโมงคำนวณจากผลต่าง และรองรับกรณีตัวนับรีเซ็ต (เปลี่ยนถ่าน)
- ทิศลมเป็นทิศที่ลม **พัดมาจาก** (มาตรฐานอุตุฯ) — เข็มชี้ไปทางทิศนั้น
- ค่า W/m² ประมาณจาก lux ÷ 126.7 (คร่าว ๆ สำหรับแสงแดด)
- ข้อมูล ~9,800 แถว/วัน ≈ 1.5 MB/วัน — SQLite รับได้สบายหลายปี
- ความกดอากาศไม่มี เพราะ WS90 ไม่ได้วัด (ใน Gateway ของ Ecowitt วัดจากตัว Gateway) — เพิ่ม BME280 บน Pi ได้ถ้าต้องการ

## เซ็นเซอร์ RS485 ผ่าน ESP8266 (ส่วนเสริม)

```
เซ็นเซอร์ RS485 ─A/B─ XY-485 ─TTL─ NodeMCU ESP8266 ─WiFi─ POST /api/ingest ─ dashboard
```
ผังการต่อสาย: `firmware/wiring.png`

**ทางลัด (Windows):** ดับเบิลคลิก `flash_esp8266.bat` (หรือ `flash_esp8266.bat COM8` ใน cmd) สคริปต์จะติดตั้ง arduino-cli + ESP8266 core, ถามค่า WiFi, คอมไพล์, อัปโหลด และเปิด Serial Monitor ให้เอง จากนั้นรัน `start_server.bat` ในอีกหน้าต่าง

**ทางปกติ:**
1. เปิด `firmware/esp8266_rs485/esp8266_rs485.ino` ใน Arduino IDE (Board: NodeMCU 1.0) แล้วแก้ `WIFI_SSID`, `WIFI_PASS`, `SERVER_URL` (IP เครื่องที่รัน app.py)
2. แฟลช แล้วเปิด Serial Monitor ที่ 115200 (เลือก Newline) แล้วพิมพ์ `scan` เพื่อหา address/baud
3. พิมพ์ `set baud ...` / `set addr ...` ตามที่เจอ แล้วพิมพ์ `dump 0 20` (ถ้าไม่มีอะไรตอบ ลอง `dump 500 20`)
4. แก้ `rs485_map.json` ให้ตรงกับ register จริง ไม่ต้องรีสตาร์ท server เพราะ map โหลดใหม่เอง
5. รัน `python app.py --source none` ถ้าไม่ได้ใช้ WS90 ด้วย

ทดสอบ endpoint โดยไม่ต้องมี ESP (Windows cmd):
```cmd
curl -X POST http://localhost:5000/api/ingest -H "Content-Type: application/json" -d "{\"device\":\"test\",\"start\":0,\"regs\":[625,312]}"
```

## Firmware v2: WiFi Manager + หน้าเว็บตั้งค่า + OTA

- **ครั้งแรก / ต่อ WiFi ไม่ได้:** ESP จะเปิด WiFi ชื่อ `RS485-Setup-XXXX` ให้ต่อด้วยมือถือ หน้าตั้งค่าจะเด้งขึ้นเอง (หรือเปิด http://192.168.4.1)
- **หน้าเว็บของ ESP:** `http://<IP ESP>` หรือ `http://rs485-1.local`
  - สถานะ / ค่าล่าสุด
  - `/config` ตั้งค่า WiFi, server URL, Modbus (addr/baud/func/register/interval), รหัสผ่านหน้าเว็บ
  - `/modbus` สำหรับ scan / dump ผ่านเบราว์เซอร์
  - `/update` สำหรับอัปโหลดไฟล์ `.bin`
- **ล้าง WiFi:** กดปุ่ม FLASH ค้าง 5 วินาที หรือเมนูตั้งค่า > ล้าง WiFi
- ค่าที่ตั้งจะบันทึกลง flash (LittleFS) ไม่หายเมื่อปิดไฟหรืออัป OTA

### อัป code ผ่าน WiFi (OTA)
ต้องแฟลช v2 ผ่าน USB หนึ่งครั้งก่อน (`flash_esp8266.bat COM8`) จากนั้นไม่ต้องเสียบสายอีก:
```cmd
ota_update.bat 172.22.1.174
```
สคริปต์จะคอมไพล์ `firmware\esp8266_rs485` → ส่งเข้า `http://IP/update` → รอ ESP กลับมาออนไลน์
หรือใช้ Arduino IDE: Tools > Port > เลือก network port ของ ESP (ArduinoOTA port 8266)
ถ้าตั้งรหัสผ่านหน้าเว็บ OTA จะใช้รหัสเดียวกัน (user `admin`)

### ใช้โมดูล MAX485 แทน XY-485 (firmware v2.4.0+)
| MAX485 | NodeMCU / เซ็นเซอร์ |
|---|---|
| VCC | 3V (ถ้าไม่เสถียร ใช้ 5V แต่ต้องมีตัวต้านทานแบ่งแรงดันที่ RO) |
| GND | G |
| RO | D5 |
| DI | D6 |
| DE + RE (จั๊มรวมกัน) | D1 |
| A | สายเหลือง |
| B | สายน้ำเงิน |

แล้วตั้ง **ขา DE/RE = D1** ที่หน้าตั้งค่าของ ESP

### เปลี่ยนขาได้ที่หน้าตั้งค่า (firmware v2.5.0+)
หน้า `/config` > **ขาเชื่อมต่อโมดูล RS485** มีปุ่มชุดสำเร็จรูป:
- **XY-485:** RXD(แดง)→D5, TXD(ขาว)→D6
- **MAX485 ตามภาพ CyberTice:** RO→D7, DI→D4, DE→D6, RE→D5
- **MAX485 แบบรวม DE/RE:** RO→D5, DI→D6, DE+RE→D1

### กราฟ RS485
Dashboard มีกราฟย้อนหลังของทุกค่าใน `rs485_map.json` (กราฟละ 1 ค่า สีตามชนิดค่า) เลือกช่วง 6 ชม. / 24 ชม. / 7 วัน / 30 วัน ได้ และดาวน์โหลด CSV ได้
เปลี่ยนสีหรือรูปแบบกราฟของแต่ละค่าได้ใน map เช่น `"color": "#e76624"`, `"chart": "dots"`, `"agg": "max"`

### ภาษาและธีม
มุมขวาบนของ dashboard เลือกได้:
- **ธีม:** มืด / สว่าง / อบอุ่น
- **ภาษา:** ไทย / English / 中文
ระบบจำค่าที่เลือกไว้ในเบราว์เซอร์ และหน้าเว็บปรับขนาดตามจอมือถือ แท็บเล็ต และคอมพิวเตอร์
ชื่อค่าใน `rs485_map.json` ใส่ได้หลายภาษา เช่น `"label": {"th": "อุณหภูมิ", "en": "Temperature", "zh": "温度"}`

### Log สำหรับตรวจสอบปัญหา (firmware v2.6.0+)
เปิด `http://<IP ESP>/log` (หรือกด 📋 Log บน dashboard)
- **สรุป:** อัตราอ่านสำเร็จ, ชนิดข้อผิดพลาด (timeout/CRC/short), เวลาอ่าน, WiFi, RAM, สาเหตุการบูตล่าสุด และคำแนะนำแก้ปัญหาอัตโนมัติ
- **Log ล่าสุด 60 รายการ:** กรองตามชนิดได้ และรีเฟรชเองทุก 5 วินาที
- **Log ใน flash:** เก็บเหตุการณ์สำคัญไว้แม้รีบูต ดาวน์โหลดได้จากปุ่ม ⬇
- **ตั้งค่า "ลองซ้ำเมื่ออ่านพลาด":** ค่าเริ่มต้น 2 ครั้ง ปรับได้ที่หน้าตั้งค่า

### คู่มือการใช้งานและ FAQ (3 ภาษา)
- **Server:** `http://<IP server>:5000/help` (กด ❓ คู่มือ บน dashboard) เป็นคู่มือเต็ม มีผังต่อสาย ขั้นตอนเริ่มต้น การใช้งาน และ FAQ ที่ค้นหาได้ สั่งพิมพ์หรือบันทึกเป็น PDF ได้
- **ESP8266:** `http://<IP ESP>/help` เป็นคู่มือย่อ มีคำสั่ง Serial และ FAQ
- ถ้าลืมรหัสผ่านหน้าเว็บของ ESP: ต่อ USB แล้วพิมพ์ `webpass clear` ใน Serial Monitor (ถ้าพิมพ์ `factory` จะล้างค่าทั้งหมด)

## ฟีเจอร์ชุดใหม่ (server + firmware v2.8.0)

### อัปเดตจากเวอร์ชันเดิม (ทำครั้งเดียว)
```cmd
:: 1) หยุด server เดิม (ปิดหน้าต่าง cmd) แล้วเปิดใหม่ เพื่อให้ฐานข้อมูลสร้างตารางใหม่อัตโนมัติ
start_server.bat
:: 2) อัป ESP เป็น v2.8.0 ผ่าน WiFi (ครั้งนี้ต้องระบุ IP หลังจากนี้อัปเองได้)
ota_update.bat 172.22.1.178
```
ค่าที่ตั้งไว้ใน ESP (WiFi, ขา, register) ไม่หาย

### Dashboard
- **การ์ดสรุป:** AQI ไทย (เฉลี่ย 24 ชม. เกณฑ์ คพ. 2566), ดัชนีความร้อน + ระดับเตือน, แนวโน้มอากาศจากความกดอากาศ 3 ชม., ฝนวันนี้ / 1 ชม.
- **ESP ขาดการติดต่อ > 5 นาที:** แถบแดง + แจ้งเตือนเบราว์เซอร์ (🔔 ใช้ได้เมื่อเปิดผ่าน localhost/https) + webhook (`--alert-webhook`)
- **เลือกอุปกรณ์** เมื่อมี ESP หลายตัว
- **🖥 โหมดจอแสดงผล** (`/?kiosk=1`) และ **ติดตั้งเป็นแอป (PWA)**
- **📊 `/summary`:** สูงสุด/ต่ำสุดรายวัน, ฝนรายวัน/รายเดือน, กุหลาบลม, ตารางรายวัน
- **📡 `/devices`:** สถานะ ESP ทุกตัว, ปรับเทียบค่า (factor/offset → `calibration.json`), สถานะระบบ

### Server
| ตัวเลือก | ค่าเริ่มต้น | ใช้ทำอะไร |
|---|---|---|
| `--stale-min` | `5` | นาทีที่ถือว่า ESP ขาดการติดต่อ |
| `--alert-webhook` | | POST JSON เมื่อ ESP offline/online |
| `--keep-days` | `30` | ข้อมูลเก่ากว่านี้ย่อเป็นรายชั่วโมง (0 = ไม่ย่อ) |
| `--backup-dir` / `--keep-backups` | `backups` / `7` | สำรองฐานข้อมูลรายวัน |
| `--no-maintenance` | | ปิดงานดูแลฐานข้อมูล |
| `--calibration` | `calibration.json` | ไฟล์ค่าปรับเทียบ |
| `--admin-token` | (= `--ingest-token`) | token สำหรับบันทึกค่าปรับเทียบ |
| `--firmware-dir` | `firmware_bin` | ไฟล์ .bin สำหรับ ESP อัปเดตเอง |
| `--mqtt host[:port]` `--mqtt-user` `--mqtt-password` `--mqtt-prefix` | | MQTT + Home Assistant discovery (`pip install -r requirements-optional.txt`) |
| `--wu-id` `--wu-key` | | ส่งขึ้น Weather Underground |
| `--windy-id` `--windy-password` | | ส่งขึ้น Windy (stations.windy.com) |
| `--upload-device` `--upload-interval` | ล่าสุด / `300` | อุปกรณ์และรอบการส่ง WU/Windy |
| `--log-file` | | เขียน log ลงไฟล์ (หมุน 5 MB × 3) |
| `--rs485-demo` | | จำลอง ESP สำหรับทดสอบ |

**เปิด server เองเมื่อเปิดเครื่อง (Windows):** `install_autostart.bat` (เมื่อ login) หรือ `install_autostart.bat system` (ตอนบูต, Run as administrator) ตัวเลือกแก้ใน `server_args.txt`, log ที่ `logs\server.log`, ยกเลิกด้วย `install_autostart.bat remove`

### Firmware v2.8.0
- **คิวออฟไลน์:** ส่งไม่ได้ → เก็บลง flash ทุก 60 วินาที (~12 ชม.) แล้วส่งย้อนหลังพร้อมเวลาจริง (ต้องมีเวลา NTP)
- **Watchdog:** อ่านพลาดติดกัน → เริ่ม serial ใหม่ · WiFi หลุด > 10 นาที หรือส่งไม่ได้ > 60 นาที → รีบูต
- **`/sensor`:** อ่าน/ตั้ง address, ตั้ง baud, ล้างฝนสะสม, ตั้งศูนย์ลม, เขียน register
- **อัปเดตอัตโนมัติ:** รัน `publish_firmware.bat` บนเครื่อง server → ESP เช็คทุก 6 ชม. (หรือกด "เช็คเดี๋ยวนี้") แล้วอัปเดตเอง อย่าลืมเพิ่ม `FW_VERSION` ทุกครั้ง

### ทดสอบ
```cmd
pip install -r requirements-dev.txt
python -m pytest
```
GitHub Actions (`.github/workflows/ci.yml`) รัน pytest บน Linux/Windows และคอมไพล์ firmware ทุกครั้งที่ push

## MQTT ทั้ง server และ ESP8266 (firmware v2.9.0)
- **ESP:** มี MQTT client ในตัว ไม่ต้องลงไลบรารีเพิ่ม ตั้งค่าที่หน้าตั้งค่า (การ์ด MQTT) ได้แก่ Broker, Port, User, Password, prefix และช่องทางส่งข้อมูล (HTTP หรือ MQTT)
  - `ecowitt/<device>/raw`: ข้อมูลดิบ (JSON เดียวกับ HTTP)
  - `/status`: online/offline แบบ retained (LWT)
  - `/event`: ผลของคำสั่ง
  - `/cmd`: รับคำสั่ง `read`, `info`, `fwcheck`, `reboot`, `interval <n>`
- **Server:** `--mqtt <broker> --mqtt-user <u> --mqtt-password <p>` สมัครรับ `ecowitt/+/raw|status|event` แล้วส่งเข้าที่เดียวกับ HTTP (แปลงค่า ปรับเทียบ บันทึก กราฟ) ESP หลุดจะรู้ทันทีจาก LWT และส่งค่าที่แปลงแล้วให้ Home Assistant เหมือนเดิม
- **ส่งคำสั่งหา ESP:** ปุ่มในหน้า 📡 `/devices` หรือ `POST /api/devices/<device>/cmd {"cmd":"info"}`
- **Broker:** ติดตั้ง Mosquitto (วิธีอยู่ในคู่มือ `/help` หัวข้อ 11) แล้วเพิ่ม `listener 1883` และ password file
- ไม่มี TLS ใช้ใน LAN เท่านั้น
