#!/usr/bin/env python3
"""
WS90 Weather Dashboard
======================
รับ JSON จาก rtl_433 (Ecowitt / Fine Offset WS90) -> เก็บลง SQLite -> ส่งขึ้นหน้าเว็บแบบ realtime (Socket.IO)

โหมดรับข้อมูล (--source):
  rtl    : รัน rtl_433 เป็น subprocess เอง (ค่าเริ่มต้น)
  stdin  : อ่าน JSON ทีละบรรทัดจาก stdin  เช่น  rtl_433 -F json | python app.py --source stdin
  demo   : สร้างข้อมูลจำลองทุก 8.8 วินาที (ไว้ทดสอบโดยไม่มี SDR)

ตัวอย่าง:
  python app.py                       # รัน rtl_433 433.92 MHz อัตโนมัติ
  python app.py --source demo         # ทดสอบหน้า dashboard
  python app.py --sensor-id 12345     # รับเฉพาะ WS90 ID นี้ (กันสัญญาณบ้านข้าง ๆ)
"""

import argparse
import json
import logging
import math
import os
import random
import shlex
import sqlite3
import subprocess
import sys
import threading
import time
from datetime import datetime, timedelta

from flask import Flask, jsonify, render_template, request, send_from_directory
from flask_socketio import SocketIO

import weather_calc as wc
from integrations import MqttBridge, Uploader, Webhook
from maintenance import Maintenance

log = logging.getLogger("ws90")

WS90_MODELS = {"Fineoffset-WS90"}

# คอลัมน์ที่เก็บลง DB  (ชื่อคอลัมน์ : key ใน JSON ของ rtl_433)
FIELDS = {
    "sensor_id": "id",
    "temperature_c": "temperature_C",
    "humidity": "humidity",
    "wind_dir_deg": "wind_dir_deg",
    "wind_avg_ms": "wind_avg_m_s",
    "wind_max_ms": "wind_max_m_s",
    "uvi": "uvi",
    "light_lux": "light_lux",
    "rain_mm": "rain_mm",          # ค่าสะสม (cumulative) จากเซ็นเซอร์
    "battery_mv": "battery_mV",
    "battery_ok": "battery_ok",
    "supercap_v": "supercap_V",
    "rssi": "rssi",
    "snr": "snr",
}

SCHEMA = f"""
CREATE TABLE IF NOT EXISTS readings (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    ts TEXT NOT NULL,                 -- ISO8601 เวลาท้องถิ่น
    {", ".join(f"{c} {'INTEGER' if c == 'sensor_id' else 'REAL'}" for c in FIELDS)},
    raw TEXT
);
CREATE INDEX IF NOT EXISTS idx_readings_ts ON readings(ts);

-- ข้อมูลจาก ESP8266 + เซ็นเซอร์ RS485/Modbus
CREATE TABLE IF NOT EXISTS rs485_readings (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    ts TEXT NOT NULL,
    device TEXT NOT NULL,
    start INTEGER,        -- register แรกของ regs
    regs TEXT,            -- JSON array ของ register ดิบ
    "values" TEXT,        -- JSON object ค่าที่แปลงตาม rs485_map.json แล้ว
    error TEXT
);
CREATE INDEX IF NOT EXISTS idx_rs485_ts ON rs485_readings(device, ts);

-- ข้อมูล RS485 เก่าที่ย่อเป็นรายชั่วโมงแล้ว (maintenance.py)
CREATE TABLE IF NOT EXISTS rs485_hourly (
    device TEXT NOT NULL,
    ts TEXT NOT NULL,
    n INTEGER,
    "values" TEXT,
    PRIMARY KEY (device, ts)
);
"""


# ---------------------------------------------------------------- utilities
dew_point = wc.dew_point
heat_index = wc.heat_index


def compass(deg):
    if deg is None:
        return None
    dirs = ["N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
            "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"]
    return dirs[int((deg % 360) / 22.5 + 0.5) % 16]


# ---------------------------------------------------------------- storage
class Store:
    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()
        self.conn = sqlite3.connect(path, check_same_thread=False)
        self.conn.row_factory = sqlite3.Row
        self.conn.execute("PRAGMA journal_mode=WAL")
        self.conn.executescript(SCHEMA)
        self.conn.commit()

    def insert(self, ts, values, raw):
        cols = ["ts", *FIELDS.keys(), "raw"]
        row = [ts, *(values.get(c) for c in FIELDS), raw]
        with self.lock:
            self.conn.execute(
                f"INSERT INTO readings ({','.join(cols)}) VALUES ({','.join('?' * len(cols))})", row)
            self.conn.commit()

    def query(self, sql, args=()):
        with self.lock:
            return [dict(r) for r in self.conn.execute(sql, args).fetchall()]

    def latest(self):
        rows = self.query("SELECT * FROM readings ORDER BY id DESC LIMIT 1")
        return rows[0] if rows else None

    def rain_since(self, since_iso):
        """ฝนสะสมตั้งแต่เวลาที่กำหนด — รองรับกรณีตัวนับรีเซ็ต (เปลี่ยนถ่าน/รีบูต)"""
        rows = self.query(
            "SELECT rain_mm FROM readings WHERE ts >= ? AND rain_mm IS NOT NULL ORDER BY id", (since_iso,))
        total, prev = 0.0, None
        for r in rows:
            v = r["rain_mm"]
            if prev is not None:
                d = v - prev
                if d > 0:
                    total += d
                elif d < 0:             # counter reset (เปลี่ยนถ่าน/รีบูต) -> นับจาก 0 ใหม่
                    total += v
            prev = v
        return round(total, 1)

    def history(self, hours, max_points=720):
        since = (datetime.now() - timedelta(hours=hours)).isoformat(timespec="seconds")
        # เฉลี่ยเป็นช่วง ๆ เพื่อไม่ให้ส่งข้อมูลเยอะเกิน (8.8s/จุด -> ~9,800 จุด/วัน)
        bucket = max(1, int(hours * 3600 / max_points))
        return self.query(f"""
            SELECT
              datetime((CAST(strftime('%s', ts) AS INTEGER) / {bucket}) * {bucket}, 'unixepoch') AS ts,
              ROUND(AVG(temperature_c), 2) AS temperature_c,
              ROUND(AVG(humidity), 1)      AS humidity,
              ROUND(AVG(wind_avg_ms), 2)   AS wind_avg_ms,
              ROUND(MAX(wind_max_ms), 2)   AS wind_max_ms,
              ROUND(AVG(uvi), 1)           AS uvi,
              ROUND(AVG(light_lux), 0)     AS light_lux,
              MAX(rain_mm)                 AS rain_mm
            FROM readings WHERE ts >= ?
            GROUP BY 1 ORDER BY 1
        """, (since,))

    def stats_today(self):
        start = datetime.now().replace(hour=0, minute=0, second=0, microsecond=0).isoformat()
        rows = self.query("""
            SELECT MIN(temperature_c) tmin, MAX(temperature_c) tmax,
                   MIN(humidity) hmin, MAX(humidity) hmax,
                   MAX(wind_max_ms) gust_max, MAX(uvi) uvi_max, COUNT(*) n
            FROM readings WHERE ts >= ?""", (start,))
        s = rows[0] if rows else {}
        s["rain_today"] = self.rain_since(start)
        s["rain_1h"] = self.rain_since((datetime.now() - timedelta(hours=1)).isoformat())
        return s


# ---------------------------------------------------------------- app
app = Flask(__name__)
socketio = SocketIO(app, async_mode="threading", cors_allowed_origins="*")
store: Store = None
cfg = None
status = {"source": None, "last_rx": None, "packets": 0, "rejected": 0, "error": None}


def enrich(row):
    """เพิ่มค่าที่คำนวณได้ สำหรับส่งให้หน้าเว็บ"""
    if not row:
        return None
    out = {k: v for k, v in row.items() if k != "raw"}
    t, rh = row.get("temperature_c"), row.get("humidity")
    out["dew_point_c"] = dew_point(t, rh)
    out["feels_like_c"] = heat_index(t, rh)
    out["wind_compass"] = compass(row.get("wind_dir_deg"))
    for k in ("wind_avg_ms", "wind_max_ms"):
        v = row.get(k)
        out[k.replace("_ms", "_kmh")] = round(v * 3.6, 1) if v is not None else None
    return out


def handle_packet(pkt: dict, raw: str):
    if pkt.get("model") not in WS90_MODELS:
        return
    if cfg.sensor_id and str(pkt.get("id")) != str(cfg.sensor_id):
        status["rejected"] += 1
        return
    ts = datetime.now().isoformat(timespec="seconds")
    values = {col: pkt.get(key) for col, key in FIELDS.items()}
    store.insert(ts, values, raw)
    status["packets"] += 1
    status["last_rx"] = ts
    status["error"] = None

    row = {"ts": ts, **values}
    socketio.emit("reading", {"reading": enrich(row), "today": store.stats_today(), "status": status})
    log.info("WS90 id=%s T=%s°C RH=%s%% wind=%s/%s m/s dir=%s rain=%s",
             values["sensor_id"], values["temperature_c"], values["humidity"],
             values["wind_avg_ms"], values["wind_max_ms"], values["wind_dir_deg"], values["rain_mm"])


def process_line(line: str):
    line = line.strip()
    if not line.startswith("{"):
        return
    try:
        pkt = json.loads(line)
    except json.JSONDecodeError:
        return
    try:
        handle_packet(pkt, line)
    except Exception:
        log.exception("handle_packet failed")


# ---------------------------------------------------------------- sources
def source_rtl():
    cmd = [cfg.rtl_bin, "-f", cfg.freq, "-F", "json", "-M", "level", *shlex.split(cfg.rtl_args)]
    while True:
        log.info("starting: %s", " ".join(cmd))
        try:
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    text=True, bufsize=1)
        except FileNotFoundError:
            status["error"] = f"ไม่พบโปรแกรม {cfg.rtl_bin} — ติดตั้งด้วย sudo apt install rtl-433"
            log.error(status["error"])
            socketio.emit("status", status)
            time.sleep(30)
            continue

        def pump_stderr():
            for l in proc.stderr:
                l = l.strip()
                if l and ("usb" in l.lower() or "error" in l.lower() or "No supported" in l):
                    status["error"] = l
                    log.warning("rtl_433: %s", l)

        threading.Thread(target=pump_stderr, daemon=True).start()
        for line in proc.stdout:
            process_line(line)
        rc = proc.wait()
        status["error"] = status["error"] or f"rtl_433 หยุดทำงาน (exit {rc}) — จะเริ่มใหม่ใน 5 วินาที"
        log.warning(status["error"])
        socketio.emit("status", status)
        time.sleep(5)


def source_stdin():
    for line in sys.stdin:
        process_line(line)
    log.warning("stdin closed")


def source_demo():
    """ข้อมูลจำลองแนวอากาศกรุงเทพฯ"""
    rain, wdir = 120.0, 200.0
    while True:
        h = datetime.now().hour + datetime.now().minute / 60
        day = max(0.0, math.sin((h - 6) / 12 * math.pi))
        t = 26 + 8 * day + random.uniform(-0.3, 0.3)
        rh = 85 - 30 * day + random.uniform(-2, 2)
        wind = max(0, 1.5 + 2.5 * day + random.gauss(0, 0.6))
        wdir = (wdir + random.gauss(0, 12)) % 360
        if random.random() < 0.04:
            rain += random.choice([0.1, 0.2, 0.3, 0.5])
        pkt = {
            "time": datetime.now().isoformat(), "model": "Fineoffset-WS90", "id": 51234,
            "battery_ok": 0.92, "battery_mV": 3020, "temperature_C": round(t, 1),
            "humidity": int(rh), "wind_dir_deg": int(wdir), "wind_avg_m_s": round(wind, 1),
            "wind_max_m_s": round(wind * random.uniform(1.2, 1.8), 1), "uvi": round(11 * day, 1),
            "light_lux": round(110000 * day, 0), "rain_mm": round(rain, 1),
            "supercap_V": 4.8, "rssi": -6.2, "snr": 24.1, "mic": "CRC",
        }
        process_line(json.dumps(pkt))
        time.sleep(8.8)



# ---------------------------------------------------------------- RS485 (ESP8266 -> /api/ingest)
_map_cache = {"mtime": None, "fields": []}
_cal_cache = {"mtime": None, "data": {}}
rs485_latest = {}          # device -> payload ล่าสุด
device_online = {}         # device -> True/False (ตาม --stale-min)
_insights_cache = {}       # device -> (time, insights)
webhook = None
mqtt = None
uploader = None
maint = None


def load_calibration():
    """calibration.json: {"*": {field: {factor, offset}}, "rs485-2": {...}} (โหลดใหม่เมื่อไฟล์เปลี่ยน)"""
    path = cfg.calibration
    try:
        mtime = os.path.getmtime(path)
    except OSError:
        return {}
    if mtime != _cal_cache["mtime"]:
        try:
            with open(path, encoding="utf-8") as f:
                _cal_cache["data"] = json.load(f)
            _cal_cache["mtime"] = mtime
        except (OSError, ValueError) as e:
            log.error("calibration error: %s", e)
    return _cal_cache["data"]


def calibration_for(device):
    data = load_calibration()
    return {**data.get("*", {}), **data.get(device, {})}


def load_map():
    """อ่าน rs485_map.json ใหม่อัตโนมัติเมื่อไฟล์ถูกแก้ (ไม่ต้องรีสตาร์ท/แฟลชใหม่)"""
    path = cfg.rs485_map
    try:
        mtime = os.path.getmtime(path)
    except OSError:
        return []
    if mtime != _map_cache["mtime"]:
        try:
            with open(path, encoding="utf-8") as f:
                _map_cache["fields"] = json.load(f).get("fields", [])
            _map_cache["mtime"] = mtime
            log.info("loaded %d RS485 field(s) from %s", len(_map_cache["fields"]), path)
        except (OSError, ValueError) as e:
            log.error("rs485 map error: %s", e)
    return _map_cache["fields"]


def decode_regs(regs, start, fields):
    """แปลง register ดิบ -> ค่าจริง ตาม map
    field: {name, label, unit, reg, words(1|2), signed, scale, offset, decimals, word_order('hi_lo'|'lo_hi')}"""
    out = {}
    for f in fields:
        i = int(f["reg"]) - start
        words = int(f.get("words", 1))
        if i < 0 or i + words > len(regs):
            continue
        if words == 2:
            hi, lo = regs[i], regs[i + 1]
            if f.get("word_order") == "lo_hi":
                hi, lo = lo, hi
            raw = (hi << 16) | lo
            if f.get("signed") and raw & 0x80000000:
                raw -= 1 << 32
        else:
            raw = regs[i]
            if f.get("signed") and raw & 0x8000:
                raw -= 1 << 16
        v = raw * float(f.get("scale", 1)) + float(f.get("offset", 0))
        out[f["name"]] = round(v, int(f.get("decimals", 2)))
    return out


# สีเส้นกราฟเริ่มต้นตามชนิดค่า (validated categorical palette, dark mode) ใช้ถ้าไม่ได้กำหนด "color" ใน map
DEFAULT_COLORS = [
    ("wind", "#338ced"), ("temp", "#e76624"), ("humid", "#00a888"), ("light", "#d28e05"),
    ("solar", "#d28e05"), ("noise", "#e24d8b"), ("pm", "#eb6263"), ("press", "#9887ef"), ("rain", "#0aac23"),
]


def field_meta(f):
    name = f["name"]
    color = f.get("color") or next((c for k, c in DEFAULT_COLORS if k in name), "#338ced")
    agg = f.get("agg") or ("max" if "rain" in name else "circ" if "dir" in name else "avg")
    return {"name": name, "label": f.get("label", name), "unit": f.get("unit", ""),
            "decimals": int(f.get("decimals", 2)), "color": color,
            "chart": f.get("chart") or ("dots" if "dir" in name else "line"), "agg": agg}


def all_fields():
    """field ใน map + ค่าคำนวณเพิ่ม (heat index / dew point) ถ้ามีอุณหภูมิและความชื้น"""
    fields = [field_meta(f) for f in load_map()]
    names = {f["name"] for f in fields}
    if {"temperature_c", "humidity"} <= names:
        for d in wc.DERIVED_META:
            if d["name"] not in names:
                fields.append(field_meta(d))
    return fields


def compute_insights(device, max_age=60):
    """AQI (เฉลี่ย 24 ชม.), ระดับความร้อน, แนวโน้มความกดอากาศ, ฝนวันนี้/1 ชม. (cache 60 วินาที)"""
    now = time.time()
    hit = _insights_cache.get(device)
    if hit and now - hit[0] < max_age:
        return hit[1]
    since24 = (datetime.now() - timedelta(hours=24)).isoformat(timespec="seconds")
    rows = store.query('SELECT ts, "values" FROM rs485_readings WHERE device = ? AND ts >= ? AND error IS NULL '
                       'ORDER BY ts', (device, since24))
    vals = [(r["ts"], json.loads(r["values"] or "{}")) for r in rows]
    avg = lambda k: (lambda xs: round(sum(xs) / len(xs), 1) if xs else None)(
        [v[k] for _, v in vals if isinstance(v.get(k), (int, float))])
    pm25, pm10 = avg("pm25"), avg("pm10")
    hours = 0.0
    if vals:
        hours = (datetime.fromisoformat(vals[-1][0]) - datetime.fromisoformat(vals[0][0])).total_seconds() / 3600
    out = {"aqi": wc.thai_aqi(pm25, pm10), "pm25_24h": pm25, "pm10_24h": pm10, "aqi_hours": round(hours, 1)}
    since3 = datetime.now() - timedelta(hours=3)
    out["forecast"] = wc.pressure_trend([(datetime.fromisoformat(ts).timestamp(), v.get("pressure_hpa"))
                                         for ts, v in vals if datetime.fromisoformat(ts) >= since3])
    midnight = datetime.now().replace(hour=0, minute=0, second=0, microsecond=0)
    h1 = datetime.now() - timedelta(hours=1)
    out["rain_today_mm"] = wc.rain_total([v.get("rain_mm") for ts, v in vals if datetime.fromisoformat(ts) >= midnight])
    out["rain_1h_mm"] = wc.rain_total([v.get("rain_mm") for ts, v in vals if datetime.fromisoformat(ts) >= h1])
    last = rs485_latest.get(device, {}).get("values", {})
    out["heat"] = wc.heat_level(last.get("heat_index_c"))
    _insights_cache[device] = (now, out)
    return out


def rs485_payload(row):
    meta = {m["name"]: m for m in all_fields()}
    dev = row.get("device")
    return {**row, "meta": meta, "insights": compute_insights(dev) if dev else None,
            "online": device_online.get(dev, True)}


def _aggregate(vals, how):
    vals = [v for v in vals if isinstance(v, (int, float))]
    if not vals:
        return None
    if how == "max":
        return max(vals)
    if how == "circ":   # ค่าเฉลี่ยทิศทาง (0°/360° ต่อกัน)
        sx = sum(math.sin(math.radians(v)) for v in vals)
        cy = sum(math.cos(math.radians(v)) for v in vals)
        return round((math.degrees(math.atan2(sx, cy)) + 360) % 360, 1)
    return sum(vals) / len(vals)


@app.route("/api/ingest", methods=["POST"])
def api_ingest():
    if cfg.ingest_token and request.headers.get("X-Token") != cfg.ingest_token:
        return jsonify(ok=False, error="bad token"), 401
    code, body = ingest_payload(request.get_json(silent=True), "http")
    return jsonify(body), code


def ingest_payload(d, via="http"):
    """ประมวลผลข้อมูลจาก ESP (มาทาง HTTP หรือ MQTT ก็ใช้ทางเดียวกัน) -> (HTTP status, dict)"""
    if not isinstance(d, dict) or "device" not in d:
        return 400, {"ok": False, "error": "JSON with 'device' required"}
    regs = d.get("regs") or []
    if not isinstance(regs, list) or not all(isinstance(x, int) and 0 <= x <= 0xFFFF for x in regs):
        return 400, {"ok": False, "error": "regs must be list of uint16"}
    start = int(d.get("start", 0))
    device = str(d["device"])[:64]
    values = decode_regs(regs, start, load_map()) if regs else {}
    if values:
        values = wc.derive(wc.apply_calibration(values, calibration_for(device)))
    err = d.get("error")
    now = datetime.now()
    ts = now.isoformat(timespec="seconds")
    # ข้อมูลย้อนหลังจากคิวของ ESP (ส่งไม่ได้ตอน server/WiFi ล่ม) -> บันทึกตามเวลาจริงที่อ่าน
    backfill = False
    if isinstance(d.get("ts"), (int, float)) and d["ts"] > 1_600_000_000:
        t_read = datetime.fromtimestamp(d["ts"])
        if abs((now - t_read).total_seconds()) > 120 and t_read < now:
            backfill = True
            ts = t_read.isoformat(timespec="seconds")
    with store.lock:
        if backfill and store.conn.execute("SELECT 1 FROM rs485_readings WHERE device=? AND ts=? LIMIT 1",
                                           (device, ts)).fetchone():
            return 200, {"ok": True, "values": values, "duplicate": True}
        store.conn.execute(
            'INSERT INTO rs485_readings (ts, device, start, regs, "values", error) VALUES (?,?,?,?,?,?)',
            (ts, device, start, json.dumps(regs), json.dumps(values), err))
        store.conn.commit()
    if backfill:
        log.info("RS485 %s backfill %s", device, ts)
        _insights_cache.pop(device, None)
        return 200, {"ok": True, "values": values, "backfill": True}
    row = {"ts": ts, "device": device, "start": start, "regs": regs, "values": values, "error": err,
           "slave": d.get("slave"), "func": d.get("func"), "baud": d.get("baud"),
           "rssi": d.get("rssi"), "uptime": d.get("uptime"),
           "ip": d.get("ip"), "fw": d.get("fw"), "diag": d.get("diag") if isinstance(d.get("diag"), dict) else None,
           "seen": time.time(), "queue": d.get("queue"), "via": via}
    prev = rs485_latest.get(device)
    if err and not regs and prev:
        # อ่านพลาด: แสดงค่าดีล่าสุดไว้ก่อน พร้อมแจ้ง error
        row.update(regs=prev.get("regs", []), values=prev.get("values", {}), start=prev.get("start", 0),
                   last_ok=prev.get("last_ok", prev["ts"]))
    else:
        row["last_ok"] = ts
    rs485_latest[device] = row
    if not device_online.get(device, True):
        mark_online(device, True)
    device_online[device] = True
    payload = rs485_payload(row)
    socketio.emit("rs485", payload)
    if mqtt and values and not err:
        extra = {}
        ins = payload.get("insights") or {}
        if ins.get("aqi"):
            extra["aqi"] = ins["aqi"]["aqi"]
        mqtt.publish(device, values, all_fields(), extra)
    log.info("RS485 %s [%s] %s %s", device, via, values or regs, f"error={err}" if err else "")
    return 200, {"ok": True, "values": values}


# ---------------------------------------------------------------- MQTT จาก ESP (สถานะ / ผลคำสั่ง)
esp_mqtt = {}      # device -> {"status": "online"|"offline", "since": ts, "event": {...}}


def on_mqtt_raw(device, d):
    code, body = ingest_payload(d, "mqtt")
    if code != 200:
        log.warning("MQTT raw from %s rejected: %s", device, body.get("error"))


def on_mqtt_status(device, text):
    st = "online" if text == "online" else "offline" if text == "offline" else None
    if not st:
        return
    info = esp_mqtt.setdefault(device, {})
    info.update(status=st, since=datetime.now().isoformat(timespec="seconds"))
    log.info("ESP %s MQTT %s", device, st)
    socketio.emit("device_mqtt", {"device": device, **info})
    # LWT offline = ESP หลุดจาก broker จริง (ไม่ต้องรอ --stale-min)
    if st == "offline" and device in rs485_latest and device_online.get(device, True):
        mark_online(device, False)


def on_mqtt_event(device, ev):
    ev = {**ev, "time": datetime.now().isoformat(timespec="seconds")}
    esp_mqtt.setdefault(device, {})["event"] = ev
    log.info("ESP %s event %s", device, ev)
    socketio.emit("device_event", {"device": device, **ev})


ESP_COMMANDS = ("read", "reboot", "fwcheck", "info")


@app.route("/api/devices/<device>/cmd", methods=["POST"])
def api_device_cmd(device):
    if not _admin_ok():
        return jsonify(ok=False, error="bad token"), 403
    if not mqtt:
        return jsonify(ok=False, error="server is not running with --mqtt"), 400
    cmd = str((request.get_json(silent=True) or {}).get("cmd", "")).strip()
    ok_cmd = cmd in ESP_COMMANDS or (cmd.startswith("interval ") and cmd[9:].isdigit() and 2 <= int(cmd[9:]) <= 3600)
    if not ok_cmd or not device.replace("-", "").replace("_", "").isalnum():
        return jsonify(ok=False, error="unknown command or device"), 400
    if not mqtt.send_cmd(device, cmd):
        return jsonify(ok=False, error="MQTT broker not connected"), 503
    log.info("command %s -> %s", cmd, device)
    return jsonify(ok=True, sent=cmd)


@app.route("/api/rs485/latest")
def api_rs485_latest():
    return jsonify([rs485_payload(r) for r in rs485_latest.values()])


def _rs485_rows(hours, device):
    since = (datetime.now() - timedelta(hours=hours)).isoformat(timespec="seconds")
    if not device:
        last = store.query("SELECT device FROM rs485_readings ORDER BY id DESC LIMIT 1")
        device = last[0]["device"] if last else None
    if not device:
        return None, []
    rows = store.query('SELECT ts, "values" FROM rs485_hourly WHERE ts >= ? AND device = ? ORDER BY ts', (since, device))
    rows += store.query('SELECT ts, "values" FROM rs485_readings WHERE ts >= ? AND device = ? AND error IS NULL '
                        'ORDER BY ts', (since, device))
    return device, rows


@app.route("/api/rs485/history")
def api_rs485_history():
    """ค่าย้อนหลังที่แปลงแล้ว เฉลี่ยเป็นช่วงเวลาไม่เกิน ~720 จุด
    -> {device, fields:[meta...], points:[{ts, v:{name: value}}]}"""
    hours = min(max(float(request.args.get("hours", 24)), 0.25), 24 * 366)
    device, rows = _rs485_rows(hours, request.args.get("device"))
    fields = all_fields()
    bucket = max(1, int(hours * 3600 / 720))
    groups = {}
    for r in rows:
        t = int(datetime.fromisoformat(r["ts"]).timestamp()) // bucket * bucket
        groups.setdefault(t, []).append(json.loads(r["values"] or "{}"))
    points = []
    for t in sorted(groups):
        vs = groups[t]
        v = {}
        for f in fields:
            a = _aggregate([x.get(f["name"]) for x in vs], f["agg"])
            if a is not None:
                v[f["name"]] = round(a, f["decimals"])
        points.append({"ts": datetime.fromtimestamp(t).isoformat(sep=" "), "v": v})
    return jsonify(device=device, fields=fields, points=points)


@app.route("/api/rs485/export.csv")
def api_rs485_export():
    hours = float(request.args.get("hours", 24))
    device, rows = _rs485_rows(hours, request.args.get("device"))
    names = [f["name"] for f in all_fields()]
    lines = [",".join(["ts", *names])]
    for r in rows:
        v = json.loads(r["values"] or "{}")
        lines.append(",".join([r["ts"], *("" if v.get(n) is None else str(v[n]) for n in names)]))
    return app.response_class("\n".join(lines), mimetype="text/csv",
                              headers={"Content-Disposition": f"attachment; filename={device or 'rs485'}.csv"})


# ---------------------------------------------------------------- offline detection
def mark_online(device, online):
    """เปลี่ยนสถานะ online/offline -> Socket.IO + webhook + MQTT availability"""
    device_online[device] = online
    last = rs485_latest.get(device, {})
    info = {"device": device, "online": online, "last_seen": last.get("ts"), "ip": last.get("ip")}
    log.warning("RS485 %s is %s", device, "ONLINE again" if online else f"OFFLINE (last {last.get('ts')})")
    socketio.emit("device_status", info)
    if webhook:
        webhook.send("device_online" if online else "device_offline", **info)
    if mqtt and not online:
        mqtt.offline(device)


def stale_watcher():
    """ทุก 30 วิ: ESP ที่เงียบเกิน --stale-min นาที = offline"""
    while True:
        time.sleep(30)
        limit = cfg.stale_min * 60
        for dev, row in list(rs485_latest.items()):
            seen = row.get("seen")
            if seen is None:
                try:
                    seen = datetime.fromisoformat(row["ts"]).timestamp()
                except (KeyError, ValueError, TypeError):
                    continue
            offline = time.time() - seen > limit
            if offline and device_online.get(dev, True):
                mark_online(dev, False)


def device_list():
    out = []
    for dev, r in sorted(rs485_latest.items()):
        seen = r.get("seen")
        if seen is None:
            try:
                seen = datetime.fromisoformat(r["ts"]).timestamp()
            except (KeyError, ValueError, TypeError):
                seen = None
        cnt = store.query("SELECT COUNT(*) AS n, SUM(error IS NOT NULL) AS e FROM rs485_readings "
                          "WHERE device = ? AND ts >= ?",
                          (dev, (datetime.now() - timedelta(hours=24)).isoformat(timespec="seconds")))[0]
        out.append({"device": dev, "online": device_online.get(dev, True), "last_ts": r.get("ts"),
                    "age_s": round(time.time() - seen) if seen else None, "ip": r.get("ip"), "fw": r.get("fw"),
                    "rssi": r.get("rssi"), "uptime": r.get("uptime"), "diag": r.get("diag"),
                    "queue": r.get("queue"), "error": r.get("error"), "via": r.get("via"),
                    "mqtt": esp_mqtt.get(dev),
                    "rows_24h": cnt["n"] or 0, "errors_24h": cnt["e"] or 0})
    return out


# ---------------------------------------------------------------- summary
def daily_summary(device, days):
    """สรุปรายวัน: min/max/avg ต่อ field + ฝนรวม (รวมข้อมูลรายชั่วโมงที่ย่อแล้ว)"""
    since = (datetime.now() - timedelta(days=days)).replace(hour=0, minute=0, second=0, microsecond=0)
    _, rows = _rs485_rows((datetime.now() - since).total_seconds() / 3600, device)
    fields = [f for f in all_fields() if f["agg"] != "circ"]
    by_day = {}
    for r in rows:
        by_day.setdefault(r["ts"][:10], []).append(json.loads(r["values"] or "{}"))
    out = []
    for day in sorted(by_day):
        vs = by_day[day]
        rec = {"date": day, "n": len(vs)}
        for f in fields:
            xs = [v[f["name"]] for v in vs if isinstance(v.get(f["name"]), (int, float))]
            if not xs:
                continue
            if f["name"] == "rain_mm":
                rec["rain_total"] = wc.rain_total(xs)
                continue
            rec[f["name"]] = {"min": round(min(xs), f["decimals"]), "max": round(max(xs), f["decimals"]),
                              "avg": round(sum(xs) / len(xs), f["decimals"])}
        out.append(rec)
    return out


@app.route("/api/rs485/summary")
def api_rs485_summary():
    days = min(max(int(request.args.get("days", 31)), 1), 366)
    device = request.args.get("device") or _rs485_rows(1, None)[0]
    daily = daily_summary(device, days) if device else []
    months = {}
    for d in daily:
        m = months.setdefault(d["date"][:7], {"month": d["date"][:7], "rain_total": 0.0, "days": 0})
        m["rain_total"] = round(m["rain_total"] + d.get("rain_total", 0), 1)
        m["days"] += 1
    return jsonify(device=device, fields=[f for f in all_fields() if f["agg"] != "circ"],
                   daily=daily, monthly=list(months.values()))


@app.route("/api/rs485/windrose")
def api_rs485_windrose():
    hours = min(max(float(request.args.get("hours", 24 * 7)), 1), 24 * 366)
    device, rows = _rs485_rows(hours, request.args.get("device"))
    pairs = []
    for r in rows:
        v = json.loads(r["values"] or "{}")
        pairs.append((v.get("wind_speed_ms"), v.get("wind_dir_deg")))
    return jsonify(device=device, hours=hours, **wc.wind_rose(pairs))


@app.route("/api/devices")
def api_devices():
    return jsonify(devices=device_list(), stale_min=cfg.stale_min)


@app.route("/api/system")
def api_system():
    db_size = sum(os.path.getsize(cfg.db + ext) for ext in ("", "-wal") if os.path.exists(cfg.db + ext))
    return jsonify(db=cfg.db, db_bytes=db_size,
                   rows=store.query("SELECT COUNT(*) AS n FROM rs485_readings")[0]["n"],
                   hourly_rows=store.query("SELECT COUNT(*) AS n FROM rs485_hourly")[0]["n"],
                   maintenance=maint.last if maint else None,
                   uploads=uploader.status if uploader else {},
                   mqtt={"host": mqtt.host, "connected": mqtt.connected, "prefix": mqtt.prefix, **mqtt.stats} if mqtt else None,
                   webhook=bool(webhook), firmware=firmware_info())


# ---------------------------------------------------------------- calibration API
def _admin_ok():
    tok = cfg.admin_token or cfg.ingest_token
    return not tok or request.headers.get("X-Token") == tok


@app.route("/api/calibration", methods=["GET", "POST"])
def api_calibration():
    if request.method == "GET":
        return jsonify(calibration=load_calibration(), fields=[field_meta(f) for f in load_map()],
                       protected=bool(cfg.admin_token or cfg.ingest_token))
    if not _admin_ok():
        return jsonify(ok=False, error="bad token"), 403
    d = request.get_json(silent=True)
    if not isinstance(d, dict):
        return jsonify(ok=False, error="json object required"), 400
    clean = {}
    for dev, fields in d.items():
        if not isinstance(fields, dict):
            continue
        cf = {}
        for name, c in fields.items():
            try:
                f, o = float(c.get("factor", 1)), float(c.get("offset", 0))
            except (AttributeError, TypeError, ValueError):
                return jsonify(ok=False, error=f"bad value for {dev}.{name}"), 400
            if f != 1 or o != 0:
                cf[str(name)[:40]] = {"factor": f, "offset": o}
        if cf:
            clean[str(dev)[:64]] = cf
    tmp = cfg.calibration + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        json.dump(clean, fh, ensure_ascii=False, indent=2)
    os.replace(tmp, cfg.calibration)
    log.info("calibration saved: %s", clean)
    return jsonify(ok=True, calibration=clean)


# ---------------------------------------------------------------- firmware auto-update (ESP ดึงเอง)
def firmware_info():
    """หา firmware_bin/esp8266_rs485-<ver>.bin ที่เวอร์ชันสูงสุด"""
    folder = cfg.firmware_dir
    best = None
    try:
        for name in os.listdir(folder):
            if name.startswith("esp8266_rs485-") and name.endswith(".bin"):
                ver = name[len("esp8266_rs485-"):-4]
                if best is None or wc.version_tuple(ver) > wc.version_tuple(best[0]):
                    best = (ver, name)
    except OSError:
        return None
    if not best:
        return None
    path = os.path.join(folder, best[1])
    return {"version": best[0], "file": best[1], "size": os.path.getsize(path),
            "url": "/firmware/" + best[1]}


@app.route("/firmware/manifest.json")
def firmware_manifest():
    info = firmware_info()
    return jsonify(info or {"version": None})


@app.route("/firmware/<path:name>")
def firmware_file(name):
    if not (name.startswith("esp8266_rs485-") and name.endswith(".bin")):
        return "not found", 404
    return send_from_directory(os.path.abspath(cfg.firmware_dir), name, mimetype="application/octet-stream")


# ---------------------------------------------------------------- PWA
@app.route("/manifest.webmanifest")
def pwa_manifest():
    return jsonify({
        "name": "Weather Station Dashboard", "short_name": "Weather",
        "start_url": "/?source=pwa", "display": "standalone", "background_color": "#0f1420",
        "theme_color": "#0f1420", "icons": [
            {"src": "/static/icon-192.png", "sizes": "192x192", "type": "image/png"},
            {"src": "/static/icon-512.png", "sizes": "512x512", "type": "image/png"},
            {"src": "/static/icon-512.png", "sizes": "512x512", "type": "image/png", "purpose": "maskable"}]}), \
        200, {"Content-Type": "application/manifest+json"}


@app.route("/sw.js")
def service_worker():
    return send_from_directory(os.path.join(app.root_path, "static"), "sw.js", mimetype="text/javascript",
                               max_age=0)


# ---------------------------------------------------------------- routes
@app.route("/")
def index():
    return render_template("index.html")


@app.route("/summary")
def summary_page():
    return render_template("summary.html")


@app.route("/devices")
def devices_page():
    return render_template("devices.html")


@app.route("/help")
def help_page():
    return render_template("help.html")


@app.route("/api/latest")
def api_latest():
    return jsonify(reading=enrich(store.latest()), today=store.stats_today(), status=status)


@app.route("/api/history")
def api_history():
    hours = min(max(float(request.args.get("hours", 24)), 0.25), 24 * 31)
    return jsonify(store.history(hours))


@app.route("/api/export.csv")
def api_export():
    hours = float(request.args.get("hours", 24))
    since = (datetime.now() - timedelta(hours=hours)).isoformat()
    rows = store.query(f"SELECT ts, {', '.join(FIELDS)} FROM readings WHERE ts >= ? ORDER BY id", (since,))
    head = ["ts", *FIELDS]
    lines = [",".join(head)] + [",".join("" if r[c] is None else str(r[c]) for c in head) for r in rows]
    return app.response_class("\n".join(lines), mimetype="text/csv",
                              headers={"Content-Disposition": "attachment; filename=ws90.csv"})


@socketio.on("connect")
def on_connect():
    socketio.emit("reading", {"reading": enrich(store.latest()), "today": store.stats_today(),
                              "status": status}, to=request.sid)
    for r in rs485_latest.values():
        socketio.emit("rs485", rs485_payload(r), to=request.sid)


# ---------------------------------------------------------------- main
def upload_obs():
    """ค่าล่าสุดสำหรับ WU/Windy (None ถ้าเก่ากว่า 15 นาทีหรือ offline)"""
    dev = cfg.upload_device or _rs485_rows(1, None)[0]
    row = rs485_latest.get(dev)
    if not row or not device_online.get(dev, True) or row.get("error"):
        return None
    try:
        if (datetime.now() - datetime.fromisoformat(row["ts"])).total_seconds() > 900:
            return None
    except (KeyError, ValueError):
        return None
    ins = compute_insights(dev)
    return {**row.get("values", {}), "rain_1h_mm": ins.get("rain_1h_mm"), "rain_today_mm": ins.get("rain_today_mm")}


def source_rs485_demo():
    """จำลอง ESP ส่ง register CWT-UWD (500–515) ทุก 10 วินาที ผ่าน test client"""
    client = app.test_client()
    rain = 0
    while True:
        h = datetime.now().hour + datetime.now().minute / 60
        temp = 29 + 5 * math.sin((h - 9) / 24 * 2 * math.pi) + random.uniform(-0.3, 0.3)
        rh = 70 - 20 * math.sin((h - 9) / 24 * 2 * math.pi)
        lux = max(0, int(90000 * math.sin((h - 6) / 12 * math.pi))) if 6 < h < 18 else 0
        if random.random() < 0.05:
            rain += random.randint(1, 4)
        wind = max(0, random.gauss(2.5, 1.2))
        regs = [round(wind * 10), min(12, int(wind)), random.randint(0, 7), int(random.gauss(200, 40)) % 360,
                round(rh * 10), round(temp * 10) & 0xFFFF, round(random.gauss(55, 3) * 10),
                max(0, int(random.gauss(22, 6))), max(0, int(random.gauss(30, 8))),
                round(1008 - 1.5 * math.sin(h / 12 * math.pi)), lux >> 16, lux & 0xFFFF, lux // 100, rain, 0,
                round(lux / 126.7)]
        client.post("/api/ingest", json={"device": "demo-485", "start": 500, "regs": regs, "rssi": -55,
                                          "uptime": int(time.time()) % 100000, "fw": "demo", "ip": "127.0.0.1",
                                          "diag": {"read_ok": 100, "read_fail": 1}},
                    headers={"X-Token": cfg.ingest_token or ""})
        time.sleep(10)


def main(argv=None):
    global store, cfg, webhook, mqtt, uploader, maint
    p = argparse.ArgumentParser(description="WS90 rtl_433 -> SQLite -> realtime dashboard")
    p.add_argument("--source", choices=["rtl", "stdin", "demo", "none"], default="rtl",
                   help="none = ไม่รับ WS90 (ใช้แค่ RS485 จาก ESP8266)")
    p.add_argument("--db", default="ws90.db")
    p.add_argument("--host", default="0.0.0.0")
    p.add_argument("--port", type=int, default=5000)
    p.add_argument("--freq", default="433.92M", help="ความถี่ (ไทยใช้ 433.92M)")
    p.add_argument("--rtl-bin", default="rtl_433")
    p.add_argument("--rtl-args", default="", help='อาร์กิวเมนต์เพิ่มให้ rtl_433 เช่น "-d 1 -g 30"')
    p.add_argument("--sensor-id", default=None, help="รับเฉพาะ WS90 ID นี้")
    p.add_argument("--rs485-map", default="rs485_map.json", help="ไฟล์ map register ของเซ็นเซอร์ RS485")
    p.add_argument("--ingest-token", default=None, help="ถ้าตั้ง ESP8266 ต้องส่ง header X-Token ให้ตรง")
    p.add_argument("--admin-token", default=None, help="token สำหรับบันทึก calibration (ค่าเริ่มต้น = --ingest-token)")
    p.add_argument("--calibration", default="calibration.json", help="ไฟล์ค่าปรับเทียบ (factor/offset)")
    p.add_argument("--stale-min", type=float, default=5, help="ESP เงียบเกินกี่นาทีถือว่า offline")
    p.add_argument("--alert-webhook", default=None, help="URL รับ POST JSON เมื่อ ESP offline/online")
    p.add_argument("--keep-days", type=int, default=30, help="เก็บข้อมูล RS485 ละเอียดกี่วัน ที่เก่ากว่าย่อเป็นรายชั่วโมง (0=ไม่ย่อ)")
    p.add_argument("--backup-dir", default="backups", help="โฟลเดอร์สำรองฐานข้อมูลรายวัน")
    p.add_argument("--keep-backups", type=int, default=7)
    p.add_argument("--no-maintenance", action="store_true", help="ปิดงานดูแลฐานข้อมูลอัตโนมัติ")
    p.add_argument("--firmware-dir", default="firmware_bin", help="โฟลเดอร์ไฟล์ .bin สำหรับ ESP auto-update")
    p.add_argument("--mqtt", default=None, help="host[:port] ของ MQTT broker (ต้อง pip install paho-mqtt)")
    p.add_argument("--mqtt-user", default=None)
    p.add_argument("--mqtt-password", default=None)
    p.add_argument("--mqtt-prefix", default="ecowitt")
    p.add_argument("--wu-id", default=None, help="Weather Underground station ID")
    p.add_argument("--wu-key", default=None, help="Weather Underground station key")
    p.add_argument("--windy-id", default=None, help="Windy station ID (stations.windy.com)")
    p.add_argument("--windy-password", default=None, help="Windy station password")
    p.add_argument("--upload-device", default=None, help="อุปกรณ์ RS485 ที่จะส่งขึ้น WU/Windy (ค่าเริ่มต้น = ล่าสุด)")
    p.add_argument("--upload-interval", type=int, default=300, help="วินาที")
    p.add_argument("--rs485-demo", action="store_true", help="จำลอง ESP8266 RS485 (ทดสอบโดยไม่มีฮาร์ดแวร์)")
    p.add_argument("--log-file", default=None, help="เขียน log ลงไฟล์ (หมุนไฟล์ 5 MB x 3) เช่น logs/server.log")
    p.add_argument("-v", "--verbose", action="store_true")
    cfg = p.parse_args(argv)

    handlers = [logging.StreamHandler()]
    if cfg.log_file:
        from logging.handlers import RotatingFileHandler
        os.makedirs(os.path.dirname(os.path.abspath(cfg.log_file)), exist_ok=True)
        handlers.append(RotatingFileHandler(cfg.log_file, maxBytes=5_000_000, backupCount=3, encoding="utf-8"))
    logging.basicConfig(level=logging.DEBUG if cfg.verbose else logging.INFO,
                        format="%(asctime)s %(levelname)s %(message)s", handlers=handlers, force=True)
    store = Store(cfg.db)
    status["source"] = cfg.source
    load_map()
    # โหลดค่า RS485 ล่าสุดจาก DB ไว้แสดงทันทีหลังรีสตาร์ท
    # ใช้แถวที่ ts ล่าสุด (ไม่ใช่ id ล่าสุด เพราะข้อมูลย้อนหลังจากคิว ESP มี id ใหม่แต่ ts เก่า)
    for r in store.query('SELECT r.ts, r.device, r.start, r.regs, r."values", r.error FROM rs485_readings r '
                         'JOIN (SELECT device, MAX(ts) AS mts FROM rs485_readings GROUP BY device) m '
                         'ON r.device = m.device AND r.ts = m.mts GROUP BY r.device'):
        rs485_latest[r["device"]] = {**r, "regs": json.loads(r["regs"] or "[]"),
                                     "values": json.loads(r["values"] or "{}"), "start": r["start"] or 0}
    for r in rs485_latest.values():
        device_online[r["device"]] = True     # ให้ stale_watcher ตัดสินใหม่จากเวลา ts
    if cfg.source != "none":
        target = {"rtl": source_rtl, "stdin": source_stdin, "demo": source_demo}[cfg.source]
        threading.Thread(target=target, daemon=True, name="source").start()
    if cfg.rs485_demo:
        threading.Thread(target=source_rs485_demo, daemon=True, name="rs485-demo").start()
    threading.Thread(target=stale_watcher, daemon=True, name="stale").start()
    if cfg.alert_webhook:
        webhook = Webhook(cfg.alert_webhook)
    if cfg.mqtt:
        try:
            mqtt = MqttBridge(cfg.mqtt, cfg.mqtt_user, cfg.mqtt_password, cfg.mqtt_prefix,
                              on_raw=on_mqtt_raw, on_status=on_mqtt_status, on_event=on_mqtt_event)
        except RuntimeError as e:
            log.error("%s", e)
    uploader = Uploader(upload_obs, cfg.upload_interval, cfg.wu_id, cfg.wu_key, cfg.windy_id, cfg.windy_password)
    maint = Maintenance(store, all_fields, _aggregate, cfg.keep_days, cfg.backup_dir, cfg.keep_backups)
    if not cfg.no_maintenance:
        maint.start()

    log.info("dashboard: http://%s:%d", cfg.host, cfg.port)
    socketio.run(app, host=cfg.host, port=cfg.port, allow_unsafe_werkzeug=True)


if __name__ == "__main__":
    main()
