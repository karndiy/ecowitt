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

from flask import Flask, jsonify, render_template, request
from flask_socketio import SocketIO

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
"""


# ---------------------------------------------------------------- utilities
def dew_point(t, rh):
    """จุดน้ำค้าง (Magnus formula)"""
    if t is None or not rh:
        return None
    a, b = 17.62, 243.12
    g = math.log(rh / 100.0) + a * t / (b + t)
    return round(b * g / (a - g), 1)


def heat_index(t, rh):
    """ดัชนีความร้อน / รู้สึกเหมือน (NOAA, คำนวณใน °F แล้วแปลงกลับ)"""
    if t is None or rh is None:
        return None
    if t < 27:
        return round(t, 1)
    f = t * 9 / 5 + 32
    hi = (-42.379 + 2.04901523 * f + 10.14333127 * rh - 0.22475541 * f * rh
          - 6.83783e-3 * f * f - 5.481717e-2 * rh * rh + 1.22874e-3 * f * f * rh
          + 8.5282e-4 * f * rh * rh - 1.99e-6 * f * f * rh * rh)
    return round((hi - 32) * 5 / 9, 1)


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
rs485_latest = {}          # device -> payload ล่าสุด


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


def rs485_payload(row):
    meta = {m["name"]: m for m in map(field_meta, load_map())}
    return {**row, "meta": meta}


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
    d = request.get_json(silent=True)
    if not isinstance(d, dict) or "device" not in d:
        return jsonify(ok=False, error="JSON with 'device' required"), 400
    regs = d.get("regs") or []
    if not isinstance(regs, list) or not all(isinstance(x, int) and 0 <= x <= 0xFFFF for x in regs):
        return jsonify(ok=False, error="regs must be list of uint16"), 400
    start = int(d.get("start", 0))
    values = decode_regs(regs, start, load_map()) if regs else {}
    ts = datetime.now().isoformat(timespec="seconds")
    device = str(d["device"])[:64]
    err = d.get("error")
    with store.lock:
        store.conn.execute(
            'INSERT INTO rs485_readings (ts, device, start, regs, "values", error) VALUES (?,?,?,?,?,?)',
            (ts, device, start, json.dumps(regs), json.dumps(values), err))
        store.conn.commit()
    row = {"ts": ts, "device": device, "start": start, "regs": regs, "values": values, "error": err,
           "slave": d.get("slave"), "func": d.get("func"), "baud": d.get("baud"),
           "rssi": d.get("rssi"), "uptime": d.get("uptime"),
           "ip": d.get("ip"), "fw": d.get("fw"), "diag": d.get("diag") if isinstance(d.get("diag"), dict) else None}
    prev = rs485_latest.get(device)
    if err and not regs and prev:
        # อ่านพลาด: แสดงค่าดีล่าสุดไว้ก่อน พร้อมแจ้ง error
        row.update(regs=prev.get("regs", []), values=prev.get("values", {}), start=prev.get("start", 0),
                   last_ok=prev.get("last_ok", prev["ts"]))
    else:
        row["last_ok"] = ts
    rs485_latest[device] = row
    socketio.emit("rs485", rs485_payload(row))
    log.info("RS485 %s %s %s", device, values or regs, f"error={err}" if err else "")
    return jsonify(ok=True, values=values)


@app.route("/api/rs485/latest")
def api_rs485_latest():
    return jsonify([rs485_payload(r) for r in rs485_latest.values()])


def _rs485_rows(hours, device):
    since = (datetime.now() - timedelta(hours=hours)).isoformat(timespec="seconds")
    if not device:
        last = store.query("SELECT device FROM rs485_readings ORDER BY id DESC LIMIT 1")
        device = last[0]["device"] if last else None
    rows = store.query('SELECT ts, "values" FROM rs485_readings WHERE ts >= ? AND device = ? AND error IS NULL '
                       'ORDER BY id', (since, device)) if device else []
    return device, rows


@app.route("/api/rs485/history")
def api_rs485_history():
    """ค่าย้อนหลังที่แปลงแล้ว เฉลี่ยเป็นช่วงเวลาไม่เกิน ~720 จุด
    -> {device, fields:[meta...], points:[{ts, v:{name: value}}]}"""
    hours = min(max(float(request.args.get("hours", 24)), 0.25), 24 * 31)
    device, rows = _rs485_rows(hours, request.args.get("device"))
    fields = [field_meta(f) for f in load_map()]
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
    names = [f["name"] for f in load_map()]
    lines = [",".join(["ts", *names])]
    for r in rows:
        v = json.loads(r["values"] or "{}")
        lines.append(",".join([r["ts"], *("" if v.get(n) is None else str(v[n]) for n in names)]))
    return app.response_class("\n".join(lines), mimetype="text/csv",
                              headers={"Content-Disposition": f"attachment; filename={device or 'rs485'}.csv"})


# ---------------------------------------------------------------- routes
@app.route("/")
def index():
    return render_template("index.html")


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
def main():
    global store, cfg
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
    p.add_argument("-v", "--verbose", action="store_true")
    cfg = p.parse_args()

    logging.basicConfig(level=logging.DEBUG if cfg.verbose else logging.INFO,
                        format="%(asctime)s %(levelname)s %(message)s")
    store = Store(cfg.db)
    status["source"] = cfg.source
    load_map()
    # โหลดค่า RS485 ล่าสุดจาก DB ไว้แสดงทันทีหลังรีสตาร์ท
    for r in store.query('SELECT ts, device, start, regs, "values", error FROM rs485_readings '
                         'WHERE id IN (SELECT MAX(id) FROM rs485_readings GROUP BY device)'):
        rs485_latest[r["device"]] = {**r, "regs": json.loads(r["regs"] or "[]"),
                                     "values": json.loads(r["values"] or "{}"), "start": r["start"] or 0}
    if cfg.source != "none":
        target = {"rtl": source_rtl, "stdin": source_stdin, "demo": source_demo}[cfg.source]
        threading.Thread(target=target, daemon=True, name="source").start()

    log.info("dashboard: http://%s:%d", cfg.host, cfg.port)
    socketio.run(app, host=cfg.host, port=cfg.port, allow_unsafe_werkzeug=True)


if __name__ == "__main__":
    main()
