/*
  ESP8266 (NodeMCU) + XY-485 -> RS485 Modbus RTU sensor -> HTTP POST to dashboard (/api/ingest)
  Firmware v2: WiFi Manager (captive portal) + web config + Modbus tools in browser + OTA update
  v2.8: offline queue (LittleFS) + watchdog + sensor commands (/sensor) + auto firmware update from server
  v2.9: MQTT client ในตัว (ไม่ใช้ไลบรารี): ส่งข้อมูลผ่าน broker, สถานะ online/offline (LWT), รับคำสั่งจาก server

  ---------------------------------------------------------------------------
  การต่อสาย
    เซ็นเซอร์ น้ำตาล -> PSU +12V/+24V (10-30V) (ห้ามต่อเข้า ESP)   เซ็นเซอร์ ดำ -> PSU GND
    เซ็นเซอร์ เหลือง -> XY-485 A+                     เซ็นเซอร์ น้ำเงิน -> XY-485 B-
    XY-485 VCC(เหลือง) -> 3V  GND(ดำ) -> G  TXD(ขาว) -> D6 (GPIO12, ESP TX)  RXD(แดง) -> D5 (GPIO14, ESP RX)
    (ป้ายบน XY-485 ตั้งชื่อจากมุม MCU: TXD = ขาที่ต่อกับ TX ของ MCU)
    PSU GND -> NodeMCU G (กราวด์ร่วม)
  ขา RX/TX/DE/RE เปลี่ยนได้ที่หน้าตั้งค่า (มีชุดสำเร็จรูป) เช่น MAX485 ตามภาพ CyberTice:
    RO -> D7  DI -> D4  DE -> D6  RE -> D5  VCC -> 3V (หรือ VIN 5V)  GND -> G
  หรือ MAX485 แบบรวม DE/RE:
    VCC -> 3V   GND -> G   RO -> D5   DI -> D6   DE+RE (บัดกรี/จั๊มรวมกัน) -> D1 (GPIO5)
    A -> เหลือง  B -> น้ำเงิน   แล้วตั้ง "ขา DE/RE = D1" ที่หน้าตั้งค่า

  ---------------------------------------------------------------------------
  การใช้งาน
  1) ครั้งแรก / ต่อ WiFi ไม่ได้ -> ESP เปิด WiFi ชื่อ "RS485-Setup-XXXX" (ไม่มีรหัส)
     ต่อด้วยมือถือ แล้วหน้าตั้งค่าจะเด้งขึ้นเอง (หรือเปิด http://192.168.4.1)
  2) ต่อ WiFi ได้แล้ว -> เปิด http://<IP ของ ESP>  หรือ  http://<device>.local
     - หน้าแรก: สถานะ, ค่าล่าสุด
     - /config : ตั้งค่า WiFi, server, Modbus (บันทึกลง flash ไม่หายเมื่อปิดไฟ)
     - /modbus : scan หาเซ็นเซอร์ / ดักฟังข้อมูลดิบ (sniff) / dump register ผ่านเบราว์เซอร์
     - /log    : log + สถิติ + คำแนะนำแก้ปัญหา (ดาวน์โหลด log ใน flash ได้)
     - /sensor : คำสั่งเซ็นเซอร์ CWT-UWD: อ่าน/ตั้ง address, ตั้ง baud, ล้างฝนสะสม, ตั้งศูนย์ลม, เขียน register
     - คิวออฟไลน์: ส่งไม่ได้ (server/WiFi ล่ม) -> เก็บค่าลง flash ทุก qevery วินาที แล้วส่งย้อนหลังเมื่อกลับมา
     - watchdog: อ่านพลาดติดกัน -> เริ่ม serial ใหม่ / ส่งไม่สำเร็จนาน -> รีบูต (ตั้งได้ที่หน้าตั้งค่า)
     - อัปเดตอัตโนมัติ: เช็ค <server>/firmware/manifest.json ทุก 6 ชม. ถ้ามีเวอร์ชันใหม่จะอัปเดตเอง
     - MQTT (ตั้งที่หน้าตั้งค่า): topic <prefix>/<device>/raw (ข้อมูล), /status (online/offline retained),
       /event (ผลคำสั่ง), รับคำสั่งที่ /cmd: read | reboot | fwcheck | info | interval <n>
     - /help   : คู่มือย่อ + FAQ (ไทย / English / 中文) และลิงก์คู่มือฉบับเต็มบน server
     - /update : อัปเดต firmware ผ่าน WiFi (อัปโหลดไฟล์ .bin ในเบราว์เซอร์ หรือ ota_update.bat)
     - ArduinoOTA port 8266: Arduino IDE เห็นเป็น "network port" / espota.py -i <IP>
       (ถ้าตั้งรหัสผ่านหน้าเว็บ OTA จะใช้รหัสเดียวกัน)
     - /api/status : JSON
  3) กดปุ่ม FLASH ค้าง 5 วินาที (ขณะทำงาน) -> ล้าง WiFi แล้วกลับเข้าโหมดตั้งค่า

  ค่าด้านล่างเป็นค่าเริ่มต้น ใช้เฉพาะตอนยังไม่เคยบันทึกจากหน้าเว็บ
  (flash_esp8266.bat แทนค่าให้อัตโนมัติ)

  คำสั่ง Serial (115200, Newline): scan | sniff | log | logfile | queue | queue clear | fwcheck | mqtt <host>|off | webpass clear | factory |
    dump <start> <count> | read | info | set addr|baud|func|start|count|interval|rx|tx|de|re|qevery|wdnet|autoupd|via|mqport <n> | save | wifireset | reboot

  ไลบรารี: มากับ ESP8266 core ทั้งหมด   Board: NodeMCU 1.0 (ESP-12E Module)
*/

#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>
#include <ESP8266httpUpdate.h>
#include <ESP8266mDNS.h>
#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <SoftwareSerial.h>
#include <StreamString.h>
#include <time.h>

// ---- จัดวางโค้ดใน flash (แก้ "dangerous relocation: j: cannot encode" ตอน link)
// ESP8266 core 3.1.2: ฟังก์ชัน __wrap_system_restart_local กระโดด (j, ระยะไม่เกิน 128 KB) ไปหา postmortem_report
// ถ้าโค้ดของ sketch ไปอยู่ระหว่างสองฟังก์ชันนี้มากเกินไปจะ link ไม่ผ่าน -> ย้ายฟังก์ชันใหญ่ไป section .irom0.text.app
// ซึ่ง linker วางไว้หลังโค้ด core ทั้งหมด  และปิด sibling-call (j) ภายใน sketch กันปัญหาแบบเดียวกัน
#define APPFN __attribute__((section(".irom0.text.app")))
#pragma GCC optimize("no-optimize-sibling-calls")

// ======================= ค่าเริ่มต้น =======================
const char* WIFI_SSID    = "YOUR_WIFI";
const char* WIFI_PASS    = "YOUR_PASSWORD";
const char* SERVER_URL   = "http://192.168.1.50:5000/api/ingest";
const char* INGEST_TOKEN = "";
const char* DEVICE_NAME  = "rs485-1";
// ==========================================================

const char* FW_VERSION  = "2.9.0";
const char* CONFIG_FILE = "/config.txt";

#define BTN_PIN  0          // ปุ่ม FLASH บน NodeMCU
#define MAX_REGS 60

struct Config {
  String ssid, pass, server, token, device, webPass;
  uint8_t  slave    = 1;
  uint32_t baud     = 4800;
  uint8_t  func     = 3;
  uint16_t start    = 500;   // ComWinTop CWT-UWD: 0x1F4
  uint16_t count    = 16;
  uint32_t interval = 10;   // วินาที
  int8_t   rxPin    = 14;   // GPIO ที่รับข้อมูลจากโมดูล (XY-485 RXD / MAX485 RO)  ค่าเริ่ม D5
  int8_t   txPin    = 12;   // GPIO ที่ส่งข้อมูลไปโมดูล (XY-485 TXD / MAX485 DI)  ค่าเริ่ม D6
  int8_t   dePin    = -1;   // MAX485 DE (-1 = ไม่ใช้ เช่น XY-485 ที่สลับทิศเอง)
  int8_t   rePin    = -1;   // MAX485 RE ถ้าแยกขาจาก DE (-1 = ไม่ใช้ / ต่อรวมกับ DE)
  uint8_t  retries  = 2;    // อ่านซ้ำเมื่อพลาด (ครั้ง)
  uint16_t qEvery   = 60;   // คิวออฟไลน์: เก็บ 1 ค่าทุกกี่วินาที (0 = ปิดคิว)
  uint16_t wdNet    = 60;   // watchdog: ส่งไม่สำเร็จนานกี่นาทีแล้วรีบูต (0 = ปิด)
  uint8_t  autoUpd  = 1;    // 1 = เช็ค/อัปเดต firmware จาก server อัตโนมัติ
  String   mqHost, mqUser, mqPass, mqPrefix = "ecowitt";   // MQTT broker (mqHost ว่าง = ปิด MQTT)
  uint16_t mqPort   = 1883;
  uint8_t  via      = 0;    // ส่งข้อมูลทาง 0 = HTTP (/api/ingest), 1 = MQTT (<prefix>/<device>/raw)
} cfg;

// ขาที่เลือกได้ (GPIO16/D0 ใช้เป็น RX ไม่ได้เพราะไม่มี interrupt)
const int8_t PIN_GPIO[]  = { 5, 4, 2, 14, 12, 13, 15, 16 };
const char*  PIN_NAME[]  = { "D1", "D2", "D4", "D5", "D6", "D7", "D8", "D0" };
const uint8_t PIN_N = sizeof(PIN_GPIO) / sizeof(PIN_GPIO[0]);
String pinName(int8_t g) {
  if (g < 0) return "-";
  for (uint8_t i = 0; i < PIN_N; i++) if (PIN_GPIO[i] == g) return String(PIN_NAME[i]) + " (GPIO" + String(g) + ")";
  return "GPIO" + String(g);
}
bool pinAllowed(int8_t g, bool forRx) {
  if (forRx && g == 16) return false;
  for (uint8_t i = 0; i < PIN_N; i++) if (PIN_GPIO[i] == g) return true;
  return false;
}

SoftwareSerial rs;
ESP8266WebServer server(80);
ESP8266HTTPUpdateServer updater;
DNSServer dns;

bool     portalMode = false;
uint32_t portalSince = 0;
uint32_t lastRun = 0;
uint32_t btnSince = 0;
String   cmdBuf;

// สถานะล่าสุด
uint16_t lastRegs[MAX_REGS];
int      lastN = 0;
String   lastErr = "";
int      lastPost = 0;
uint32_t lastReadAt = 0, readOk = 0, readFail = 0, postOk = 0, postFail = 0;


// ============================================================ LOG (ตรวจสอบ/แก้ปัญหา)
// RAM: เก็บ LOG_N รายการล่าสุด (หายเมื่อรีบูต)
// Flash (/log.txt): เก็บเฉพาะเหตุการณ์สำคัญ (บูต, WiFi, OTA, config, สรุป Modbus ทุก 10 นาที)
//   หมุนไฟล์เมื่อเกิน LOG_FILE_MAX -> /log.1.txt  (จำกัดการเขียน flash ไม่ให้สึกเร็ว)
enum { L_DEBUG, L_INFO, L_WARN, L_ERROR };
const char* LVL_NAME[] = { "DEBUG", "INFO", "WARN", "ERROR" };
#define LOG_N 60
#define LOG_FILE "/log.txt"
#define LOG_FILE_OLD "/log.1.txt"
#define LOG_FILE_MAX 24000
struct LogEntry { uint32_t epoch; uint32_t up; uint8_t lvl; char cat[5]; char msg[66]; };
LogEntry logBuf[LOG_N];
uint16_t logHead = 0, logCount = 0;
uint32_t logSeq = 0;

bool timeValid() { return time(nullptr) > 1700000000; }

String fmtTime(uint32_t epoch, uint32_t up) {
  if (epoch) {
    time_t t = epoch; struct tm tm; localtime_r(&t, &tm);
    char b[24]; strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &tm);
    return String(b);
  }
  return "+" + String(up) + "s";
}

void logFileWrite(const String& line) {
  File f = LittleFS.open(LOG_FILE, "a");
  if (!f) return;
  f.println(line);
  size_t sz = f.size();
  f.close();
  if (sz > LOG_FILE_MAX) { LittleFS.remove(LOG_FILE_OLD); LittleFS.rename(LOG_FILE, LOG_FILE_OLD); }
}

void logf(uint8_t lvl, const char* cat, bool persist, const char* fmt, ...) {
  LogEntry& e = logBuf[logHead];
  e.epoch = timeValid() ? (uint32_t)time(nullptr) : 0;
  e.up = millis() / 1000;
  e.lvl = lvl;
  strncpy(e.cat, cat, sizeof e.cat - 1); e.cat[sizeof e.cat - 1] = 0;
  va_list ap; va_start(ap, fmt); vsnprintf(e.msg, sizeof e.msg, fmt, ap); va_end(ap);
  logHead = (logHead + 1) % LOG_N;
  if (logCount < LOG_N) logCount++;
  logSeq++;
  String line = fmtTime(e.epoch, e.up) + " " + LVL_NAME[lvl] + " [" + e.cat + "] " + e.msg;
  Serial.println(line);
  if (persist) logFileWrite(line);
}
#define LOGI(cat, ...) logf(L_INFO,  cat, false, __VA_ARGS__)
#define LOGW(cat, ...) logf(L_WARN,  cat, false, __VA_ARGS__)
#define LOGE(cat, ...) logf(L_ERROR, cat, false, __VA_ARGS__)
#define LOGP(lvl, cat, ...) logf(lvl, cat, true, __VA_ARGS__)   // เขียนลง flash ด้วย

// สถิติสำหรับวิเคราะห์ปัญหา
struct {
  uint32_t errTimeout = 0, errShort = 0, errCrc = 0, errHead = 0, errLen = 0, errExc = 0;
  uint32_t retryOk = 0, consecFail = 0, maxConsecFail = 0;
  uint32_t lastMs = 0, minMs = 0xFFFFFFFF, maxMs = 0, sumMs = 0, nMs = 0;
  uint32_t wifiDrops = 0, postTimeouts = 0;
  // ช่วง 10 นาที (สรุปลง flash)
  uint32_t winOk = 0, winFail = 0, winStart = 0;
} st;
// ข้อมูลดิบของการอ่านล่าสุด (ช่วยดูว่าเพี้ยนแบบไหน)
uint8_t  mbRaw[16]; uint8_t mbRawN = 0; uint16_t mbRawTotal = 0;
String resetReason;
WiFiEventHandler wifiGotIp, wifiDisc;
volatile int16_t pendDiscReason = -1;   // ตั้งใน callback ของ WiFi แล้วไป log ใน loop() (ห้ามเขียน flash ใน callback)
volatile bool    pendGotIp = false;

String hexBytes(const uint8_t* b, uint8_t n) {
  String o; char h[4];
  for (uint8_t i = 0; i < n; i++) { snprintf(h, sizeof h, "%02X ", b[i]); o += h; }
  o.trim();
  return o;
}

// ============================================================ Config storage
bool saveConfig();
void setDefaults() {
  cfg.ssid    = strcmp(WIFI_SSID, "YOUR_WIFI") == 0 ? "" : WIFI_SSID;
  cfg.pass    = strcmp(WIFI_PASS, "YOUR_PASSWORD") == 0 ? "" : WIFI_PASS;
  cfg.server  = SERVER_URL;
  cfg.token   = INGEST_TOKEN;
  cfg.device  = DEVICE_NAME;
  cfg.webPass = "";
}

APPFN void loadConfig() {
  setDefaults();
  File f = LittleFS.open(CONFIG_FILE, "r");
  if (!f) {
    // บูตครั้งแรก: บันทึกค่าเริ่มต้น (ที่ flash_esp8266.bat ใส่ให้) ลง flash ทันที
    // ทำให้ firmware ที่อัปผ่าน OTA ภายหลังไม่ต้องมีรหัส WiFi ในโค้ด
    Serial.println("config: first boot -> save defaults");
    if (cfg.ssid.length()) saveConfig();
    return;
  }
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.replace("\r", "");
    int eq = line.indexOf('=');
    if (eq < 1) continue;
    String k = line.substring(0, eq), v = line.substring(eq + 1);
    if      (k == "ssid")     cfg.ssid = v;
    else if (k == "pass")     cfg.pass = v;
    else if (k == "server")   cfg.server = v;
    else if (k == "token")    cfg.token = v;
    else if (k == "device")   cfg.device = v;
    else if (k == "webpass")  cfg.webPass = v;
    else if (k == "slave")    cfg.slave = v.toInt();
    else if (k == "baud")     cfg.baud = v.toInt();
    else if (k == "func")     cfg.func = v.toInt();
    else if (k == "start")    cfg.start = v.toInt();
    else if (k == "count")    cfg.count = constrain((int)v.toInt(), 1, MAX_REGS);
    else if (k == "interval") cfg.interval = max(2L, v.toInt());
    else if (k == "depin")    cfg.dePin = v.toInt();
    else if (k == "repin")    cfg.rePin = v.toInt();
    else if (k == "rxpin")    cfg.rxPin = v.toInt();
    else if (k == "txpin")    cfg.txPin = v.toInt();
    else if (k == "retries")  cfg.retries = constrain((int)v.toInt(), 0, 5);
    else if (k == "qevery")   cfg.qEvery = constrain((int)v.toInt(), 0, 3600);
    else if (k == "wdnet")    cfg.wdNet = constrain((int)v.toInt(), 0, 1440);
    else if (k == "autoupd")  cfg.autoUpd = v.toInt() ? 1 : 0;
    else if (k == "mqhost")   cfg.mqHost = v;
    else if (k == "mqport")   cfg.mqPort = constrain((int)v.toInt(), 1, 65535);
    else if (k == "mquser")   cfg.mqUser = v;
    else if (k == "mqpass")   cfg.mqPass = v;
    else if (k == "mqprefix") cfg.mqPrefix = v.length() ? v : String("ecowitt");
    else if (k == "via")      cfg.via = v.toInt() ? 1 : 0;
  }
  f.close();
  Serial.println("config: loaded from flash");
}

bool saveConfig() {
  File f = LittleFS.open(CONFIG_FILE, "w");
  if (!f) return false;
  f.printf("ssid=%s\npass=%s\nserver=%s\ntoken=%s\ndevice=%s\nwebpass=%s\n",
           cfg.ssid.c_str(), cfg.pass.c_str(), cfg.server.c_str(), cfg.token.c_str(),
           cfg.device.c_str(), cfg.webPass.c_str());
  f.printf("slave=%u\nbaud=%u\nfunc=%u\nstart=%u\ncount=%u\ninterval=%u\n",
           cfg.slave, cfg.baud, cfg.func, cfg.start, cfg.count, cfg.interval);
  f.printf("rxpin=%d\ntxpin=%d\ndepin=%d\nrepin=%d\nretries=%u\n", cfg.rxPin, cfg.txPin, cfg.dePin, cfg.rePin, cfg.retries);
  f.printf("qevery=%u\nwdnet=%u\nautoupd=%u\n", cfg.qEvery, cfg.wdNet, cfg.autoUpd);
  f.printf("mqhost=%s\nmqport=%u\nmquser=%s\nmqpass=%s\nmqprefix=%s\nvia=%u\n", cfg.mqHost.c_str(), cfg.mqPort,
           cfg.mqUser.c_str(), cfg.mqPass.c_str(), cfg.mqPrefix.c_str(), cfg.via);
  f.close();
  return true;
}

// ============================================================ Modbus RTU
uint16_t crc16(const uint8_t* d, size_t n) {
  uint16_t c = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (uint8_t b = 0; b < 8; b++) c = (c & 1) ? (c >> 1) ^ 0xA001 : (c >> 1);
  }
  return c;
}

#define MB_TIMEOUT   -1
#define MB_SHORT     -2
#define MB_BADHEAD   -3
#define MB_BADLEN    -4
#define MB_BADCRC    -5
#define MB_EXCEPTION -100

String mbErr(int e) {
  switch (e) {
    case MB_TIMEOUT: return "timeout (no response)";
    case MB_SHORT:   return "short response";
    case MB_BADHEAD: return "wrong slave/function in response";
    case MB_BADLEN:  return "wrong byte count";
    case MB_BADCRC:  return "CRC error";
  }
  if (e <= MB_EXCEPTION) return "modbus exception " + String(MB_EXCEPTION - e);
  return "unknown";
}

// ส่ง frame ออก RS485: ถ้าใช้ MAX485 ยกขา DE/RE ขึ้นระหว่างส่ง แล้วลดลงเพื่อกลับไปรับ
void applyDePin() {   // DE=LOW (ปิดตัวส่ง) RE=LOW (เปิดตัวรับ) = โหมดรับ
  if (cfg.dePin >= 0) { pinMode(cfg.dePin, OUTPUT); digitalWrite(cfg.dePin, LOW); }
  if (cfg.rePin >= 0) { pinMode(cfg.rePin, OUTPUT); digitalWrite(cfg.rePin, LOW); }
}
void txMode(bool on) {
  if (cfg.dePin >= 0) digitalWrite(cfg.dePin, on ? HIGH : LOW);
  if (cfg.rePin >= 0) digitalWrite(cfg.rePin, on ? HIGH : LOW);
}
void rsBegin() {
  rs.end();
  rs.begin(cfg.baud, SWSERIAL_8N1, cfg.rxPin, cfg.txPin);
}
void rsSend(const uint8_t* d, size_t n) {
  bool dir = cfg.dePin >= 0 || cfg.rePin >= 0;
  if (dir) { txMode(true); delayMicroseconds(50); }
  rs.write(d, n);
  rs.flush();                       // SoftwareSerial ส่งแบบบล็อก: กลับมาเมื่อส่งบิตสุดท้ายแล้ว
  if (dir) { delayMicroseconds(100); txMode(false); }
}

int mbRead(uint8_t slave, uint8_t func, uint16_t start, uint16_t count, uint16_t* out, uint32_t timeoutMs = 400) {
  if (count == 0 || count > MAX_REGS) return MB_BADLEN;
  uint8_t req[8] = { slave, func, (uint8_t)(start >> 8), (uint8_t)start,
                     (uint8_t)(count >> 8), (uint8_t)count, 0, 0 };
  uint16_t c = crc16(req, 6);
  req[6] = c & 0xFF;
  req[7] = c >> 8;

  while (rs.available()) rs.read();
  rsSend(req, 8);

  const size_t expect = 5 + count * 2;
  uint8_t buf[5 + MAX_REGS * 2];
  size_t n = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs && n < expect) {
    if (rs.available()) {
      buf[n++] = rs.read();
      if (n == 5 && (buf[1] & 0x80)) break;
    } else {
      yield();
    }
  }
  mbRawTotal = n;
  mbRawN = min<size_t>(n, sizeof(mbRaw));
  memcpy(mbRaw, buf, mbRawN);
  if (n == 0) return MB_TIMEOUT;
  if (n >= 5 && buf[0] == slave && buf[1] == (func | 0x80)) {
    if (crc16(buf, 3) != (uint16_t)(buf[3] | (buf[4] << 8))) return MB_BADCRC;
    return MB_EXCEPTION - buf[2];
  }
  if (n < expect) return MB_SHORT;
  if (buf[0] != slave || buf[1] != func) return MB_BADHEAD;
  if (buf[2] != count * 2) return MB_BADLEN;
  if (crc16(buf, expect - 2) != (uint16_t)(buf[expect - 2] | (buf[expect - 1] << 8))) return MB_BADCRC;
  for (uint16_t i = 0; i < count; i++) out[i] = (buf[3 + i * 2] << 8) | buf[4 + i * 2];
  return count;
}

// func 06: เขียน register เดียว เซ็นเซอร์ตอบกลับเหมือนคำขอ (echo) -> คืน 1 = สำเร็จ หรือรหัส error
int mbWriteSingle(uint8_t slave, uint16_t reg, uint16_t val, uint32_t timeoutMs = 600) {
  uint8_t req[8] = { slave, 6, (uint8_t)(reg >> 8), (uint8_t)reg, (uint8_t)(val >> 8), (uint8_t)val, 0, 0 };
  uint16_t c = crc16(req, 6);
  req[6] = c & 0xFF; req[7] = c >> 8;
  while (rs.available()) rs.read();
  rsSend(req, 8);
  uint8_t buf[8]; size_t n = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs && n < 8) {
    if (rs.available()) { buf[n++] = rs.read(); if (n == 5 && (buf[1] & 0x80)) break; }
    else yield();
  }
  mbRawTotal = n; mbRawN = min<size_t>(n, sizeof(mbRaw)); memcpy(mbRaw, buf, mbRawN);
  if (n == 0) return MB_TIMEOUT;
  if (n >= 5 && (buf[1] & 0x80)) return MB_EXCEPTION - buf[2];
  if (n < 8) return MB_SHORT;
  if (crc16(buf, 6) != (uint16_t)(buf[6] | (buf[7] << 8))) return MB_BADCRC;
  if (memcmp(buf, req, 6) != 0) return MB_BADHEAD;
  return 1;
}
// ส่ง frame ดิบ (เติม CRC ให้) แล้วรับคำตอบไว้ใน out -> คืนจำนวนไบต์ที่ได้
int mbRaw_(const uint8_t* d, size_t n, uint8_t* out, size_t outMax, uint32_t timeoutMs = 800) {
  uint8_t req[32];
  if (n > sizeof(req) - 2) return 0;
  memcpy(req, d, n);
  uint16_t c = crc16(req, n);
  req[n] = c & 0xFF; req[n + 1] = c >> 8;
  while (rs.available()) rs.read();
  rsSend(req, n + 2);
  size_t got = 0;
  uint32_t t0 = millis(), last = millis();
  while (millis() - t0 < timeoutMs && got < outMax) {
    if (rs.available()) { out[got++] = rs.read(); last = millis(); }
    else if (got && millis() - last > 30) break;    // เงียบ 30 ms = จบ frame
    else yield();
  }
  return got;
}

void setBaud(uint32_t b) { cfg.baud = b; rsBegin(); }
// เปลี่ยนความเร็วชั่วคราว (scan/sniff) โดยไม่แตะค่าที่ตั้งไว้ใน cfg
void rsSpeed(uint32_t b) { rs.end(); rs.begin(b, SWSERIAL_8N1, cfg.rxPin, cfg.txPin); }

// ============================================================ Read + POST
String jsonEsc(const String& s) {
  String o;
  for (char ch : s) { if (ch == '"' || ch == '\\') o += '\\'; o += ch; }
  return o;
}

// ---------------- offline queue: /queue.txt  บรรทัดละ "epoch,start,r1,r2,..."
#define QUEUE_FILE "/queue.txt"
#define QUEUE_MAX  65536          // ~700 รายการ (16 register) = ~12 ชม. ที่ qevery=60
uint32_t qCount = 0, qPos = 0, qLastAdd = 0, qDropped = 0, qSent = 0;
uint32_t lastPostOkAt = 0, wifiLostAt = 0;

void queueInit() {
  File f = LittleFS.open(QUEUE_FILE, "r");
  qCount = 0; qPos = 0;
  if (!f) return;
  while (f.available()) if (f.read() == '\n') qCount++;
  f.close();
  if (qCount) LOGP(L_INFO, "Q", "queue has %lu record(s) from before reboot", (unsigned long)qCount);
}

APPFN void queueAdd(uint32_t epoch, uint16_t start, const uint16_t* regs, int n) {
  if (!cfg.qEvery || !timeValid() || n <= 0) return;      // ไม่มีเวลาจริง = ระบุเวลาย้อนหลังไม่ได้ -> ไม่เก็บ
  if (qLastAdd && millis() - qLastAdd < cfg.qEvery * 1000UL) return;
  File f = LittleFS.open(QUEUE_FILE, "a");
  if (!f) return;
  if (f.size() > QUEUE_MAX) {
    f.close();
    if (!qDropped++) LOGP(L_WARN, "Q", "queue full (%u bytes) - new readings are not queued", QUEUE_MAX);
    return;
  }
  f.printf("%lu,%u", (unsigned long)epoch, start);
  for (int i = 0; i < n; i++) f.printf(",%u", regs[i]);
  f.print('\n');
  f.close();
  qLastAdd = millis();
  if (qCount++ == 0) LOGP(L_WARN, "Q", "server unreachable -> queueing readings to flash every %us", cfg.qEvery);
}

// ============================================================ MQTT 3.1.1 (QoS 0) แบบเขียนเอง ไม่ต้องลงไลบรารี
// MQTT-PROTO-BEGIN  (ส่วนนี้ไม่พึ่ง Arduino: ทดสอบบนคอมด้วย socket จริงกับ mosquitto ได้)
// W ต้องมี write(const uint8_t*, size_t)   R ต้องมี available(), read(), connected()
template <class W> void mqPutLen(W& w, uint32_t len) {      // Remaining Length (varint)
  uint8_t b[4]; uint8_t n = 0;
  do { uint8_t d = len % 128; len /= 128; if (len) d |= 0x80; b[n++] = d; } while (len && n < 4);
  w.write(b, n);
}
template <class W> void mqPutStr(W& w, const char* s, uint16_t n) {
  uint8_t h[2] = { (uint8_t)(n >> 8), (uint8_t)n };
  w.write(h, 2);
  if (n) w.write((const uint8_t*)s, n);
}
// CONNECT: clean session, keepalive (s), LWT ถ้ามี willTopic, user/pass ถ้ามี
template <class W> void mqConnect(W& w, const char* id, const char* user, const char* pass,
                                  const char* willTopic, const char* willMsg, uint16_t keepAlive) {
  uint16_t li = strlen(id), lu = user ? strlen(user) : 0, lp = pass ? strlen(pass) : 0;
  uint16_t lwt = willTopic ? strlen(willTopic) : 0, lwm = willMsg ? strlen(willMsg) : 0;
  uint8_t flags = 0x02;                                        // clean session
  if (lwt) flags |= 0x04 | 0x20;                               // will flag + will retain (QoS 0)
  if (lu) flags |= 0x80;
  if (lu && lp) flags |= 0x40;
  uint32_t len = 10 + 2 + li + (lwt ? 4 + lwt + lwm : 0) + (lu ? 2 + lu : 0) + ((lu && lp) ? 2 + lp : 0);
  uint8_t head = 0x10;
  w.write(&head, 1);
  mqPutLen(w, len);
  const uint8_t vh[10] = { 0, 4, 'M', 'Q', 'T', 'T', 4, flags, (uint8_t)(keepAlive >> 8), (uint8_t)keepAlive };
  w.write(vh, 10);
  mqPutStr(w, id, li);
  if (lwt) { mqPutStr(w, willTopic, lwt); mqPutStr(w, willMsg, lwm); }
  if (lu) mqPutStr(w, user, lu);
  if (lu && lp) mqPutStr(w, pass, lp);
}
template <class W> void mqPublish(W& w, const char* topic, const uint8_t* payload, size_t n, bool retain) {
  uint16_t lt = strlen(topic);
  uint8_t head = 0x30 | (retain ? 1 : 0);
  w.write(&head, 1);
  mqPutLen(w, 2 + lt + n);
  mqPutStr(w, topic, lt);
  if (n) w.write(payload, n);
}
template <class W> void mqSubscribe(W& w, uint16_t pid, const char* topic) {
  uint16_t lt = strlen(topic);
  uint8_t head = 0x82;
  w.write(&head, 1);
  mqPutLen(w, 2 + 2 + lt + 1);
  uint8_t id[2] = { (uint8_t)(pid >> 8), (uint8_t)pid };
  w.write(id, 2);
  mqPutStr(w, topic, lt);
  uint8_t qos = 0;
  w.write(&qos, 1);
}
template <class W> void mqPing(W& w) { const uint8_t p[2] = { 0xC0, 0 }; w.write(p, 2); }
template <class W> void mqDisconnect(W& w) { const uint8_t p[2] = { 0xE0, 0 }; w.write(p, 2); }

// อ่าน 1 packet: คืน type (byte แรก) และเก็บ body ไม่เกิน max ไบต์ไว้ใน buf (*n = ความยาวจริงของ body)
// คืน -1 ถ้ายังไม่มีข้อมูล, -2 ถ้าหมดเวลากลาง packet
template <class R> int mqRead(R& r, uint8_t* buf, size_t max, uint32_t* n, uint32_t (*ms)(), uint32_t timeoutMs) {
  if (!r.available()) return -1;
  int type = r.read();
  uint32_t len = 0, mul = 1, t0 = ms();
  for (int i = 0; i < 4; i++) {
    while (!r.available()) { if (ms() - t0 > timeoutMs || !r.connected()) return -2; }
    int b = r.read();
    len += (b & 0x7F) * mul; mul *= 128;
    if (!(b & 0x80)) break;
  }
  *n = len;
  for (uint32_t i = 0; i < len; i++) {
    while (!r.available()) { if (ms() - t0 > timeoutMs || !r.connected()) return -2; }
    int b = r.read();
    if (i < max) buf[i] = b;
  }
  return type;
}
// แยก topic / payload จาก body ของ PUBLISH QoS 0
bool mqParsePublish(const uint8_t* body, uint32_t n, uint8_t type, const uint8_t** topic, uint16_t* lt,
                    const uint8_t** payload, uint32_t* lp) {
  if (n < 2) return false;
  *lt = (body[0] << 8) | body[1];
  uint32_t off = 2 + *lt + (((type >> 1) & 3) ? 2 : 0);    // ข้าม packet id ถ้า QoS > 0
  if (off > n) return false;
  *topic = body + 2; *payload = body + off; *lp = n - off;
  return true;
}
// MQTT-PROTO-END

WiFiClient mqNet;
bool     mqUp = false;
uint32_t mqLastTry = 0, mqTryEvery = 5000, mqLastOut = 0, mqLastIn = 0, mqConnects = 0, mqPubOk = 0, mqPubFail = 0;
String   mqState = "off", mqPendingCmd;
uint8_t  mqIn[192];
uint32_t msNow() { return millis(); }
String mqTopic(const char* leaf) { return cfg.mqPrefix + "/" + cfg.device + "/" + leaf; }

// เขียนลง socket ทีละก้อน (ใช้กับ template ข้างบน)
struct MqOut {
  bool ok = true;
  void write(const uint8_t* d, size_t n) { if (ok && mqNet.write(d, n) != n) ok = false; }
};

void mqDrop(const char* why) {
  if (mqUp) LOGP(L_WARN, "MQTT", "disconnected: %s", why);
  mqUp = false;
  mqNet.stop();
  mqState = String("down: ") + why;
}

bool mqPublishStr(const String& topic, const String& payload, bool retain) {
  if (!mqUp) return false;
  MqOut o;
  mqPublish(o, topic.c_str(), (const uint8_t*)payload.c_str(), payload.length(), retain);
  if (!o.ok) { mqPubFail++; mqDrop("write failed"); return false; }
  mqPubOk++;
  mqLastOut = millis();
  return true;
}

void mqEvent(const String& cmd, bool ok, const String& msg) {
  mqPublishStr(mqTopic("event"), "{\"cmd\":\"" + jsonEsc(cmd) + "\",\"ok\":" + String(ok ? "true" : "false") +
               ",\"msg\":\"" + jsonEsc(msg) + "\",\"fw\":\"" + FW_VERSION + "\"}", false);
}

APPFN void mqTryConnect() {
  if (millis() - mqLastTry < mqTryEvery && mqLastTry) return;
  mqLastTry = millis();
  mqState = "connecting";
  mqNet.stop();
  mqNet.setTimeout(1500);
  if (!mqNet.connect(cfg.mqHost.c_str(), cfg.mqPort)) {
    mqState = "broker unreachable";
    mqTryEvery = min<uint32_t>(mqTryEvery * 2, 60000);       // ถอยห่าง 5 -> 10 -> ... -> 60 วินาที
    LOGW("MQTT", "connect %s:%u failed (retry in %lus)", cfg.mqHost.c_str(), cfg.mqPort, (unsigned long)mqTryEvery / 1000);
    return;
  }
  mqNet.setNoDelay(true);
  String id = cfg.device + "-" + String(ESP.getChipId(), HEX);
  String will = mqTopic("status");
  MqOut o;
  mqConnect(o, id.c_str(), cfg.mqUser.c_str(), cfg.mqPass.c_str(), will.c_str(), "offline", 60);
  uint32_t n = 0;
  int t = -1;
  uint32_t t0 = millis();
  while (t == -1 && millis() - t0 < 3000) { t = mqRead(mqNet, mqIn, sizeof mqIn, &n, msNow, 1000); if (t == -1) delay(10); }
  if (t != 0x20 || n < 2 || mqIn[1] != 0) {
    const char* rc[] = { "ok", "bad protocol", "id rejected", "server unavailable", "bad user/password", "not authorized" };
    int code = (t == 0x20 && n >= 2) ? mqIn[1] : -1;
    mqState = code > 0 && code < 6 ? String("refused: ") + rc[code] : String("no CONNACK");
    LOGP(L_ERROR, "MQTT", "broker %s:%u %s", cfg.mqHost.c_str(), cfg.mqPort, mqState.c_str());
    mqNet.stop();
    mqTryEvery = min<uint32_t>(mqTryEvery * 2, 60000);
    return;
  }
  mqUp = true;
  mqTryEvery = 5000;
  mqConnects++;
  mqLastIn = mqLastOut = millis();
  mqState = "connected";
  String cmdTopic = mqTopic("cmd");
  mqSubscribe(o, 1, cmdTopic.c_str());
  mqPublishStr(will, "online", true);
  LOGP(L_INFO, "MQTT", "connected %s:%u as %s, sub %s", cfg.mqHost.c_str(), cfg.mqPort, id.c_str(), cmdTopic.c_str());
}

// เรียกทุกรอบ loop(): ต่อ/ต่อใหม่, รับคำสั่ง, ping
APPFN void mqLoop() {
  if (!cfg.mqHost.length() || portalMode) { if (mqUp) mqDrop("disabled"); mqState = cfg.mqHost.length() ? mqState : String("off"); return; }
  if (WiFi.status() != WL_CONNECTED) { if (mqUp) mqDrop("WiFi down"); return; }
  if (!mqUp) { mqTryConnect(); return; }
  if (!mqNet.connected()) { mqDrop("connection closed"); return; }
  for (uint8_t k = 0; k < 4; k++) {                           // อ่านไม่เกิน 4 packet ต่อรอบ
    uint32_t n = 0;
    int t = mqRead(mqNet, mqIn, sizeof mqIn - 1, &n, msNow, 1000);
    if (t == -1) break;
    if (t == -2) { mqDrop("read timeout"); return; }
    mqLastIn = millis();
    if ((t & 0xF0) == 0x30) {
      const uint8_t *tp, *pl; uint16_t lt; uint32_t lp;
      if (n < sizeof mqIn && mqParsePublish(mqIn, n, t, &tp, &lt, &pl, &lp)) {
        String cmd; for (uint32_t i = 0; i < lp && i < 64; i++) cmd += (char)pl[i];
        cmd.trim();
        mqPendingCmd = cmd;                                    // ทำใน loop (ไม่ทำใน handler)
      }
    }
  }
  if (millis() - mqLastOut > 30000) { MqOut o; mqPing(o); mqLastOut = millis(); if (!o.ok) { mqDrop("ping failed"); return; } }
  if (millis() - mqLastIn > 95000) mqDrop("no reply from broker");
}

APPFN String buildBody(const uint16_t* regs, int n, uint16_t start, uint32_t epoch, const String& err) {
  String body;
  body.reserve(260 + n * 6);
  body += "{\"device\":\"" + jsonEsc(cfg.device) + "\"";
  body += ",\"slave\":" + String(cfg.slave) + ",\"func\":" + String(cfg.func);
  body += ",\"baud\":" + String(cfg.baud) + ",\"start\":" + String(start);
  body += ",\"regs\":[";
  for (int i = 0; i < n; i++) { if (i) body += ','; body += String(regs[i]); }
  body += "],\"rssi\":" + String(WiFi.RSSI()) + ",\"uptime\":" + String(millis() / 1000);
  body += ",\"ip\":\"" + WiFi.localIP().toString() + "\",\"fw\":\"" + FW_VERSION + "\"";
  if (epoch) body += ",\"ts\":" + String((unsigned long)epoch);
  body += ",\"queue\":" + String(qCount);
  body += ",\"diag\":{\"read_ok\":" + String(readOk) + ",\"read_fail\":" + String(readFail) +
          ",\"timeout\":" + String(st.errTimeout) + ",\"crc\":" + String(st.errCrc) + ",\"short\":" + String(st.errShort) +
          ",\"retry_ok\":" + String(st.retryOk) + ",\"heap\":" + String(ESP.getFreeHeap()) +
          ",\"reset\":\"" + jsonEsc(resetReason) + "\"}";
  body += ",\"error\":";
  body += err.length() ? "\"" + jsonEsc(err) + "\"" : String("null");
  body += '}';
  return body;
}

APPFN int httpPost(const String& body, bool quiet = false) {
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(5000);
  if (!http.begin(client, cfg.server)) { postFail++; LOGE("NET", "POST bad URL: %s", cfg.server.c_str()); return -101; }
  http.addHeader("Content-Type", "application/json");
  if (cfg.token.length()) http.addHeader("X-Token", cfg.token);
  uint32_t t0 = millis();
  int code = http.POST(body);
  uint32_t dt = millis() - t0;
  if (code >= 200 && code < 300) {
    postOk++;
    lastPostOkAt = millis();
    if (dt > 2000) LOGW("NET", "POST ok but slow: %lu ms", (unsigned long)dt);
  } else {
    postFail++;
    if (code == HTTPC_ERROR_READ_TIMEOUT || code == HTTPC_ERROR_CONNECTION_FAILED) st.postTimeouts++;
    if (!quiet) LOGE("NET", "POST fail %d (%s) %lu ms -> %s", code,
                     code > 0 ? "HTTP" : http.errorToString(code).c_str(), (unsigned long)dt, cfg.server.c_str());
  }
  http.end();
  return code;
}

// ส่งข้อมูลตามช่องทางที่ตั้ง: HTTP (คืนรหัส HTTP) หรือ MQTT (สำเร็จ = 200, ไม่ได้ต่อ broker = -200)
APPFN int sendBody(const String& body, bool quiet = false) {
  if (cfg.via == 1) {
    if (mqPublishStr(mqTopic("raw"), body, false)) { postOk++; lastPostOkAt = millis(); return 200; }
    postFail++;
    if (!quiet) LOGE("NET", "MQTT publish failed (%s)", mqState.c_str());
    return -200;
  }
  return httpPost(body, quiet);
}

APPFN void postData() {
  if (portalMode || WiFi.status() != WL_CONNECTED) {
    lastPost = -100; LOGW("NET", "POST skipped: WiFi not connected");
    if (lastN) queueAdd(time(nullptr), cfg.start, lastRegs, lastN);
    return;
  }
  lastPost = sendBody(buildBody(lastRegs, lastN, cfg.start, 0, lastErr));
  if ((lastPost < 200 || lastPost >= 300) && lastN) queueAdd(time(nullptr), cfg.start, lastRegs, lastN);
}

// ส่งคิวย้อนหลังทีละไม่เกิน 5 รายการต่อรอบ (ไม่บล็อก loop นาน)
APPFN void queueDrain() {
  if (!qCount || portalMode || WiFi.status() != WL_CONNECTED) return;
  if (lastPost < 200 || lastPost >= 300) return;                 // ส่งค่าปัจจุบันยังไม่ผ่าน -> ยังไม่ส่งคิว
  File f = LittleFS.open(QUEUE_FILE, "r");
  if (!f) { qCount = 0; qPos = 0; return; }
  f.seek(qPos, SeekSet);
  uint16_t regs[MAX_REGS];
  for (uint8_t k = 0; k < 5 && f.available(); k++) {
    String line = f.readStringUntil('\n');
    uint32_t next = f.position();
    int n = -2; uint32_t epoch = 0; uint16_t start = 0;
    int from = 0;
    while (from <= (int)line.length()) {
      int comma = line.indexOf(',', from);
      if (comma < 0) comma = line.length();
      long v = line.substring(from, comma).toInt();
      if (n == -2) epoch = v; else if (n == -1) start = v; else if (n < MAX_REGS) regs[n] = v;
      n++;
      from = comma + 1;
    }
    if (epoch > 1700000000UL && n > 0) {
      int code = sendBody(buildBody(regs, n, start, epoch, ""), true);
      if (code < 200 || code >= 300) { f.close(); return; }          // ล่มอีก -> ไว้รอบหน้า
      qSent++;
    }
    qPos = next;
    if (qCount) qCount--;
    yield();
  }
  bool done = !f.available();
  f.close();
  if (done) {
    LittleFS.remove(QUEUE_FILE);
    LOGP(L_INFO, "Q", "queue flushed: %lu record(s) sent", (unsigned long)qSent);
    qCount = 0; qPos = 0; qSent = 0; qDropped = 0; qLastAdd = 0;
  }
}

// ---------------- watchdog
APPFN void watchdog() {
  // Modbus อ่านพลาดติดกัน 20 / 60 / 180 / 540 ... ครั้ง -> เริ่ม SoftwareSerial + ขา DE/RE ใหม่
  static uint32_t nextReinit = 20;
  if (!st.consecFail) nextReinit = 20;
  else if (st.consecFail >= nextReinit) {
    LOGP(L_WARN, "WD", "%lu failed reads -> re-init RS485 serial", (unsigned long)st.consecFail);
    rsBegin(); applyDePin();
    nextReinit *= 3;
  }
  if (portalMode) return;
  // WiFi หลุดนานเกิน 10 นาที -> รีบูต (บางครั้ง stack WiFi ค้าง)
  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiLostAt) wifiLostAt = millis();
    else if (millis() - wifiLostAt > 600000UL) {
      LOGP(L_ERROR, "WD", "WiFi lost > 10 min -> reboot");
      delay(200); ESP.restart();
    }
  } else wifiLostAt = 0;
  // ส่งไม่สำเร็จนานเกิน wdnet นาที (WiFi ต่ออยู่) -> รีบูต (ข้อมูลอยู่ในคิว flash ไม่หาย)
  if (cfg.wdNet && millis() > cfg.wdNet * 60000UL) {
    uint32_t since = lastPostOkAt ? millis() - lastPostOkAt : millis();
    if (since > cfg.wdNet * 60000UL) {
      LOGP(L_ERROR, "WD", "no successful POST for %u min -> reboot", cfg.wdNet);
      delay(200); ESP.restart();
    }
  }
}

// ---------------- auto firmware update: <server>/firmware/manifest.json
String fwCheckMsg = "";
uint32_t fwLastCheck = 0;
String serverBase() {
  int p = cfg.server.indexOf("://");
  int slash = cfg.server.indexOf('/', p < 0 ? 0 : p + 3);
  return slash < 0 ? cfg.server : cfg.server.substring(0, slash);
}
bool versionNewer(const String& a, const String& b) {   // a > b ?
  int ia = 0, ib = 0;
  for (int k = 0; k < 4; k++) {
    long va = a.substring(ia).toInt(), vb = b.substring(ib).toInt();
    if (va != vb) return va > vb;
    int na = a.indexOf('.', ia), nb = b.indexOf('.', ib);
    if (na < 0 && nb < 0) return false;
    ia = na < 0 ? a.length() : na + 1;
    ib = nb < 0 ? b.length() : nb + 1;
  }
  return false;
}
String jsonField(const String& j, const char* key) {
  String k = String("\"") + key + "\"";
  int i = j.indexOf(k);
  if (i < 0) return "";
  i = j.indexOf(':', i);
  int q1 = j.indexOf('"', i);
  int nul = j.indexOf("null", i);
  if (q1 < 0 || (nul >= 0 && nul < q1)) return "";
  int q2 = j.indexOf('"', q1 + 1);
  return q2 < 0 ? "" : j.substring(q1 + 1, q2);
}
APPFN void checkFirmware(bool force) {
  if (portalMode || WiFi.status() != WL_CONNECTED) return;
  if (!force && (!cfg.autoUpd || (fwLastCheck && millis() - fwLastCheck < 6UL * 3600000UL) || millis() < 120000UL)) return;
  fwLastCheck = millis();
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(5000);
  String url = serverBase() + "/firmware/manifest.json";
  if (!http.begin(client, url)) { fwCheckMsg = "bad URL"; return; }
  int code = http.GET();
  String body = code == 200 ? http.getString() : "";
  http.end();
  if (code != 200) { fwCheckMsg = "manifest HTTP " + String(code); LOGW("UPD", "%s", fwCheckMsg.c_str()); return; }
  String ver = jsonField(body, "version"), path = jsonField(body, "url");
  if (!ver.length() || !path.length()) { fwCheckMsg = "no firmware on server"; return; }
  if (!versionNewer(ver, FW_VERSION)) { fwCheckMsg = "up to date (" + ver + ")"; LOGI("UPD", "%s", fwCheckMsg.c_str()); return; }
  LOGP(L_INFO, "UPD", "updating %s -> %s from server", FW_VERSION, ver.c_str());
  ESPhttpUpdate.rebootOnUpdate(true);
  ESPhttpUpdate.setLedPin(LED_BUILTIN, LOW);
  t_httpUpdate_return r = ESPhttpUpdate.update(client, serverBase() + path, FW_VERSION);
  if (r == HTTP_UPDATE_FAILED) {
    fwCheckMsg = "update failed: " + ESPhttpUpdate.getLastErrorString();
    LOGP(L_ERROR, "UPD", "%s", fwCheckMsg.c_str());
  } else if (r == HTTP_UPDATE_NO_UPDATES) fwCheckMsg = "no update";
}

void countErr(int r) {
  if (r == MB_TIMEOUT) st.errTimeout++;
  else if (r == MB_SHORT) st.errShort++;
  else if (r == MB_BADCRC) st.errCrc++;
  else if (r == MB_BADHEAD) st.errHead++;
  else if (r == MB_BADLEN) st.errLen++;
  else if (r <= MB_EXCEPTION) st.errExc++;
}

APPFN void readAndSend() {
  int r = 0;
  uint8_t attempt = 0;
  uint32_t t0 = 0, dt = 0;
  for (; attempt <= cfg.retries; attempt++) {
    if (attempt) delay(60);                 // เว้นช่วงก่อนลองใหม่ (เซ็นเซอร์บางรุ่นต้องพักระหว่าง frame)
    t0 = millis();
    r = mbRead(cfg.slave, cfg.func, cfg.start, cfg.count, lastRegs);
    dt = millis() - t0;
    if (r > 0) break;
    countErr(r);
    LOGW("MB", "try %u/%u: %s (%u/%u bytes, %lu ms) %s", attempt + 1, cfg.retries + 1, mbErr(r).c_str(),
         mbRawTotal, 5 + cfg.count * 2, (unsigned long)dt, mbRawN ? hexBytes(mbRaw, min<uint8_t>(mbRawN, 10)).c_str() : "");
    yield();
  }
  lastReadAt = millis();
  if (r > 0) {
    lastN = r; lastErr = ""; readOk++; st.winOk++;
    st.lastMs = dt; st.sumMs += dt; st.nMs++;
    if (dt < st.minMs) st.minMs = dt;
    if (dt > st.maxMs) st.maxMs = dt;
    if (attempt > 0) st.retryOk++;
    if (st.consecFail) { LOGI("MB", "recovered after %lu failed reads", (unsigned long)st.consecFail); st.consecFail = 0; }
    Serial.printf("read %d regs @%u (%lu ms):", r, cfg.start, (unsigned long)dt);
    for (int i = 0; i < r; i++) Serial.printf(" %u", lastRegs[i]);
    Serial.println();
  } else {
    lastN = 0; lastErr = mbErr(r); readFail++; st.winFail++;
    st.consecFail++;
    if (st.consecFail > st.maxConsecFail) st.maxConsecFail = st.consecFail;
    LOGE("MB", "read FAILED after %u tries: %s (fail streak %lu)", cfg.retries + 1, lastErr.c_str(), (unsigned long)st.consecFail);
    if (st.consecFail == 30) LOGP(L_ERROR, "MB", "30 reads failed in a row - check wiring/power/A-B");
  }
  postData();
}

// สรุปทุก 10 นาที: บันทึกลง flash + เช็ค heap
// คำสั่งที่มาทาง MQTT <prefix>/<device>/cmd (เก็บไว้ใน mqPendingCmd แล้วมาทำตรงนี้ใน loop)
APPFN void mqRunCmd() {
  if (!mqPendingCmd.length()) return;
  String c = mqPendingCmd; mqPendingCmd = "";
  LOGP(L_INFO, "MQTT", "command: %s", c.c_str());
  if (c == "read") { readAndSend(); lastRun = millis(); mqEvent(c, lastErr.length() == 0, lastErr.length() ? lastErr : String("read ") + String(lastN) + " regs"); }
  else if (c == "reboot") { mqEvent(c, true, "rebooting"); delay(300); ESP.restart(); }
  else if (c == "fwcheck") { mqEvent(c, true, "checking " + serverBase() + "/firmware/manifest.json"); checkFirmware(true); mqEvent(c, true, fwCheckMsg); }
  else if (c == "info") {
    mqEvent(c, true, "fw " + String(FW_VERSION) + " ip " + WiFi.localIP().toString() + " rssi " + String(WiFi.RSSI()) +
            " heap " + String(ESP.getFreeHeap()) + " read " + String(readOk) + "/" + String(readOk + readFail) +
            " queue " + String(qCount) + " up " + String(millis() / 1000) + "s");
  }
  else if (c.startsWith("interval ")) {
    long v = c.substring(9).toInt();
    if (v >= 2 && v <= 3600) { cfg.interval = v; saveConfig(); mqEvent(c, true, "interval = " + String(v) + " s"); }
    else mqEvent(c, false, "interval must be 2-3600");
  }
  else mqEvent(c, false, "unknown command (read | reboot | fwcheck | info | interval <n>)");
}

APPFN void periodicSummary() {
  if (millis() - st.winStart < 600000UL) return;
  st.winStart = millis();
  uint32_t tot = st.winOk + st.winFail;
  logf(st.winFail ? L_WARN : L_INFO, "SUM", true,
       "10min: read %lu/%lu ok (%lu%%) | to=%lu crc=%lu short=%lu | heap=%u frag=%u%% rssi=%d",
       (unsigned long)st.winOk, (unsigned long)tot, (unsigned long)(tot ? st.winOk * 100 / tot : 0),
       (unsigned long)st.errTimeout, (unsigned long)st.errCrc, (unsigned long)st.errShort,
       ESP.getFreeHeap(), ESP.getHeapFragmentation(), WiFi.RSSI());
  if (ESP.getFreeHeap() < 8000) LOGP(L_WARN, "SYS", "low heap: %u bytes", ESP.getFreeHeap());
  st.winOk = st.winFail = 0;
}

// ============================================================ Tools (Serial + web)
const uint32_t SNIFF_BAUDS[] = { 4800, 9600, 2400, 19200, 1200, 38400, 57600, 115200 };
const uint8_t  SNIFF_NB = sizeof(SNIFF_BAUDS) / sizeof(SNIFF_BAUDS[0]);
const uint16_t SNIFF_PHASE_MS[] = { 2500, 600, 600 };
#define SNIFF_KEEP 48
struct {
  bool running = false;
  uint8_t bi = 0, phase = 0;
  uint32_t phaseStart = 0, savedBaud = 0;
  uint8_t buf[SNIFF_KEEP];
  uint16_t n = 0, total = 0;
  uint16_t passiveBytes = 0, activeBytes = 0;
  String log, hint;
} sn;

// ---- scan แบบไม่บล็อก: ทำทีละ 1 probe ต่อรอบ loop() เว็บยังตอบได้ระหว่าง scan
const uint32_t SCAN_BAUDS[] = { 4800, 9600, 2400, 19200, 1200, 38400 };
const uint8_t  SCAN_NB = sizeof(SCAN_BAUDS) / sizeof(SCAN_BAUDS[0]);
const uint8_t  SCAN_MAX_ADDR = 16;
// แต่ละ address ลอง 4 แบบ: บางเซ็นเซอร์ (เช่น ComWinTop CWT-UWD) ไม่ตอบเลยถ้าถาม register ที่ไม่มี
struct Probe { uint8_t func; uint16_t reg; };
const Probe SCAN_PROBES[] = { {3, 0}, {3, 500}, {3, 2000}, {4, 0} };
const uint8_t SCAN_NP = sizeof(SCAN_PROBES) / sizeof(SCAN_PROBES[0]);
struct {
  bool running = false;
  uint8_t bi = 0, addr = 1, func = 3, pi = 0;
  int found = 0;
  uint32_t savedBaud = 0;
  String log;
} sc;

void scanLog(const String& line) { sc.log += line + "\n"; Serial.println(line); }

APPFN void startScan() {
  if (sc.running || sn.running) return;
  sc.running = true; sc.bi = 0; sc.addr = 1; sc.pi = 0; sc.found = 0;
  sc.savedBaud = cfg.baud; sc.log = "";
  scanLog("scan: baud x address 1-" + String(SCAN_MAX_ADDR) + " x (f3 reg0, f3 reg500, f3 reg2000, f4 reg0) ~60 วินาที");
  LOGI("MB", "scan started");
  rsSpeed(SCAN_BAUDS[0]);
}

int scanProgress() {   // 0-100
  int total = SCAN_NB * SCAN_MAX_ADDR * SCAN_NP;
  int done = (sc.bi * SCAN_MAX_ADDR + (sc.addr - 1)) * SCAN_NP + sc.pi;
  return sc.running ? done * 100 / total : 100;
}

APPFN void scanStep() {
  if (!sc.running) return;
  uint16_t tmp[1];
  const Probe& pr = SCAN_PROBES[sc.pi];
  int r = mbRead(sc.addr, pr.func, pr.reg, 1, tmp, 150);
  if (r > 0 || r <= MB_EXCEPTION) {
    sc.found++;
    scanLog("FOUND addr=" + String(sc.addr) + " baud=" + String(SCAN_BAUDS[sc.bi]) + " func=" + String(pr.func) +
            " reg=" + String(pr.reg) + "  (" + (r > 0 ? "value " + String(tmp[0]) : mbErr(r)) + ")");
  }
  // ไปตัวถัดไป
  if (++sc.pi < SCAN_NP) return;
  sc.pi = 0;
  if (++sc.addr <= SCAN_MAX_ADDR) return;
  sc.addr = 1;
  if (++sc.bi < SCAN_NB) { rsSpeed(SCAN_BAUDS[sc.bi]); return; }
  // จบ
  rsSpeed(cfg.baud);
  sc.running = false;
  if (!sc.found) scanLog("ไม่พบอุปกรณ์ - เช็คไฟเลี้ยงเซ็นเซอร์, สลับ TXD/RXD (D5/D6), สลับ A/B");
  else scanLog("พบ " + String(sc.found) + " รายการ - ตั้งค่า addr/baud/func ตามที่เจอที่หน้าตั้งค่า");
}

// ---- ดักฟัง (sniff): ฟังข้อมูลดิบทุก baud แบบไม่บล็อก
//   phase 0 = ฟังเฉย ๆ 2.5 วินาที (เซ็นเซอร์ส่งเองไหม)
//   phase 1 = ส่ง Modbus addr 1 (func 3, reg 500) แล้วเก็บทุกไบต์ที่ตอบกลับ 0.6 วินาที
//   phase 2 = ส่ง addr 255 reg 2000 (0x7D0 ถาม Slave ID — address สากลของเซ็นเซอร์จีนหลายยี่ห้อ)

void sniffLog(const String& line) { sn.log += line + "\n"; Serial.println(line); }

void sendModbusReq(uint8_t slave, uint8_t func, uint16_t start, uint16_t count) {
  uint8_t req[8] = { slave, func, (uint8_t)(start >> 8), (uint8_t)start, (uint8_t)(count >> 8), (uint8_t)count, 0, 0 };
  uint16_t c = crc16(req, 6);
  req[6] = c & 0xFF; req[7] = c >> 8;
  rsSend(req, 8);
}

void sniffBeginPhase() {
  while (rs.available()) rs.read();
  sn.n = 0; sn.total = 0;
  sn.phaseStart = millis();
  if (sn.phase == 1) sendModbusReq(1, 3, 500, 1);      // reg 0x1F4
  if (sn.phase == 2) sendModbusReq(255, 3, 2000, 1);   // reg 0x7D0 = ถาม Slave ID (address สากล)
}

APPFN void startSniff() {
  if (sn.running || sc.running) return;
  sn.running = true; sn.bi = 0; sn.phase = 0;
  sn.savedBaud = cfg.baud; sn.log = ""; sn.hint = "";
  sn.passiveBytes = 0; sn.activeBytes = 0;
  sniffLog("sniff: ฟังข้อมูลดิบทุก baud (~30 วินาที)  P=ฟังเฉย ๆ  A1=ถาม addr 1 reg 500, A255=ถาม Slave ID ที่ addr 255 reg 2000");
  LOGI("MB", "sniff started");
  rsSpeed(SNIFF_BAUDS[0]);
  sniffBeginPhase();
}

int sniffProgress() {
  return sn.running ? (sn.bi * 3 + sn.phase) * 100 / (SNIFF_NB * 3) : 100;
}

APPFN void sniffStep() {
  if (!sn.running) return;
  while (rs.available()) {
    uint8_t b = rs.read();
    if (sn.n < SNIFF_KEEP) sn.buf[sn.n++] = b;
    sn.total++;
  }
  if (millis() - sn.phaseStart < SNIFF_PHASE_MS[sn.phase]) return;

  // จบ phase: บันทึกผล
  static const char* tag[] = { "P   ", "A1  ", "A255" };
  String line = String(SNIFF_BAUDS[sn.bi]) + " " + tag[sn.phase] + ": ";
  if (!sn.total) line += "-";
  else {
    line += String(sn.total) + " bytes |";
    char hx[4];
    for (uint16_t i = 0; i < sn.n; i++) { snprintf(hx, sizeof hx, " %02X", sn.buf[i]); line += hx; }
    if (sn.total > sn.n) line += " ...";
    int printable = 0;
    for (uint16_t i = 0; i < sn.n; i++) if (sn.buf[i] >= 32 && sn.buf[i] < 127) printable++;
    if (sn.n && printable * 10 >= sn.n * 8) {    // ส่วนใหญ่เป็นตัวอักษร -> โชว์เป็นข้อความ
      line += " | \"";
      for (uint16_t i = 0; i < sn.n; i++) line += (sn.buf[i] >= 32 && sn.buf[i] < 127) ? (char)sn.buf[i] : '.';
      line += "\"";
    }
    if (sn.phase == 0) sn.passiveBytes += sn.total; else sn.activeBytes += sn.total;
    // ตอบกลับเป็น Modbus ที่ถูกต้อง?
    if (sn.phase > 0 && sn.n >= 7 && (sn.buf[1] == 3 || sn.buf[1] == 0x83) &&
        crc16(sn.buf, sn.n - 2) == (uint16_t)(sn.buf[sn.n - 2] | (sn.buf[sn.n - 1] << 8))) {
      line += "  <-- Modbus OK! addr=" + String(sn.buf[0]);
      sn.hint = "เจอ Modbus ที่ addr " + String(sn.buf[0]) + " baud " + String(SNIFF_BAUDS[sn.bi]) +
                " -> ตั้งค่าที่หน้าตั้งค่าได้เลย";
    }
  }
  sniffLog(line);

  // ไป phase/baud ถัดไป
  if (++sn.phase < 3) { sniffBeginPhase(); return; }
  sn.phase = 0;
  if (++sn.bi < SNIFF_NB) { rsSpeed(SNIFF_BAUDS[sn.bi]); sniffBeginPhase(); return; }

  // สรุป
  rsSpeed(cfg.baud);
  sn.running = false;
  sniffLog("---- สรุป ----");
  if (sn.hint.length()) sniffLog(sn.hint);
  else if (!sn.passiveBytes && !sn.activeBytes) {
    sniffLog("ไม่มีข้อมูลเข้ามาเลยทุก baud -> ปัญหาที่สาย/ไฟ ไม่ใช่การตั้งค่า:");
    sniffLog(" 1) ระหว่าง sniff ไฟ TXD บน XY-485 ต้องกะพริบ (ช่วง A1/A255) ถ้าไม่กะพริบ: สลับสาย D5/D6");
    sniffLog(" 2) ถ้า TXD กะพริบ: สลับสาย A+/B-  แล้วเช็คไฟเลี้ยงเซ็นเซอร์ 12V และกราวด์ร่วม PSU->NodeMCU G");
    sniffLog(" 3) เช็คสีสายของเซ็นเซอร์กับฉลาก (บางยี่ห้อ เหลือง/น้ำเงิน อาจไม่ใช่ A/B)");
  } else if (sn.passiveBytes) {
    sniffLog("เซ็นเซอร์ส่งข้อมูลเองโดยไม่ต้องถาม (อาจไม่ใช่ Modbus) -> ส่งผลนี้ให้ Claude วิเคราะห์ protocol");
  } else {
    sniffLog("มีตอบกลับแต่ไม่ใช่ Modbus ที่ถูกต้อง -> baud ผิด หรือสาย A+/B- สลับ (ลองสลับแล้ว sniff ใหม่)");
  }
}

APPFN void dump(Print& out, uint16_t start, uint16_t count) {
  uint16_t buf[MAX_REGS];
  if (count > MAX_REGS) count = MAX_REGS;
  for (uint16_t s = start; s < start + count; s += 10) {
    uint16_t c = min<uint16_t>(10, start + count - s);
    int r = mbRead(cfg.slave, cfg.func, s, c, buf);
    for (uint16_t i = 0; i < c; i++) {
      int ok = r;
      uint16_t v = buf[i];
      if (r < 0) { ok = mbRead(cfg.slave, cfg.func, s + i, 1, &v); }
      if (ok > 0) out.printf("reg %5u (0x%04X) = %5u  int16=%6d\n", s + i, s + i, v, (int16_t)v);
      else        out.printf("reg %5u (0x%04X) : %s\n", s + i, s + i, mbErr(ok).c_str());
      yield();
    }
  }
}

APPFN void info(Print& out) {
  out.printf("fw=%s device=%s mode=%s ip=%s rssi=%d\n", FW_VERSION, cfg.device.c_str(),
             portalMode ? "SETUP-AP" : "STA",
             portalMode ? WiFi.softAPIP().toString().c_str() : WiFi.localIP().toString().c_str(),
             WiFi.RSSI());
  out.printf("ssid=%s server=%s\n", cfg.ssid.c_str(), cfg.server.c_str());
  out.printf("addr=%u baud=%u func=%u start=%u count=%u interval=%us\n",
             cfg.slave, cfg.baud, cfg.func, cfg.start, cfg.count, cfg.interval);
  out.printf("pins: RX=%s TX=%s DE=%s RE=%s\n", pinName(cfg.rxPin).c_str(), pinName(cfg.txPin).c_str(),
             pinName(cfg.dePin).c_str(), pinName(cfg.rePin).c_str());
  out.printf("mqtt: %s:%u prefix=%s state=%s data-via=%s\n", cfg.mqHost.length() ? cfg.mqHost.c_str() : "(off)", cfg.mqPort,
             cfg.mqPrefix.c_str(), mqState.c_str(), cfg.via ? "MQTT" : "HTTP");
}

void wifiReset() {
  LOGP(L_WARN, "SYS", "WiFi reset -> setup mode");
  cfg.ssid = ""; cfg.pass = "";
  saveConfig();
  Serial.println("WiFi cleared -> reboot into setup mode");
  delay(500);
  ESP.restart();
}

// ============================================================ Web UI
String esc(const String& s) {
  String o; o.reserve(s.length() + 8);
  for (char ch : s) {
    if (ch == '&') o += "&amp;"; else if (ch == '<') o += "&lt;"; else if (ch == '>') o += "&gt;";
    else if (ch == '"') o += "&quot;"; else o += ch;
  }
  return o;
}

bool auth() {
  if (portalMode || cfg.webPass.length() == 0) return true;
  if (server.authenticate("admin", cfg.webPass.c_str())) return true;
  server.requestAuthentication();
  return false;
}

String pageHead(const String& title) {
  String h = F("<!DOCTYPE html><html lang='th'><head><meta charset='utf-8'>"
               "<meta name='viewport' content='width=device-width,initial-scale=1'><title>");
  h += esc(title);
  h += F("</title><style>"
         "body{margin:0;background:#0f1419;color:#e6edf3;font-family:system-ui,sans-serif;font-size:15px}"
         "header{padding:12px 16px;border-bottom:1px solid #263240;display:flex;gap:14px;flex-wrap:wrap;align-items:center}"
         "header b{font-size:17px}header a{color:#8b98a5;text-decoration:none}header a:hover{color:#e6edf3}"
         "main{max-width:760px;margin:0 auto;padding:16px}"
         ".card{background:#182029;border:1px solid #263240;border-radius:10px;padding:14px 16px;margin-bottom:14px}"
         "h2{font-size:15px;margin:0 0 10px}label{display:block;color:#8b98a5;font-size:13px;margin:10px 0 4px}"
         "input,select{width:100%;box-sizing:border-box;background:#0f1419;color:#e6edf3;border:1px solid #33414f;"
         "border-radius:6px;padding:8px;font:inherit}"
         ".row{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:0 12px}"
         "button,.btn{background:#2b6cb0;color:#fff;border:0;border-radius:6px;padding:9px 16px;font:inherit;"
         "cursor:pointer;text-decoration:none;display:inline-block;margin:10px 8px 0 0}"
         ".warn{background:#a61e4d}.gray{background:#33414f}"
         "table{border-collapse:collapse;font-variant-numeric:tabular-nums}td,th{border:1px solid #263240;padding:4px 10px;text-align:right}"
         "pre{background:#0f1419;border:1px solid #263240;border-radius:6px;padding:10px;overflow:auto;white-space:pre-wrap}"
         ".ok{color:#69db7c}.bad{color:#ff8787}.muted{color:#8b98a5;font-size:13px}"
         "</style></head><body><header><b>RS485 &middot; ");
  h += esc(cfg.device);
  h += F("</b><a href='/'>สถานะ</a><a href='/config'>ตั้งค่า</a><a href='/modbus'>Modbus</a><a href='/sensor'>เซ็นเซอร์</a>"
         "<a href='/log'>Log</a><a href='/update'>อัปเดต firmware</a><a href='/help'>❓ Help</a></header><main>");
  return h;
}
const char PAGE_TAIL[] PROGMEM = "</main></body></html>";

// ส่งหน้าเว็บแบบ chunked: ไม่ต้องรวมทั้งหน้าเป็น String ก้อนเดียว (v2.8.0 หน้าใหญ่ ๆ จองหน่วยความจำไม่พอ -> หน้าขาว)
bool pageStarted = false;
void pageStart() {
  if (pageStarted) return;
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", "");
  pageStarted = true;
}
// ส่งส่วนที่สร้างไว้แล้วออกไปก่อน แล้วล้าง String (เรียกระหว่างสร้างหน้าใหญ่)
void pageFlush(String& h) {
  pageStart();
  if (h.length()) server.sendContent(h);
  h = "";
}
void sendPage(const String& html) {
  pageStart();
  if (html.length()) server.sendContent(html);
  server.sendContent_P(PAGE_TAIL);
  server.sendContent("");
  pageStarted = false;
}

APPFN void handleRoot() {
  if (portalMode) { server.sendHeader("Location", "/config"); server.send(302); return; }
  if (!auth()) return;
  String h = pageHead("สถานะ");
  h += "<div class='card'><h2>สถานะ</h2><table>";
  h += "<tr><th>Firmware</th><td>" + String(FW_VERSION) + "</td></tr>";
  h += "<tr><th>WiFi</th><td>" + esc(WiFi.SSID()) + " (" + String(WiFi.RSSI()) + " dBm)</td></tr>";
  h += "<tr><th>IP</th><td>" + WiFi.localIP().toString() + " &middot; " + esc(cfg.device) + ".local</td></tr>";
  h += "<tr><th>Uptime</th><td>" + String(millis() / 1000) + " s</td></tr>";
  h += "<tr><th>Server</th><td>" + esc(cfg.server) + "</td></tr>";
  h += "<tr><th>POST ล่าสุด</th><td class='" + String(lastPost >= 200 && lastPost < 300 ? "ok" : "bad") + "'>" +
       String(lastPost) + "</td></tr>";
  {
    uint32_t tot = readOk + readFail;
    h += "<tr><th>อ่าน ok/fail</th><td>" + String(readOk) + " / " + String(readFail) +
         (tot ? " (" + String(readOk * 100.0 / tot, 1) + "% สำเร็จ)" : String("")) +
         " &middot; timeout " + String(st.errTimeout) + " &middot; crc " + String(st.errCrc) +
         " &middot; <a href='/log' style='color:#74c0fc'>ดู log</a></td></tr>";
    h += "<tr><th>บูตล่าสุด</th><td>" + esc(resetReason) + " &middot; RAM " + String(ESP.getFreeHeap()) + " bytes</td></tr>";
  }
  h += "<tr><th>POST ok/fail</th><td>" + String(postOk) + " / " + String(postFail) + "</td></tr>";
  h += "<tr><th>คิวออฟไลน์</th><td class='" + String(qCount ? "bad" : "ok") + "'>" + String(qCount) + " รายการ" +
       (qDropped ? " &middot; เต็ม (ทิ้ง " + String(qDropped) + ")" : String("")) +
       (cfg.qEvery ? " &middot; เก็บทุก " + String(cfg.qEvery) + " s" : String(" &middot; ปิด")) +
       (timeValid() ? String("") : String(" &middot; <span class='bad'>ยังไม่มีเวลา NTP (คิวยังไม่ทำงาน)</span>")) + "</td></tr>";
  h += "<tr><th>MQTT</th><td class='" + String(mqUp ? "ok" : (cfg.mqHost.length() ? "bad" : "muted")) + "'>" +
       (cfg.mqHost.length() ? esc(cfg.mqHost) + ":" + String(cfg.mqPort) + " &middot; " + esc(mqState) +
        " &middot; publish " + String(mqPubOk) + "/" + String(mqPubOk + mqPubFail) : String("ปิด")) +
       " &middot; ส่งข้อมูลทาง " + String(cfg.via ? "MQTT" : "HTTP") + "</td></tr>";
  h += "<tr><th>อัปเดตอัตโนมัติ</th><td>" + String(cfg.autoUpd ? "เปิด" : "ปิด") +
       (fwCheckMsg.length() ? " &middot; " + esc(fwCheckMsg) : String("")) +
       " &middot; <a href='/fwcheck' style='color:#74c0fc'>เช็คเดี๋ยวนี้</a></td></tr>";
  h += "<tr><th>Modbus</th><td>addr " + String(cfg.slave) + " &middot; " + String(cfg.baud) + " bps &middot; func " +
       String(cfg.func) + " &middot; reg " + String(cfg.start) + "+" + String(cfg.count) + " &middot; ทุก " +
       String(cfg.interval) + " s</td></tr>";
  h += "<tr><th>ขา</th><td>RX " + pinName(cfg.rxPin) + " &middot; TX " + pinName(cfg.txPin) + " &middot; DE " +
       (cfg.dePin < 0 ? String("auto") : pinName(cfg.dePin)) + " &middot; RE " + (cfg.rePin < 0 ? String("-") : pinName(cfg.rePin)) +
       "</td></tr></table></div>";
  pageFlush(h);

  h += "<div class='card'><h2>ค่าล่าสุด ";
  if (lastErr.length()) h += "<span class='bad'>&middot; " + esc(lastErr) + "</span>";
  else if (lastN) h += "<span class='ok'>&middot; OK</span>";
  h += "</h2>";
  if (lastN) {
    h += "<table><tr><th>reg</th><th>hex</th><th>uint16</th><th>int16</th></tr>";
    for (int i = 0; i < lastN; i++) {
      char hx[8]; snprintf(hx, sizeof hx, "0x%04X", cfg.start + i);
      h += "<tr><td>" + String(cfg.start + i) + "</td><td>" + hx + "</td><td>" + String(lastRegs[i]) +
           "</td><td>" + String((int16_t)lastRegs[i]) + "</td></tr>";
    }
    h += "</table>";
  } else {
    h += "<p class='muted'>ยังไม่มีข้อมูล</p>";
  }
  h += "<a class='btn' href='/read'>อ่านตอนนี้</a></div>";
  h += "<div class='card'><h2>อัปเดต firmware ผ่าน WiFi (OTA)</h2><p class='muted'>"
       "1) เบราว์เซอร์: เมนู <a href='/update' style='color:#74c0fc'>อัปเดต firmware</a> แล้วเลือกไฟล์ .bin<br>"
       "2) cmd: <code>ota_update.bat " + WiFi.localIP().toString() + "</code><br>"
       "3) Arduino IDE: Tools &gt; Port &gt; " + esc(cfg.device) + " at " + WiFi.localIP().toString() + "</p></div>";
  h += "<script>setTimeout(()=>location.reload()," + String(max(5UL, (unsigned long)cfg.interval) * 1000) + ")</script>";
  sendPage(h);
}

APPFN void handleConfigGet() {
  if (!auth()) return;
  String h = pageHead("ตั้งค่า");
  if (portalMode) h += F("<div class='card'><b>โหมดตั้งค่า WiFi</b><p class='muted'>เลือก WiFi (2.4GHz) ใส่รหัส แล้วกดบันทึก "
                         "ESP จะรีบูตและต่อ WiFi ให้ จากนั้นดู IP ได้ที่ Serial Monitor หรือหน้า router</p></div>");
  h += "<form method='post' action='/config'>";
  pageFlush(h);

  h += "<div class='card'><h2>WiFi</h2><label>SSID</label><input name='ssid' list='nets' value='" + esc(cfg.ssid) + "'>";
  h += "<datalist id='nets'>";
  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; i++) h += "<option value='" + esc(WiFi.SSID(i)) + "'>" + String(WiFi.RSSI(i)) + " dBm</option>";
  WiFi.scanDelete();
  h += "</datalist><p class='muted'>พบ " + String(n < 0 ? 0 : n) + " เครือข่าย (คลิกช่อง SSID เพื่อเลือก)</p>";
  h += "<label>รหัสผ่าน</label><input name='pass' type='password' placeholder='" +
       String(cfg.pass.length() ? "(ไม่เปลี่ยน - เว้นว่างไว้)" : "") + "'></div>";
  pageFlush(h);

  h += "<div class='card'><h2>Server</h2><label>URL ของ /api/ingest</label><input name='server' value='" + esc(cfg.server) + "'>";
  h += "<div class='row'><div><label>ชื่ออุปกรณ์ (ใช้เป็น .local ด้วย)</label><input name='device' value='" + esc(cfg.device) + "'></div>";
  h += "<div><label>Ingest token (X-Token)</label><input name='token' value='" + esc(cfg.token) + "'></div></div></div>";

  h += "<div class='card'><h2>Modbus</h2><div class='row'>";
  h += "<div><label>Address</label><input name='slave' type='number' min='1' max='247' value='" + String(cfg.slave) + "'></div>";
  h += "<div><label>Baud</label><select name='baud'>";
  const uint32_t bl[] = { 1200, 2400, 4800, 9600, 19200, 38400 };
  for (uint32_t b : bl) h += "<option" + String(b == cfg.baud ? " selected" : "") + ">" + String(b) + "</option>";
  h += "</select></div>";
  h += "<div><label>Function</label><select name='func'><option value='3'" + String(cfg.func == 3 ? " selected" : "") +
       ">03 Holding</option><option value='4'" + String(cfg.func == 4 ? " selected" : "") + ">04 Input</option></select></div>";
  h += "<div><label>Register เริ่ม</label><input name='start' type='number' min='0' max='65535' value='" + String(cfg.start) + "'></div>";
  h += "<div><label>จำนวน (1-" + String(MAX_REGS) + ")</label><input name='count' type='number' min='1' max='" + String(MAX_REGS) +
       "' value='" + String(cfg.count) + "'></div>";
  h += "<div><label>อ่านทุก (วินาที)</label><input name='interval' type='number' min='2' value='" + String(cfg.interval) + "'></div>";
  h += "<div><label>ลองซ้ำเมื่ออ่านพลาด (ครั้ง)</label><input name='retries' type='number' min='0' max='5' value='" + String(cfg.retries) + "'></div>";
  h += "<div><label>คิวออฟไลน์: เก็บทุกกี่วินาที (0=ปิด)</label><input name='qevery' type='number' min='0' max='3600' value='" + String(cfg.qEvery) + "'></div>";
  h += "<div><label>Watchdog: ส่งไม่ได้กี่นาทีแล้วรีบูต (0=ปิด)</label><input name='wdnet' type='number' min='0' max='1440' value='" + String(cfg.wdNet) + "'></div>";
  h += "<div><label>อัปเดต firmware อัตโนมัติจาก server</label><select name='autoupd'><option value='1'" + String(cfg.autoUpd ? " selected" : "") +
       ">เปิด</option><option value='0'" + String(cfg.autoUpd ? "" : " selected") + ">ปิด</option></select></div>";
  h += "</div></div>";
  pageFlush(h);

  // ---- MQTT
  h += F("<div class='card'><h2>MQTT</h2><p class='muted'>เว้น Broker ว่าง = ไม่ใช้ MQTT · ข้อมูลไปที่ &lt;prefix&gt;/&lt;device&gt;/raw · "
         "server ต้องรันด้วย --mqtt broker เดียวกันถึงจะรับข้อมูลทาง MQTT ได้</p><div class='row'>");
  h += "<div><label>Broker (IP หรือชื่อ)</label><input name='mqhost' placeholder='192.168.1.10' value='" + esc(cfg.mqHost) + "'></div>";
  h += "<div><label>Port</label><input name='mqport' type='number' min='1' max='65535' value='" + String(cfg.mqPort) + "'></div>";
  h += "<div><label>User</label><input name='mquser' value='" + esc(cfg.mqUser) + "'></div>";
  h += "<div><label>Password</label><input name='mqpass' type='password' placeholder='" +
       String(cfg.mqPass.length() ? "(ไม่เปลี่ยน - เว้นว่างไว้)" : "") + "'></div>";
  h += "<div><label>Topic prefix</label><input name='mqprefix' value='" + esc(cfg.mqPrefix) + "'></div>";
  h += "<div><label>ส่งข้อมูลทาง</label><select name='via'><option value='0'" + String(cfg.via ? "" : " selected") +
       ">HTTP (/api/ingest)</option><option value='1'" + String(cfg.via ? " selected" : "") + ">MQTT</option></select></div>";
  h += F("</div><label><input type='checkbox' name='clearmqpass' style='width:auto'> ลบรหัสผ่าน MQTT</label></div>");
  pageFlush(h);

  // ---- ขาเชื่อมต่อโมดูล RS485
  auto pinSelect = [](const char* name, int8_t cur, bool forRx, bool allowNone) {
    String o = "<select name='" + String(name) + "' id='" + String(name) + "'>";
    if (allowNone) o += "<option value='-1'" + String(cur < 0 ? " selected" : "") + ">ไม่ใช้</option>";
    for (uint8_t i = 0; i < PIN_N; i++) {
      if (forRx && PIN_GPIO[i] == 16) continue;
      o += "<option value='" + String(PIN_GPIO[i]) + "'" + String(cur == PIN_GPIO[i] ? " selected" : "") + ">" +
           PIN_NAME[i] + " (GPIO" + String(PIN_GPIO[i]) + ")</option>";
    }
    return o + "</select>";
  };
  h += F("<div class='card'><h2>ขาเชื่อมต่อโมดูล RS485</h2><p class='muted'>เลือกชุดสำเร็จรูป หรือกำหนดเองด้านล่าง</p>"
         "<button type='button' class='gray' onclick=\"pp(14,12,-1,-1)\">XY-485 (RXD→D5, TXD→D6)</button>"
         "<button type='button' class='gray' onclick=\"pp(13,2,12,14)\">MAX485 ตามภาพ (RO D7, DI D4, DE D6, RE D5)</button>"
         "<button type='button' class='gray' onclick=\"pp(14,12,5,-1)\">MAX485 (RO D5, DI D6, DE+RE D1)</button>"
         "<div class='row'>");
  h += "<div><label>RX ← รับจากโมดูล (XY RXD / MAX RO)</label>" + pinSelect("rxpin", cfg.rxPin, true, false) + "</div>";
  h += "<div><label>TX → ส่งไปโมดูล (XY TXD / MAX DI)</label>" + pinSelect("txpin", cfg.txPin, false, false) + "</div>";
  h += "<div><label>DE (MAX485)</label>" + pinSelect("depin", cfg.dePin, false, true) + "</div>";
  h += "<div><label>RE (MAX485 ถ้าแยกขา)</label>" + pinSelect("repin", cfg.rePin, false, true) + "</div>";
  h += F("</div><p class='muted'>ห้ามใช้ขาซ้ำกัน · D8 ต้องไม่ถูกดึงขึ้นตอนบูต · D4 คือไฟ LED บนบอร์ด (กะพริบตอนส่ง)</p></div>"
         "<script>function pp(r,t,d,e){rxpin.value=r;txpin.value=t;depin.value=d;repin.value=e;}</script>");
  pageFlush(h);

  h += "<div class='card'><h2>ความปลอดภัย</h2><label>รหัสผ่านหน้าเว็บ (user: admin) - เว้นว่าง = ไม่ใช้</label>"
       "<input name='webpass' type='password' placeholder='" + String(cfg.webPass.length() ? "(ตั้งไว้แล้ว - เว้นว่างไว้ถ้าไม่เปลี่ยน)" : "") +
       "'><label><input type='checkbox' name='clearwebpass' style='width:auto'> ลบรหัสผ่านหน้าเว็บ</label></div>";

  h += "<button>บันทึก</button></form>";
  if (!portalMode) {
    h += F("<div class='card'><h2>ระบบ</h2>"
           "<a class='btn gray' href='/reboot' onclick=\"return confirm('รีบูต?')\">รีบูต</a>"
           "<a class='btn warn' href='/wifireset' onclick=\"return confirm('ล้าง WiFi และเข้าโหมดตั้งค่า?')\">ล้าง WiFi</a></div>");
  }
  sendPage(h);
}

APPFN void handleConfigPost() {
  if (!auth()) return;
  String oldSsid = cfg.ssid, oldPass = cfg.pass, oldDev = cfg.device;
  cfg.ssid = server.arg("ssid"); cfg.ssid.trim();
  if (server.arg("pass").length()) cfg.pass = server.arg("pass");
  if (cfg.ssid != oldSsid && !server.arg("pass").length()) cfg.pass = "";   // SSID ใหม่ ไม่ใส่รหัส = WiFi เปิด
  cfg.server = server.arg("server"); cfg.server.trim();
  cfg.device = server.arg("device"); cfg.device.trim();
  if (!cfg.device.length()) cfg.device = DEVICE_NAME;
  cfg.token = server.arg("token"); cfg.token.trim();
  if (server.hasArg("slave"))    cfg.slave = constrain((int)server.arg("slave").toInt(), 1, 247);
  if (server.hasArg("baud"))     setBaud(server.arg("baud").toInt());
  if (server.hasArg("func"))     cfg.func = server.arg("func").toInt() == 4 ? 4 : 3;
  if (server.hasArg("start"))    cfg.start = server.arg("start").toInt();
  if (server.hasArg("count"))    cfg.count = constrain((int)server.arg("count").toInt(), 1, MAX_REGS);
  if (server.hasArg("interval")) cfg.interval = max(2L, server.arg("interval").toInt());
  if (server.hasArg("retries"))  cfg.retries = constrain((int)server.arg("retries").toInt(), 0, 5);
  if (server.hasArg("qevery"))   cfg.qEvery = constrain((int)server.arg("qevery").toInt(), 0, 3600);
  if (server.hasArg("wdnet"))    cfg.wdNet = constrain((int)server.arg("wdnet").toInt(), 0, 1440);
  if (server.hasArg("autoupd"))  cfg.autoUpd = server.arg("autoupd").toInt() ? 1 : 0;
  if (server.hasArg("mqhost")) {
    String oldHost = cfg.mqHost;
    cfg.mqHost = server.arg("mqhost"); cfg.mqHost.trim();
    cfg.mqPort = constrain((int)server.arg("mqport").toInt(), 1, 65535);
    cfg.mqUser = server.arg("mquser");
    if (server.arg("mqpass").length()) cfg.mqPass = server.arg("mqpass");
    if (server.hasArg("clearmqpass")) cfg.mqPass = "";
    String px = server.arg("mqprefix"); px.trim();
    cfg.mqPrefix = px.length() ? px : String("ecowitt");
    cfg.via = server.arg("via").toInt() ? 1 : 0;
    mqDrop("settings changed");                       // ต่อใหม่ด้วยค่าใหม่ในรอบถัดไป
    mqLastTry = 0; mqTryEvery = 5000;
  }
  String pinErr;
  if (server.hasArg("rxpin")) {
    int8_t rx = server.arg("rxpin").toInt(), tx = server.arg("txpin").toInt();
    int8_t de = server.arg("depin").toInt(), re = server.arg("repin").toInt();
    if (!pinAllowed(de, false)) de = -1;
    if (!pinAllowed(re, false)) re = -1;
    bool ok = pinAllowed(rx, true) && pinAllowed(tx, false) && rx != tx &&
              (de < 0 || (de != rx && de != tx)) && (re < 0 || (re != rx && re != tx && re != de));
    if (ok) {
      for (int8_t old : { cfg.dePin, cfg.rePin }) if (old >= 0 && old != de && old != re) pinMode(old, INPUT);
      cfg.rxPin = rx; cfg.txPin = tx; cfg.dePin = de; cfg.rePin = re;
      rsBegin();
      applyDePin();
    } else {
      pinErr = "ขาซ้ำกันหรือใช้ไม่ได้ - ไม่ได้เปลี่ยนขา";
    }
  }
  if (server.hasArg("clearwebpass")) cfg.webPass = "";
  else if (server.arg("webpass").length()) cfg.webPass = server.arg("webpass");

  bool ok = saveConfig();
  LOGP(L_INFO, "CFG", "config saved: addr=%u baud=%u reg=%u+%u every %lus retries=%u rx=%d tx=%d de=%d re=%d",
       cfg.slave, cfg.baud, cfg.start, cfg.count, (unsigned long)cfg.interval, cfg.retries, cfg.rxPin, cfg.txPin, cfg.dePin, cfg.rePin);
  bool needReboot = portalMode || cfg.ssid != oldSsid || cfg.pass != oldPass || cfg.device != oldDev;
  String h = pageHead("บันทึก");
  h += "<div class='card'><h2>" + String(ok ? "บันทึกแล้ว ✓" : "บันทึกไม่สำเร็จ") + "</h2>";
  if (pinErr.length()) h += "<p class='bad'>" + pinErr + "</p>";
  if (needReboot) {
    h += "<p>กำลังรีบูตเพื่อต่อ WiFi <b>" + esc(cfg.ssid) + "</b> ... ถ้าต่อไม่ได้ ESP จะกลับมาเปิด WiFi "
         "<b>RS485-Setup</b> อีกครั้ง</p><p class='muted'>หลังต่อได้ เปิด http://" + esc(cfg.device) + ".local หรือ IP ใหม่ของ ESP</p>";
  } else {
    h += "<p>ใช้ค่าใหม่แล้ว (ไม่ต้องรีบูต)</p><a class='btn' href='/'>กลับหน้าสถานะ</a>";
  }
  h += "</div>";
  sendPage(h);
  if (needReboot) { delay(1500); ESP.restart(); }
  lastRun = 0;   // อ่านรอบใหม่ทันที
}

APPFN void handleModbus() {
  if (!auth()) return;
  String act = server.arg("action");
  if (act == "scan") {                    // เริ่ม scan แล้วไปหน้าดูผล (ไม่บล็อก)
    startScan();
    server.sendHeader("Location", "/modbus?view=scan");
    server.send(302);
    return;
  }
  if (act == "sniff") {
    startSniff();
    server.sendHeader("Location", "/modbus?view=sniff");
    server.send(302);
    return;
  }
  bool busy = sc.running || sn.running;
  String h = pageHead("Modbus");
  if (busy) h += "<meta http-equiv='refresh' content='2'>";
  h += "<div class='card'><h2>เครื่องมือ Modbus</h2>";
  if (sc.running) h += "<p>กำลัง scan... <b>" + String(scanProgress()) + "%</b> (หน้านี้รีเฟรชเอง)</p>";
  else if (sn.running) h += "<p>กำลังดักฟัง... <b>" + String(sniffProgress()) + "%</b> (หน้านี้รีเฟรชเอง) "
                            "&middot; ดูไฟ TXD/RXD บน XY-485 ไปด้วย</p>";
  else h += "<a class='btn' href='/modbus?action=scan'>Scan หาเซ็นเซอร์ (~60 วินาที)</a>"
            "<a class='btn gray' href='/modbus?action=sniff'>ดักฟังข้อมูลดิบ (~30 วินาที)</a>";
  h += "<form method='get' action='/modbus' style='margin-top:10px'><input type='hidden' name='action' value='dump'>"
       "<div class='row'><div><label>Register เริ่ม</label><input name='start' type='number' value='" +
       String(server.hasArg("start") ? server.arg("start").toInt() : cfg.start) + "'></div>"
       "<div><label>จำนวน</label><input name='count' type='number' value='" +
       String(server.hasArg("count") ? server.arg("count").toInt() : 20) + "'></div></div>"
       "<button" + String(busy ? " disabled" : "") + ">Dump</button></form><p class='muted'>ใช้ addr " +
       String(cfg.slave) + " &middot; " + String(cfg.baud) + " bps &middot; func " + String(cfg.func) +
       " (แก้ได้ที่หน้าตั้งค่า)</p></div>";
  if (sc.log.length() && (sc.running || server.arg("view") == "scan")) {
    h += "<div class='card'><h2>ผล scan</h2><pre>" + esc(sc.log) + "</pre></div>";
  }
  if (sn.log.length() && (sn.running || server.arg("view") == "sniff")) {
    h += "<div class='card'><h2>ผลดักฟัง</h2><pre>" + esc(sn.log) + "</pre></div>";
  }
  if (act == "dump" && !busy) {
    StreamString out;
    dump(out, server.arg("start").toInt(), constrain((int)server.arg("count").toInt(), 1, MAX_REGS));
    h += "<div class='card'><h2>ผล dump</h2><pre>" + esc(out) + "</pre></div>";
    Serial.print(out);
  }
  sendPage(h);
}

// ============================================================ Help (คู่มือย่อ 3 ภาษา, เก็บใน flash ส่งแบบ chunked ไม่ใช้ RAM)
const char HELP_HTML[] PROGMEM = R"HELPHTML(<style>.hl button{margin:0 6px 8px 0;padding:6px 12px}.hl button.on{background:#2b6cb0}.hs{display:none}.hs.on{display:block}
.hs h3{font-size:15px;margin:14px 0 6px}.hs li,.hs p{font-size:14px;line-height:1.6}.hs code{background:#0f1419;border:1px solid #263240;border-radius:4px;padding:1px 5px;font-size:12.5px}
.hs details{border:1px solid #263240;border-radius:6px;margin:6px 0;padding:0 10px}.hs summary{cursor:pointer;padding:8px 0;font-weight:600;font-size:14px}
.hs td,.hs th{text-align:left;font-size:13.5px}</style>
<div class='card hl'><button data-l='th'>ไทย</button><button data-l='en'>English</button><button data-l='zh'>中文</button>

<div class='hs' data-l='th'>
<h3>เริ่มต้นใช้งาน</h3>
<ol><li>ครั้งแรกหรือต่อ WiFi ไม่ได้: ESP เปิด WiFi <code>RS485-Setup-XXXX</code> ต่อด้วยมือถือแล้วตั้งค่า (หรือเปิด <code>http://192.168.4.1</code>)</li>
<li>หน้า <b>ตั้งค่า</b>: Address 1 · Baud 4800 · Function 03 · Register 500 · จำนวน 16 · เลือกชุดขาให้ตรงกับโมดูล (MAX485 / XY-485) แล้วบันทึก</li>
<li>หน้า <b>สถานะ</b> กด "อ่านตอนนี้" ถ้ามีตัวเลขในตาราง = ใช้งานได้</li></ol>
<h3>หน้าต่าง ๆ</h3>
<table><tr><td>สถานะ</td><td>WiFi, POST, % อ่านสำเร็จ, ค่าล่าสุด</td></tr><tr><td>ตั้งค่า</td><td>WiFi, server, Modbus, ขา, ลองซ้ำ, รหัสผ่าน</td></tr>
<tr><td>Modbus</td><td>Scan หาเซ็นเซอร์ · ดักฟังข้อมูลดิบ · Dump register</td></tr><tr><td>Log</td><td>สรุป + คำแนะนำแก้ปัญหา + log</td></tr><tr><td>เซ็นเซอร์</td><td>อ่าน/ตั้ง address, baud, ล้างฝนสะสม, ตั้งศูนย์ลม</td></tr><tr><td>อัปเดต firmware</td><td>อัปโหลด .bin (หรือใช้ ota_update.bat)</td></tr></table>
<p><b>ปุ่ม FLASH</b> กดค้าง 5 วินาที = ล้าง WiFi เข้าโหมดตั้งค่า</p>
<p><b>MQTT (v2.9):</b> ใส่ Broker ที่หน้าตั้งค่า เลือก "ส่งข้อมูลทาง MQTT" ได้ · topic <code>ecowitt/&lt;ชื่อ&gt;/raw</code>, <code>/status</code> (online/offline), <code>/event</code> · รับคำสั่งที่ <code>/cmd</code>: read, info, fwcheck, reboot, interval 30 · server ต้องรันด้วย <code>--mqtt</code></p>
<p><b>v2.8:</b> ส่งไม่ได้ → เก็บค่าลง flash แล้วส่งย้อนหลัง (ต้องมีเวลา NTP) · watchdog รีบูตเมื่อส่งไม่ได้นาน (ตั้งได้) · อัปเดตเองจาก server ทุก 6 ชม. (server รัน publish_firmware.bat)</p>
<h3>คำสั่ง Serial (115200, Newline)</h3>
<p><code>info</code> <code>read</code> <code>scan</code> <code>sniff</code> <code>dump 500 16</code> <code>log</code> <code>logfile</code> <code>queue</code> <code>fwcheck</code> <code>mqtt 192.168.1.10</code> <code>set via 1</code> <code>set baud 4800</code> <code>save</code> <code>wifireset</code> <code>webpass clear</code> <code>factory</code> <code>reboot</code></p>
<h3>ปัญหาที่พบบ่อย</h3>
<details><summary>timeout ทุกครั้ง</summary><p>วัดไฟสายน้ำตาล(+)/ดำ ต้องได้ +10–30V ไม่ติดลบ · เช็คชุดขาตรงกับที่ต่อ · สลับ A/B · ต่อกราวด์ร่วม · ใช้ Scan/ดักฟัง</p></details>
<details><summary>อ่านพลาดบางครั้ง</summary><p>ดูหน้า Log: timeout = สายหลวม/ไฟไม่นิ่ง · CRC = สัญญาณเพี้ยน → เพิ่ม "ลองซ้ำ", ใช้สายตีเกลียว, R 120Ω ปลายสาย</p></details>
<details><summary>POST -1 / dashboard ไม่มีข้อมูล</summary><p>เปิด server, เช็ค URL ในหน้าตั้งค่า, เปิด firewall พอร์ต 5000 บนเครื่อง server</p></details>
<details><summary>บอร์ดร้อน</summary><p>ถอดไฟทันที เช็คขั้วไฟ PSU และ VCC/GND ของโมดูล ห้ามไฟ 12V เข้าขา ESP</p></details>
<details><summary>ลืมรหัสผ่านหน้าเว็บ</summary><p>ต่อ USB เปิด Serial Monitor พิมพ์ <code>webpass clear</code> (หรือ <code>factory</code> ล้างทั้งหมด)</p></details>
<details><summary>OTA ไม่ผ่าน</summary><p>เช็ครหัสผ่าน · ใช้ <code>flash_esp8266.bat COM8</code> ผ่าน USB แทนได้ ค่าที่ตั้งไว้ไม่หาย</p></details>
<details><summary>เวลาใน log เป็น +123s</summary><p>ยังไม่ได้ sync เวลา (ต้องมีอินเทอร์เน็ต) ระหว่างนี้คิวออฟไลน์ยังไม่ทำงาน</p></details>
<details><summary>รีบูตทุก 1 ชม.</summary><p>watchdog: ส่งไม่สำเร็จเกิน 60 นาที (server ปิด) ข้อมูลอยู่ในคิว ตั้ง Watchdog = 0 เพื่อปิด</p></details>
</div>

<div class='hs' data-l='en'>
<h3>Getting started</h3>
<ol><li>First boot or WiFi failure: the ESP opens WiFi <code>RS485-Setup-XXXX</code>; join from a phone and configure (or open <code>http://192.168.4.1</code>)</li>
<li><b>Settings</b>: Address 1 · Baud 4800 · Function 03 · Register 500 · Count 16 · pick the pin preset for your module (MAX485 / XY-485), save</li>
<li><b>Status</b>: press "read now" — numbers in the table mean it works</li></ol>
<h3>Pages</h3>
<table><tr><td>Status</td><td>WiFi, POST, read success %, latest values</td></tr><tr><td>Settings</td><td>WiFi, server, Modbus, pins, retries, password</td></tr>
<tr><td>Modbus</td><td>Scan · sniff raw bytes · dump registers</td></tr><tr><td>Log</td><td>Summary + hints + log</td></tr><tr><td>Sensor</td><td>Read/set address, baud, zero rain, wind zero</td></tr><tr><td>Firmware update</td><td>Upload .bin (or use ota_update.bat)</td></tr></table>
<p><b>FLASH button</b>: hold 5 s = clear WiFi, enter setup mode</p>
<p><b>MQTT (v2.9):</b> set the broker in Settings; data can be sent via MQTT · topics <code>ecowitt/&lt;name&gt;/raw</code>, <code>/status</code> (online/offline), <code>/event</code> · commands on <code>/cmd</code>: read, info, fwcheck, reboot, interval 30 · the server must run with <code>--mqtt</code></p>
<p><b>v2.8:</b> when sending fails, readings are queued in flash and sent later (needs NTP time) · watchdog reboots after a long send failure (configurable) · self-update from the server every 6 h (run publish_firmware.bat on the server)</p>
<h3>Serial commands (115200, Newline)</h3>
<p><code>info</code> <code>read</code> <code>scan</code> <code>sniff</code> <code>dump 500 16</code> <code>log</code> <code>logfile</code> <code>queue</code> <code>fwcheck</code> <code>mqtt 192.168.1.10</code> <code>set via 1</code> <code>set baud 4800</code> <code>save</code> <code>wifireset</code> <code>webpass clear</code> <code>factory</code> <code>reboot</code></p>
<h3>FAQ</h3>
<details><summary>Always timeout</summary><p>Brown(+)/black must read +10–30V (not negative) · pin preset matches wiring · swap A/B · common ground · use Scan/Sniff</p></details>
<details><summary>Some reads fail</summary><p>Check the Log page: timeout = loose wires/unstable power · CRC = noise → raise retries, twisted pair, 120Ω at cable end</p></details>
<details><summary>POST -1 / no data on dashboard</summary><p>Start the server, check the URL in settings, allow port 5000 in the server's firewall</p></details>
<details><summary>Board gets hot</summary><p>Unplug now. Check PSU polarity and module VCC/GND. Never put 12V on ESP pins</p></details>
<details><summary>Forgot web password</summary><p>Connect USB, open the serial monitor, type <code>webpass clear</code> (or <code>factory</code> to erase all)</p></details>
<details><summary>OTA fails</summary><p>Check the password · or use <code>flash_esp8266.bat COM8</code> over USB; settings are kept</p></details>
<details><summary>Log time shows +123s</summary><p>Time not synced yet (needs internet); the offline queue waits for it</p></details>
<details><summary>Reboots every hour</summary><p>Watchdog: no successful POST for 60 min (server off). Data is queued. Set Watchdog = 0 to disable</p></details>
</div>

<div class='hs' data-l='zh'>
<h3>快速开始</h3>
<ol><li>首次启动或 WiFi 连接失败：ESP 开启 WiFi <code>RS485-Setup-XXXX</code>，用手机连接并设置（或打开 <code>http://192.168.4.1</code>）</li>
<li><b>设置</b>页：地址 1 · 波特率 4800 · 功能码 03 · 寄存器 500 · 数量 16 · 选择与模块对应的引脚预设（MAX485 / XY-485）并保存</li>
<li><b>状态</b>页点击"立即读取"，表格出现数字即表示正常</li></ol>
<h3>页面</h3>
<table><tr><td>状态</td><td>WiFi、POST、读取成功率、最新数值</td></tr><tr><td>设置</td><td>WiFi、服务器、Modbus、引脚、重试、密码</td></tr>
<tr><td>Modbus</td><td>扫描 · 监听原始数据 · Dump 寄存器</td></tr><tr><td>Log</td><td>摘要 + 提示 + 日志</td></tr><tr><td>传感器</td><td>读取/设置地址、波特率、雨量清零、风速零点</td></tr><tr><td>固件更新</td><td>上传 .bin（或使用 ota_update.bat）</td></tr></table>
<p><b>FLASH 按键</b>：长按 5 秒 = 清除 WiFi，进入设置模式</p>
<p><b>MQTT（v2.9）：</b>在设置页填写 Broker，可选择通过 MQTT 发送数据 · 主题 <code>ecowitt/&lt;名称&gt;/raw</code>、<code>/status</code>（online/offline）、<code>/event</code> · 在 <code>/cmd</code> 接收命令：read、info、fwcheck、reboot、interval 30 · 服务器须以 <code>--mqtt</code> 运行</p>
<p><b>v2.8：</b>发送失败时读数存入闪存，稍后补发（需 NTP 时间）· 长时间发送失败时看门狗重启（可设置）· 每 6 小时从服务器自动更新（服务器运行 publish_firmware.bat）</p>
<h3>串口命令（115200，Newline）</h3>
<p><code>info</code> <code>read</code> <code>scan</code> <code>sniff</code> <code>dump 500 16</code> <code>log</code> <code>logfile</code> <code>queue</code> <code>fwcheck</code> <code>mqtt 192.168.1.10</code> <code>set via 1</code> <code>set baud 4800</code> <code>save</code> <code>wifireset</code> <code>webpass clear</code> <code>factory</code> <code>reboot</code></p>
<h3>常见问题</h3>
<details><summary>总是 timeout</summary><p>棕(+)/黑之间须为 +10–30V（不能为负）· 引脚预设与接线一致 · 交换 A/B · 共地 · 使用扫描/监听</p></details>
<details><summary>有时读取失败</summary><p>查看 Log 页：timeout = 接线松动/电源不稳 · CRC = 干扰 → 增加重试、使用双绞线、线末端加 120Ω</p></details>
<details><summary>POST -1 / 仪表板无数据</summary><p>启动服务器，检查设置中的 URL，在服务器防火墙放行 5000 端口</p></details>
<details><summary>开发板发热</summary><p>立即断电，检查电源极性和模块 VCC/GND，切勿将 12V 接到 ESP 引脚</p></details>
<details><summary>忘记网页密码</summary><p>连接 USB，打开串口监视器，输入 <code>webpass clear</code>（或 <code>factory</code> 清除全部）</p></details>
<details><summary>OTA 失败</summary><p>检查密码 · 或通过 USB 使用 <code>flash_esp8266.bat COM8</code>，设置不会丢失</p></details>
<details><summary>日志时间显示 +123s</summary><p>尚未同步时间（需要互联网），离线队列需等待时间同步</p></details>
<details><summary>每小时重启</summary><p>看门狗：60 分钟没有成功 POST（服务器关闭），数据已入队。将看门狗设为 0 可关闭</p></details>
</div>
</div>
<script>(function(){var L='th';try{L=localStorage.getItem('lang')||(navigator.language||'th').slice(0,2)}catch(e){}
function set(l){if(['th','en','zh'].indexOf(l)<0)l='en';document.querySelectorAll('.hs').forEach(function(s){s.classList.toggle('on',s.dataset.l==l)});
document.querySelectorAll('.hl button').forEach(function(b){b.classList.toggle('on',b.dataset.l==l)});try{localStorage.setItem('lang',l)}catch(e){}}
document.querySelectorAll('.hl button').forEach(function(b){b.onclick=function(){set(b.dataset.l)}});set(L);})();</script>
)HELPHTML";

APPFN void handleHelp() {
  if (!auth()) return;
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", "");
  server.sendContent(pageHead("Help"));
  String man = cfg.server;                       // http://IP:5000/api/ingest -> http://IP:5000/help
  int i = man.indexOf("/api/");
  if (i > 0) man = man.substring(0, i);
  man += "/help";
  server.sendContent("<div class='card'><a class='btn' href='" + esc(man) + "' target='_blank'>📖 คู่มือฉบับเต็ม · Full manual · 完整手册</a>"
                     " <span class='muted'>fw " + String(FW_VERSION) + " · " + esc(cfg.device) + "</span></div>");
  server.sendContent_P(HELP_HTML);
  server.sendContent_P(PAGE_TAIL);
  server.sendContent("");
}

// ============================================================ Log page
APPFN String statsJson() {
  uint32_t tot = readOk + readFail;
  String j = "{\"uptime\":" + String(millis() / 1000) + ",\"time\":\"" + (timeValid() ? fmtTime(time(nullptr), 0) : String("")) + "\"";
  j += ",\"reset\":\"" + jsonEsc(resetReason) + "\",\"heap\":" + String(ESP.getFreeHeap());
  j += ",\"max_block\":" + String(ESP.getMaxFreeBlockSize()) + ",\"frag\":" + String(ESP.getHeapFragmentation());
  j += ",\"rssi\":" + String(WiFi.RSSI()) + ",\"wifi_drops\":" + String(st.wifiDrops);
  j += ",\"read_ok\":" + String(readOk) + ",\"read_fail\":" + String(readFail) + ",\"ok_pct\":" + String(tot ? readOk * 100.0 / tot : 0, 1);
  j += ",\"retry_ok\":" + String(st.retryOk) + ",\"retries\":" + String(cfg.retries);
  j += ",\"err\":{\"timeout\":" + String(st.errTimeout) + ",\"short\":" + String(st.errShort) + ",\"crc\":" + String(st.errCrc) +
       ",\"head\":" + String(st.errHead) + ",\"len\":" + String(st.errLen) + ",\"exception\":" + String(st.errExc) + "}";
  j += ",\"streak\":" + String(st.consecFail) + ",\"max_streak\":" + String(st.maxConsecFail);
  j += ",\"ms\":{\"last\":" + String(st.lastMs) + ",\"min\":" + String(st.nMs ? st.minMs : 0) + ",\"max\":" + String(st.maxMs) +
       ",\"avg\":" + String(st.nMs ? st.sumMs / st.nMs : 0) + "}";
  j += ",\"post_ok\":" + String(postOk) + ",\"post_fail\":" + String(postFail) + ",\"post_timeouts\":" + String(st.postTimeouts) + "}";
  return j;
}

void handleLogJson() {   // ส่งแบบ chunked ทีละรายการ ไม่ต้องจอง RAM ก้อนใหญ่
  if (!auth()) return;
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  server.sendContent("{\"seq\":" + String(logSeq) + ",\"stats\":" + statsJson() + ",\"entries\":[");
  for (uint16_t i = 0; i < logCount; i++) {          // ใหม่สุดก่อน
    const LogEntry& e = logBuf[(logHead + LOG_N - 1 - i) % LOG_N];
    server.sendContent(String(i ? "," : "") + "{\"t\":\"" + fmtTime(e.epoch, e.up) + "\",\"l\":\"" + LVL_NAME[e.lvl] +
                       "\",\"c\":\"" + jsonEsc(e.cat) + "\",\"m\":\"" + jsonEsc(e.msg) + "\"}");
  }
  server.sendContent("]}");
  server.sendContent("");   // จบ chunked
}

APPFN void handleLogFile() {
  if (!auth()) return;
  String which = server.arg("f") == "old" ? LOG_FILE_OLD : LOG_FILE;
  File f = LittleFS.open(which, "r");
  if (!f) { server.send(404, "text/plain", "no log file yet"); return; }
  server.sendHeader("Content-Disposition", "attachment; filename=" + cfg.device + (server.arg("f") == "old" ? "-log.1.txt" : "-log.txt"));
  server.streamFile(f, "text/plain; charset=utf-8");
  f.close();
}

void handleLogClear() {
  if (!auth()) return;
  LittleFS.remove(LOG_FILE); LittleFS.remove(LOG_FILE_OLD);
  logCount = 0; logHead = 0;
  st = {};
  st.winStart = millis();
  readOk = readFail = postOk = postFail = 0;
  LOGP(L_INFO, "SYS", "log + stats cleared from web");
  server.sendHeader("Location", "/log");
  server.send(302);
}

const char LOG_HTML[] PROGMEM = "<style>.lv{font-weight:600}.lv-ERROR{color:#ff8787}.lv-WARN{color:#ffd43b}.lv-INFO{color:#69db7c}.lv-DEBUG{color:#8b98a5}"
         ".logt td{text-align:left;font-family:ui-monospace,Consolas,monospace;font-size:12.5px;vertical-align:top}"
         ".logt td:first-child{white-space:nowrap;color:#8b98a5}.flt button{margin:6px 6px 0 0;padding:6px 12px}"
         ".flt button.on{background:#2b6cb0}.kv{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:8px}"
         ".kv div{background:#0f1419;border:1px solid #263240;border-radius:6px;padding:8px 10px}.kv b{display:block;font-size:18px}"
         ".hint{background:#2b1d0e;border:1px solid #e8590c;border-radius:8px;padding:10px 12px;color:#ffe8cc;display:none}"
         ".tw{overflow-x:auto}</style>"
         "<div class='card'><h2>สรุปการทำงาน</h2><div class='kv' id='kv'>กำลังโหลด...</div>"
         "<p class='hint' id='hint'></p></div>"
         "<div class='card'><h2>Log ล่าสุด <span class='muted' id='cnt'></span></h2>"
         "<div class='flt'><button data-f='all' class='on'>ทั้งหมด</button><button data-f='warn'>WARN+ERROR</button>"
         "<button data-f='MB'>Modbus</button><button data-f='NET'>Network</button><button data-f='WIFI'>WiFi</button>"
         "<button data-f='SYS'>ระบบ</button><button data-f='SUM'>สรุป 10 นาที</button>"
         "<label style='display:inline;margin-left:8px'><input type='checkbox' id='auto' checked style='width:auto'> รีเฟรชอัตโนมัติ</label></div>"
         "<div class='tw'><table class='logt' id='tbl'></table></div>"
         "<a class='btn gray' href='/log.txt'>⬇ log ใน flash</a><a class='btn gray' href='/log.txt?f=old'>⬇ log เก่า</a>"
         "<a class='btn gray' href='/api/log' target='_blank'>JSON</a>"
         "<a class='btn warn' href='/log/clear' onclick=\"return confirm('ล้าง log และสถิติทั้งหมด?')\">ล้าง log</a></div>"
         "<script>"
         "let F='all',D=null;const $=i=>document.getElementById(i);"
         "const E=s=>String(s).replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'})[c]);"
         "function hints(s){const h=[],e=s.err,f=s.read_fail,t=s.read_ok+f;"
         "if(t>5&&f/t>0.1&&e.timeout>=e.crc+e.short)h.push('อ่านพลาด '+(100-s.ok_pct).toFixed(1)+'% ส่วนใหญ่เป็น timeout = เซ็นเซอร์ไม่ตอบเป็นช่วง ๆ: เช็คขั้วสาย/หน้าสัมผัสหลวม, ไฟเลี้ยงนิ่งไหม, กราวด์ร่วม, ลองเพิ่ม retries หรืออ่านห่างขึ้น');"
         "if(e.crc+e.short>3&&e.crc+e.short>e.timeout)h.push('CRC/short error เยอะ = สัญญาณเพี้ยน: สายยาว/ไม่ตีเกลียว, ไม่มีกราวด์ร่วม, ลองลด baud หรือเพิ่ม retries, ใส่ R 120Ω ปลายสาย');"
         "if(s.retry_ok>0)h.push('อ่านสำเร็จเพราะลองซ้ำ '+s.retry_ok+' ครั้ง - การเชื่อมต่อไม่นิ่ง แต่ retries ช่วยได้');"
         "if(s.rssi<-75)h.push('สัญญาณ WiFi อ่อน ('+s.rssi+' dBm) - POST อาจหลุด ย้าย ESP หรือเพิ่ม repeater');"
         "if(s.wifi_drops>3)h.push('WiFi หลุด '+s.wifi_drops+' ครั้ง');"
         "if(s.post_fail>0&&s.post_fail>=s.post_ok*0.1)h.push('ส่งข้อมูลไม่ถึง server บ่อย: เช็คว่า server เปิดอยู่, firewall พอร์ต 5000, IP ถูก');"
         "if(s.heap<10000)h.push('RAM เหลือน้อย ('+s.heap+' bytes)');"
         "if(/Exception|WDT/i.test(s.reset))h.push('บูตครั้งล่าสุดเกิดจาก '+s.reset+' (ESP ค้าง/crash) - ดู log ใน flash');"
         "const el=$('hint');el.style.display=h.length?'block':'none';el.innerHTML=h.map(x=>'⚠ '+E(x)).join('<br>');}"
         "function kv(s){const e=s.err;const it=[['อ่านสำเร็จ',s.ok_pct+'% ('+s.read_ok+'/'+(s.read_ok+s.read_fail)+')'],"
         "['ผิดพลาด','timeout '+e.timeout+' · crc '+e.crc+' · short '+e.short+' · exc '+e.exception+' · อื่น '+(e.head+e.len)],"
         "['สำเร็จหลังลองซ้ำ',s.retry_ok+' (retries='+s.retries+')'],['พลาดติดกัน','ตอนนี้ '+s.streak+' · สูงสุด '+s.max_streak],"
         "['เวลาอ่าน (ms)','ล่าสุด '+s.ms.last+' · เฉลี่ย '+s.ms.avg+' · max '+s.ms.max],['POST ok/fail',s.post_ok+' / '+s.post_fail],"
         "['WiFi',s.rssi+' dBm · หลุด '+s.wifi_drops+' ครั้ง'],['RAM','heap '+s.heap+' · block '+s.max_block+' · frag '+s.frag+'%'],"
         "['บูตล่าสุด',s.reset],['เวลา',(s.time||'ยังไม่ sync')+' · uptime '+s.uptime+'s']];"
         "$('kv').innerHTML=it.map(([k,v])=>'<div><span class=muted>'+k+'</span><b>'+E(v)+'</b></div>').join('');}"
         "function draw(){if(!D)return;const rows=D.entries.filter(x=>F=='all'||(F=='warn'?x.l=='WARN'||x.l=='ERROR':x.c==F));"
         "$('cnt').textContent='('+rows.length+'/'+D.entries.length+')';"
         "$('tbl').innerHTML=rows.map(x=>'<tr><td>'+E(x.t)+'</td><td class=\"lv lv-'+x.l+'\">'+x.l+'</td><td>'+E(x.c)+'</td><td>'+E(x.m)+'</td></tr>').join('')||'<tr><td>ไม่มีรายการ</td></tr>';}"
         "async function load(){try{D=await (await fetch('/api/log')).json();kv(D.stats);hints(D.stats);draw();}catch(e){}}"
         "document.querySelectorAll('.flt button').forEach(b=>b.onclick=()=>{document.querySelectorAll('.flt button').forEach(x=>x.classList.remove('on'));b.classList.add('on');F=b.dataset.f;draw();});"
         "load();setInterval(()=>{if($('auto').checked)load();},5000);"
         "</script>";
APPFN void handleLogPage() {
  if (!auth()) return;
  String h = pageHead("Log");
  pageFlush(h);
  server.sendContent_P(LOG_HTML);     // ส่งตรงจาก flash ไม่ใช้ RAM
  sendPage(h);
}

// ============================================================ /sensor : คำสั่งเซ็นเซอร์ CWT-UWD
const uint32_t CWT_BAUD[] = { 2400, 4800, 9600, 19200, 38400, 57600, 115200, 1200 };   // index = รหัส 0x07D1
APPFN void handleSensor() {
  if (!auth()) return;
  String res;
  if (server.method() == HTTP_POST && !sc.running && !sn.running) {
    String act = server.arg("act");
    int r = 0;
    if (act == "readid") {
      uint16_t v[2];
      r = mbRead(0xFF, 3, 0x07D0, 2, v, 600);          // 0xFF = ถามทุก address (ต่อเซ็นเซอร์ตัวเดียวบนสาย)
      if (r > 0) res = "<span class='ok'>address = " + String(v[0]) + " &middot; baud code " + String(v[1]) +
                       (v[1] < 8 ? " (" + String(CWT_BAUD[v[1]]) + " bps)" : String("")) + "</span>";
    } else if (act == "setid") {
      int nid = server.arg("v").toInt();
      if (nid < 1 || nid > 247) res = "<span class='bad'>address ต้องอยู่ 1-247</span>";
      else {
        r = mbWriteSingle(cfg.slave, 0x07D0, nid);
        if (r > 0) { cfg.slave = nid; saveConfig(); res = "<span class='ok'>ตั้ง address = " + String(nid) + " แล้ว (บันทึกใน ESP ด้วย)</span>"; }
      }
    } else if (act == "setbaud") {
      int code = server.arg("v").toInt();
      if (code < 0 || code > 7) res = "<span class='bad'>รหัส baud ไม่ถูกต้อง</span>";
      else {
        r = mbWriteSingle(cfg.slave, 0x07D1, code);
        if (r > 0) {
          cfg.baud = CWT_BAUD[code]; saveConfig(); rsBegin();
          res = "<span class='ok'>ตั้ง baud = " + String(CWT_BAUD[code]) + " แล้ว (ESP เปลี่ยนตาม) ถ้าอ่านไม่ได้ให้ถอดไฟเซ็นเซอร์แล้วเสียบใหม่</span>";
        }
      }
    } else if (act == "zerorain") {
      r = mbWriteSingle(cfg.slave, 0x6002, 0x5A);
      if (r > 0) res = "<span class='ok'>ล้างฝนสะสมแล้ว (server นับต่อได้ถูกต้อง: ค่าลดลง = ตัวนับรีเซ็ต)</span>";
    } else if (act == "windzero") {
      // frame จากคู่มือ: 01 AB 01 06 01 02 00 5A A9 CD + CRC (byte แรก = address)
      uint8_t fr[10] = { cfg.slave, 0xAB, 0x01, 0x06, 0x01, 0x02, 0x00, 0x5A, 0xA9, 0xCD };
      uint8_t in[16];
      int n = mbRaw_(fr, 10, in, sizeof in);
      if (n >= 10 && in[1] == 0xAC) res = "<span class='ok'>ตั้งศูนย์ลมสำเร็จ: " + hexBytes(in, n) + "</span>";
      else res = "<span class='bad'>ไม่ได้คำตอบที่ถูกต้อง (" + String(n) + " ไบต์) " + hexBytes(in, min(n, 16)) + "</span>";
      r = 1;
    } else if (act == "write") {
      long reg = strtol(server.arg("reg").c_str(), nullptr, 0), val = strtol(server.arg("v").c_str(), nullptr, 0);
      if (reg < 0 || reg > 0xFFFF || val < 0 || val > 0xFFFF) res = "<span class='bad'>reg/ค่า ต้องอยู่ 0-65535</span>";
      else {
        r = mbWriteSingle(cfg.slave, reg, val);
        if (r > 0) res = "<span class='ok'>เขียน reg " + String(reg) + " = " + String(val) + " สำเร็จ</span>";
      }
    }
    if (r <= 0 && !res.length()) res = "<span class='bad'>ล้มเหลว: " + mbErr(r) + (mbRawN ? " &middot; " + hexBytes(mbRaw, mbRawN) : String("")) + "</span>";
    LOGP(r > 0 ? L_INFO : L_WARN, "SNS", "sensor cmd %s -> %s", act.c_str(), r > 0 ? "ok" : mbErr(r).c_str());
    lastRun = millis();     // เว้นการอ่านรอบถัดไปให้เซ็นเซอร์พัก
  }
  String h = pageHead("คำสั่งเซ็นเซอร์");
  if (res.length()) h += "<div class='card'>" + res + "</div>";
  pageFlush(h);
  h += F("<div class='card'><h2>เซ็นเซอร์ ComWinTop CWT-UWD</h2><p class='muted'>ใช้ address ");
  h += String(cfg.slave) + " @ " + String(cfg.baud);
  h += F(" bps จากหน้าตั้งค่า &middot; คำสั่งเขียนจะเปลี่ยนค่าในเซ็นเซอร์ถาวร</p>"
         "<form method='post'><input type='hidden' name='act' value='readid'><button class='gray'>อ่าน address / baud (ถามแบบ 0xFF)</button></form></div>");
  h += F("<div class='card'><h2>ตั้ง address ใหม่</h2><form method='post' onsubmit=\"return confirm('เปลี่ยน address เซ็นเซอร์?')\">"
         "<input type='hidden' name='act' value='setid'><label>address ใหม่ (1-247)</label><input name='v' type='number' min='1' max='247' value='");
  h += String(cfg.slave);
  h += F("'><button>ตั้งค่า</button></form></div>"
         "<div class='card'><h2>ตั้ง baud ของเซ็นเซอร์</h2><form method='post' onsubmit=\"return confirm('เปลี่ยน baud เซ็นเซอร์? ESP จะเปลี่ยนตาม')\">"
         "<input type='hidden' name='act' value='setbaud'><label>baud</label><select name='v'>");
  for (uint8_t i = 0; i < 8; i++)
    h += "<option value='" + String(i) + "'" + (CWT_BAUD[i] == cfg.baud ? " selected" : "") + ">" + String(CWT_BAUD[i]) + "</option>";
  h += F("</select><button>ตั้งค่า</button></form></div>"
         "<div class='card'><h2>ปรับเทียบ</h2>"
         "<form method='post' style='display:inline' onsubmit=\"return confirm('ล้างค่าฝนสะสมในเซ็นเซอร์เป็น 0?')\"><input type='hidden' name='act' value='zerorain'><button class='warn'>ล้างฝนสะสม (0x6002 = 0x5A)</button></form>"
         "<form method='post' style='display:inline' onsubmit=\"return confirm('ตั้งศูนย์ลม: ต้องครอบเซ็นเซอร์ให้ไม่มีลมก่อน ทำต่อ?')\"><input type='hidden' name='act' value='windzero'><button class='warn'>ตั้งศูนย์ความเร็วลม</button></form>"
         "<p class='muted'>ตั้งศูนย์ลม: ครอบหัวเซ็นเซอร์ (เช่น ถุง/กล่อง) ให้ลมนิ่งสนิทก่อนกด</p></div>"
         "<div class='card'><h2>เขียน register (ขั้นสูง)</h2><form method='post' onsubmit=\"return confirm('เขียน register? ค่าผิดอาจทำให้เซ็นเซอร์ไม่ตอบ')\">"
         "<input type='hidden' name='act' value='write'><div class='row'><div><label>register (เลขฐาน 10 หรือ 0x...)</label><input name='reg' placeholder='0x07D0'></div>"
         "<div><label>ค่า</label><input name='v' placeholder='1'></div></div><button class='warn'>เขียน (func 06)</button></form></div>");
  sendPage(h);
}

APPFN void handleFwCheck() {
  if (!auth()) return;
  checkFirmware(true);     // ถ้ามีเวอร์ชันใหม่จะอัปเดตแล้วรีบูตในฟังก์ชันนี้เลย
  server.sendHeader("Location", "/");
  server.send(302);
}

APPFN void handleStatusJson() {
  if (!auth()) return;
  String j = "{\"fw\":\"" + String(FW_VERSION) + "\",\"device\":\"" + jsonEsc(cfg.device) + "\"";
  j += ",\"mode\":\"" + String(portalMode ? "setup" : "sta") + "\",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  j += ",\"rssi\":" + String(WiFi.RSSI()) + ",\"uptime\":" + String(millis() / 1000);
  j += ",\"slave\":" + String(cfg.slave) + ",\"baud\":" + String(cfg.baud) + ",\"func\":" + String(cfg.func);
  j += ",\"start\":" + String(cfg.start) + ",\"count\":" + String(cfg.count) + ",\"interval\":" + String(cfg.interval);
  j += ",\"last_post\":" + String(lastPost) + ",\"read_ok\":" + String(readOk) + ",\"read_fail\":" + String(readFail);
  j += ",\"error\":" + (lastErr.length() ? "\"" + jsonEsc(lastErr) + "\"" : String("null")) + ",\"regs\":[";
  for (int i = 0; i < lastN; i++) { if (i) j += ','; j += String(lastRegs[i]); }
  j += "],\"queue\":" + String(qCount) + ",\"fw_check\":\"" + jsonEsc(fwCheckMsg) + "\"";
  j += ",\"mqtt\":{\"host\":\"" + jsonEsc(cfg.mqHost) + "\",\"up\":" + String(mqUp ? "true" : "false") +
       ",\"state\":\"" + jsonEsc(mqState) + "\",\"via\":\"" + String(cfg.via ? "mqtt" : "http") + "\",\"pub_ok\":" + String(mqPubOk) +
       ",\"pub_fail\":" + String(mqPubFail) + ",\"connects\":" + String(mqConnects) + "}";
  j += ",\"stats\":" + statsJson() + "}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", j);
}

void handleRead() {
  if (!auth()) return;
  if (!sc.running && !sn.running) readAndSend();
  lastRun = millis();
  server.sendHeader("Location", "/");
  server.send(302);
}

void handleReboot() {
  if (!auth()) return;
  LOGP(L_INFO, "SYS", "reboot requested from web");
  sendPage(pageHead("รีบูต") + "<div class='card'>กำลังรีบูต... <script>setTimeout(()=>location='/',8000)</script></div>");
  delay(500);
  ESP.restart();
}

void handleWifiReset() {
  if (!auth()) return;
  sendPage(pageHead("ล้าง WiFi") + "<div class='card'>ล้าง WiFi แล้ว ESP จะเปิด WiFi <b>RS485-Setup</b> ให้ตั้งค่าใหม่</div>");
  delay(500);
  wifiReset();
}

void handleNotFound() {
  if (portalMode) {   // captive portal: ทุก URL เด้งไปหน้าตั้งค่า
    server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/config");
    server.send(302);
    return;
  }
  server.send(404, "text/plain", "not found");
}

APPFN void setupWeb() {
  server.on("/", handleRoot);
  server.on("/config", HTTP_GET, handleConfigGet);
  server.on("/config", HTTP_POST, handleConfigPost);
  server.on("/modbus", handleModbus);
  server.on("/api/status", handleStatusJson);
  server.on("/read", handleRead);
  server.on("/reboot", handleReboot);
  server.on("/wifireset", handleWifiReset);
  server.on("/log", handleLogPage);
  server.on("/sensor", handleSensor);
  server.on("/fwcheck", handleFwCheck);
  server.on("/help", handleHelp);
  server.on("/api/log", handleLogJson);
  server.on("/log.txt", handleLogFile);
  server.on("/log/clear", handleLogClear);
  server.onNotFound(handleNotFound);
  if (cfg.webPass.length()) updater.setup(&server, "/update", "admin", cfg.webPass.c_str());
  else updater.setup(&server, "/update");
  server.begin();
}

// ============================================================ OTA (ArduinoOTA / espota)
void setupOTA() {
  ArduinoOTA.setHostname(cfg.device.c_str());
  ArduinoOTA.setPort(8266);
  if (cfg.webPass.length()) ArduinoOTA.setPassword(cfg.webPass.c_str());
  ArduinoOTA.onStart([]() { LOGP(L_INFO, "OTA", "ArduinoOTA start"); });
  ArduinoOTA.onEnd([]() { LOGP(L_INFO, "OTA", "ArduinoOTA done -> reboot"); });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    static int lastPct = -1;
    int pct = total ? done * 100 / total : 0;
    if (pct / 10 != lastPct / 10) { Serial.printf("OTA: %d%%\n", pct); lastPct = pct; }
  });
  ArduinoOTA.onError([](ota_error_t e) { LOGP(L_ERROR, "OTA", "ArduinoOTA error %u", e); });
  ArduinoOTA.begin(false);   // mDNS เปิดไว้แล้วใน connectWiFi()
  Serial.printf("OTA: ready  (espota port 8266, web /update)%s\n", cfg.webPass.length() ? "  [password]" : "");
}

// ============================================================ WiFi
void startPortal() {
  portalMode = true;
  portalSince = millis();
  String ap = "RS485-Setup-" + String(ESP.getChipId() & 0xFFFF, HEX);
  ap.toUpperCase();
  WiFi.disconnect();
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  WiFi.softAP(ap.c_str());
  dns.start(53, "*", WiFi.softAPIP());
  Serial.printf("SETUP MODE: ต่อ WiFi \"%s\" แล้วเปิด http://192.168.4.1\n", ap.c_str());
}

APPFN bool connectWiFi() {
  if (!cfg.ssid.length()) return false;
  WiFi.mode(WIFI_STA);
  WiFi.hostname(cfg.device);
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  Serial.printf("WiFi: connecting to %s", cfg.ssid.c_str());
  for (int i = 0; i < 80 && WiFi.status() != WL_CONNECTED; i++) { delay(250); Serial.print('.'); }
  if (WiFi.status() != WL_CONNECTED) { Serial.println(" failed"); return false; }
  Serial.println();
  LOGP(L_INFO, "WIFI", "connected %s IP=%s RSSI=%d ch=%d", cfg.ssid.c_str(), WiFi.localIP().toString().c_str(),
       WiFi.RSSI(), WiFi.channel());
  WiFi.setAutoReconnect(true);
  wifiDisc = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected& e) {
    if (pendDiscReason < 0) { st.wifiDrops++; pendDiscReason = e.reason; }
  });
  wifiGotIp = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP&) { pendGotIp = true; });
  configTime("<+07>-7", "pool.ntp.org", "time.google.com", "th.pool.ntp.org");   // เวลาไทย UTC+7
  WiFi.persistent(false);
  if (MDNS.begin(cfg.device.c_str())) {
    MDNS.addService("http", "tcp", 80);
    MDNS.enableArduino(8266, cfg.webPass.length() > 0);   // ให้ Arduino IDE เห็น network port
    Serial.printf("web: http://%s  หรือ  http://%s.local\n", WiFi.localIP().toString().c_str(), cfg.device.c_str());
  }
  setupOTA();
  return true;
}

// ============================================================ Serial commands
APPFN void handleCmd(String c) {
  c.trim();
  if (!c.length()) return;
  int a = 0, b = 0;
  char key[12] = {0};
  if (c == "scan") { startScan(); while (sc.running) { scanStep(); yield(); } }
  else if (c == "sniff") { startSniff(); while (sn.running) { sniffStep(); yield(); } }
  else if (c == "read") readAndSend();
  else if (c == "info") info(Serial);
  else if (c == "log") {
    for (uint16_t i = logCount; i > 0; i--) {
      const LogEntry& e = logBuf[(logHead + LOG_N - i) % LOG_N];
      Serial.println(fmtTime(e.epoch, e.up) + " " + LVL_NAME[e.lvl] + " [" + e.cat + "] " + e.msg);
    }
    Serial.println(statsJson());
  }
  else if (c == "logfile") {
    File f = LittleFS.open(LOG_FILE, "r");
    if (f) { while (f.available()) Serial.write(f.read()); f.close(); } else Serial.println("no log file");
  }
  else if (c == "save") Serial.println(saveConfig() ? "saved" : "save failed");
  else if (c == "queue") Serial.printf("queue: %lu record(s), pos %lu, dropped %lu, every %us\n", (unsigned long)qCount,
                                       (unsigned long)qPos, (unsigned long)qDropped, cfg.qEvery);
  else if (c == "queue clear") { LittleFS.remove(QUEUE_FILE); qCount = qPos = 0; Serial.println("queue cleared"); }
  else if (c == "fwcheck") { checkFirmware(true); Serial.println(fwCheckMsg); }
  else if (c.startsWith("mqtt ")) {          // mqtt <host> | mqtt off
    String hst = c.substring(5); hst.trim();
    cfg.mqHost = hst == "off" ? String("") : hst;
    mqDrop("settings changed"); mqLastTry = 0; mqTryEvery = 5000;
    Serial.printf("mqtt host = %s (พิมพ์ save เพื่อบันทึก)\n", cfg.mqHost.length() ? cfg.mqHost.c_str() : "(off)");
  }
  else if (c == "wifireset") wifiReset();
  else if (c == "webpass clear") {
    cfg.webPass = "";
    saveConfig();
    LOGP(L_WARN, "SYS", "web password cleared from serial -> reboot");
    delay(300);
    ESP.restart();
  }
  else if (c == "factory") {
    LittleFS.remove(CONFIG_FILE); LittleFS.remove(LOG_FILE); LittleFS.remove(LOG_FILE_OLD); LittleFS.remove(QUEUE_FILE);
    Serial.println("factory reset: config + logs erased -> reboot");
    delay(300);
    ESP.restart();
  }
  else if (c == "reboot") ESP.restart();
  else if (sscanf(c.c_str(), "dump %d %d", &a, &b) == 2) dump(Serial, a, b);
  else if (sscanf(c.c_str(), "set %11s %d", key, &a) == 2) {
    String k(key);
    if (k == "addr") cfg.slave = a;
    else if (k == "baud") setBaud(a);
    else if (k == "func") cfg.func = a;
    else if (k == "start") cfg.start = a;
    else if (k == "count") cfg.count = constrain(a, 1, MAX_REGS);
    else if (k == "interval") cfg.interval = max(2, a);
    else if (k == "qevery") cfg.qEvery = constrain(a, 0, 3600);
    else if (k == "wdnet") cfg.wdNet = constrain(a, 0, 1440);
    else if (k == "autoupd") cfg.autoUpd = a ? 1 : 0;
    else if (k == "via") { cfg.via = a ? 1 : 0; }
    else if (k == "mqport") { cfg.mqPort = constrain(a, 1, 65535); mqDrop("settings changed"); }
    else if (k == "de") { cfg.dePin = pinAllowed(a, false) ? a : -1; applyDePin(); }
    else if (k == "re") { cfg.rePin = pinAllowed(a, false) ? a : -1; applyDePin(); }
    else if (k == "rx" && pinAllowed(a, true)) { cfg.rxPin = a; rsBegin(); }
    else if (k == "tx" && pinAllowed(a, false)) { cfg.txPin = a; rsBegin(); }
    else { Serial.println("unknown key"); return; }
    info(Serial);
    Serial.println("(พิมพ์ save เพื่อบันทึกถาวร)");
  } else {
    Serial.println("คำสั่ง: scan | sniff | log | logfile | queue | queue clear | fwcheck | mqtt <host>|off | webpass clear | factory | dump <start> <count> | read | info | set addr|baud|func|start|count|interval|rx|tx|de|re|qevery|wdnet|autoupd|via|mqport <n> | save | wifireset | reboot");
  }
}

// ============================================================ main
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\n\nESP8266 RS485 Modbus -> dashboard  fw %s\n", FW_VERSION);
  pinMode(BTN_PIN, INPUT_PULLUP);
  if (!LittleFS.begin()) { Serial.println("LittleFS mount failed -> format"); LittleFS.format(); LittleFS.begin(); }
  loadConfig();
  resetReason = ESP.getResetReason();
  {
    rst_info* ri = ESP.getResetInfoPtr();
    LOGP(ri->reason == REASON_EXCEPTION_RST || ri->reason == REASON_SOFT_WDT_RST || ri->reason == REASON_WDT_RST ? L_ERROR : L_INFO,
         "SYS", "boot fw %s reset=%s heap=%u", FW_VERSION, resetReason.c_str(), ESP.getFreeHeap());
    if (ri->reason == REASON_EXCEPTION_RST)
      LOGP(L_ERROR, "SYS", "crash exccause=%u epc1=0x%08x excvaddr=0x%08x", ri->exccause, ri->epc1, ri->excvaddr);
  }
  if (!pinAllowed(cfg.rxPin, true) || !pinAllowed(cfg.txPin, false) || cfg.rxPin == cfg.txPin) { cfg.rxPin = 14; cfg.txPin = 12; }
  rsBegin();
  applyDePin();
  queueInit();
  if (!connectWiFi()) startPortal();
  setupWeb();
  info(Serial);
  Serial.println("พิมพ์ 'scan' เพื่อค้นหาเซ็นเซอร์ หรือเปิดหน้าเว็บของ ESP");
}

void loop() {
  server.handleClient();
  if (portalMode) {
    dns.processNextRequest();
    // ตั้ง SSID ไว้แล้วแต่ต่อไม่ได้ (เช่น router ดับ) -> ลองใหม่ทุก 5 นาที
    if (cfg.ssid.length() && millis() - portalSince > 300000UL) ESP.restart();
  } else {
    MDNS.update();
    ArduinoOTA.handle();
  }

  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') { handleCmd(cmdBuf); cmdBuf = ""; }
    else if (cmdBuf.length() < 64) cmdBuf += ch;
  }

  // ปุ่ม FLASH ค้าง 5 วินาที -> ล้าง WiFi
  if (digitalRead(BTN_PIN) == LOW) {
    if (!btnSince) btnSince = millis();
    else if (millis() - btnSince > 5000) wifiReset();
  } else {
    btnSince = 0;
  }

  periodicSummary();
  if (pendDiscReason >= 0) {
    LOGP(L_WARN, "WIFI", "disconnected reason=%d (drops=%lu)", pendDiscReason, (unsigned long)st.wifiDrops);
    pendDiscReason = -1;
  }
  if (pendGotIp) { pendGotIp = false; LOGP(L_INFO, "WIFI", "reconnected IP=%s RSSI=%d", WiFi.localIP().toString().c_str(), WiFi.RSSI()); }
  static bool timeLogged = false;
  if (!timeLogged && timeValid()) { timeLogged = true; LOGI("SYS", "time synced (NTP)"); }
  scanStep();    // ไม่ทำอะไรถ้าไม่ได้ scan อยู่
  sniffStep();   // ไม่ทำอะไรถ้าไม่ได้ดักฟังอยู่

  if (!portalMode && !sc.running && !sn.running && (lastRun == 0 || millis() - lastRun >= cfg.interval * 1000UL)) {
    lastRun = millis();
    readAndSend();
  } else if (!sc.running && !sn.running) {
    static uint32_t lastDrain = 0;
    if (qCount && millis() - lastDrain > 1500) { lastDrain = millis(); queueDrain(); }
  }
  watchdog();
  mqLoop();
  if (!sc.running && !sn.running) { mqRunCmd(); checkFirmware(false); }
}
