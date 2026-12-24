"""
integrations.py — ส่งข้อมูล/แจ้งเตือนออกภายนอก (ทั้งหมดเป็น optional เปิดด้วย CLI flag)

- Webhook       --alert-webhook URL    POST JSON เมื่อ ESP ขาดการติดต่อ/กลับมา (ต่อ LINE/Telegram/Discord ผ่าน relay ได้)
- MqttBridge    --mqtt host[:port]     publish ค่า + Home Assistant MQTT discovery (ต้อง pip install paho-mqtt)
- Uploader      --wu-id/--wu-key       Weather Underground (protocol updateweatherstation.php)
                --windy-id/--windy-password   Windy Stations API v2 (Bearer token)
ใช้แค่ standard library ยกเว้น MQTT
"""
import json
import logging
import queue
import threading
import time
import urllib.parse
import urllib.request

log = logging.getLogger("ws90.int")
UA = "ecowitt-rs485-dashboard/1.0"


def _http(url, data=None, headers=None, method=None, timeout=10):
    req = urllib.request.Request(url, data=data, headers={"User-Agent": UA, **(headers or {})}, method=method)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.status, r.read(500).decode("utf-8", "replace")


# ---------------------------------------------------------------- webhook
class Webhook:
    """ส่งแบบ background queue ไม่บล็อก request ที่เข้ามา"""

    def __init__(self, url):
        self.url = url
        self.q = queue.Queue(maxsize=100)
        threading.Thread(target=self._run, daemon=True, name="webhook").start()

    def send(self, event, **data):
        try:
            self.q.put_nowait({"event": event, "time": time.strftime("%Y-%m-%d %H:%M:%S"), **data})
        except queue.Full:
            log.warning("webhook queue full, dropping %s", event)

    def _run(self):
        while True:
            msg = self.q.get()
            body = json.dumps(msg, ensure_ascii=False).encode()
            for attempt in range(3):
                try:
                    st, _ = _http(self.url, body, {"Content-Type": "application/json"}, "POST")
                    log.info("webhook %s -> %s", msg["event"], st)
                    break
                except Exception as e:
                    log.warning("webhook attempt %d failed: %s", attempt + 1, e)
                    time.sleep(5 * (attempt + 1))


# ---------------------------------------------------------------- MQTT + Home Assistant
HA_CLASSES = {  # field -> (device_class, unit, state_class)
    "temperature_c": ("temperature", "°C", "measurement"),
    "heat_index_c": ("temperature", "°C", "measurement"),
    "dew_point_c": ("temperature", "°C", "measurement"),
    "humidity": ("humidity", "%", "measurement"),
    "pressure_hpa": ("atmospheric_pressure", "hPa", "measurement"),
    "pm25": ("pm25", "µg/m³", "measurement"),
    "pm10": ("pm10", "µg/m³", "measurement"),
    "light_lux": ("illuminance", "lx", "measurement"),
    "wind_speed_ms": ("wind_speed", "m/s", "measurement"),
    "solar_wm2": ("irradiance", "W/m²", "measurement"),
    "noise_db": ("sound_pressure", "dB", "measurement"),
    "rain_mm": ("precipitation", "mm", "measurement"),
    "aqi": ("aqi", None, "measurement"),
}


class MqttBridge:
    """เชื่อม MQTT broker สองทาง
    ออก:  <prefix>/<device>/state (ค่าที่แปลงแล้ว, retained), /availability, HA discovery, <prefix>/server/status
    เข้า: <prefix>/+/raw    ข้อมูลดิบจาก ESP (JSON เดียวกับ POST /api/ingest) -> on_raw(device, dict)
          <prefix>/+/status online/offline ของ ESP (LWT)                     -> on_status(device, text)
          <prefix>/+/event  ผลของคำสั่ง                                        -> on_event(device, dict)
    ส่งคำสั่ง: send_cmd(device, "read") -> <prefix>/<device>/cmd
    """

    def __init__(self, host, user=None, password=None, prefix="ecowitt", discovery_prefix="homeassistant",
                 on_raw=None, on_status=None, on_event=None, client=None):
        h, _, p = host.partition(":")
        self.host = f"{h}:{p or 1883}"
        self.prefix, self.disc = prefix, discovery_prefix
        self.announced = set()
        self.connected = False
        self.on_raw, self.on_status, self.on_event = on_raw, on_status, on_event
        self.stats = {"raw": 0, "bad": 0, "cmd": 0}
        if client is None:                       # ทดสอบส่ง client ปลอมเข้ามาได้
            try:
                import paho.mqtt.client as mqtt
            except ImportError as e:
                raise RuntimeError("ต้องติดตั้ง paho-mqtt ก่อน:  pip install -r requirements-optional.txt") from e
            try:
                client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="ecowitt-dashboard")
            except AttributeError:               # paho-mqtt 1.x
                client = mqtt.Client(client_id="ecowitt-dashboard")
        self.c = client
        if user:
            self.c.username_pw_set(user, password)
        self.c.will_set(f"{prefix}/server/status", "offline", retain=True)
        self.c.on_connect = self._on_connect
        self.c.on_disconnect = self._on_disconnect
        self.c.on_message = self._on_message
        self.c.reconnect_delay_set(1, 60)
        self.c.connect_async(h, int(p or 1883), keepalive=60)
        self.c.loop_start()
        log.info("MQTT -> %s (prefix %s, HA discovery %s)", self.host, prefix, discovery_prefix)

    # paho เรียก callback ด้วยจำนวนอาร์กิวเมนต์ต่างกันระหว่าง v1/v2 -> รับแบบยืดหยุ่น
    def _on_connect(self, client, userdata, flags, rc, *args):
        code = getattr(rc, "value", rc)
        if code not in (0, None) and str(rc) != "Success":
            log.error("MQTT broker refused: %s", rc)
            return
        self.connected = True
        self.announced.clear()                   # ประกาศ HA discovery ใหม่ (เช่น broker รีสตาร์ท)
        client.publish(f"{self.prefix}/server/status", "online", retain=True)
        for leaf in ("raw", "status", "event"):
            client.subscribe(f"{self.prefix}/+/{leaf}")
        log.info("MQTT connected %s, subscribed %s/+/raw|status|event", self.host, self.prefix)

    def _on_disconnect(self, client, userdata, *args):
        if self.connected:
            log.warning("MQTT disconnected from %s (paho will reconnect)", self.host)
        self.connected = False

    def _on_message(self, client, userdata, msg):
        self.handle(msg.topic, msg.payload)

    def handle(self, topic, payload):
        """แยก topic <prefix>/<device>/<leaf> แล้วส่งต่อ (เรียกตรงจาก test ได้)"""
        parts = topic.split("/")
        if len(parts) < 3 or "/".join(parts[:-2]) != self.prefix:
            return
        device, leaf = parts[-2], parts[-1]
        if device == "server":
            return
        try:
            text = payload.decode("utf-8", "replace") if isinstance(payload, (bytes, bytearray)) else str(payload)
            if leaf == "raw" and self.on_raw:
                d = json.loads(text)
                if not isinstance(d, dict):
                    raise ValueError("not an object")
                d.setdefault("device", device)
                self.stats["raw"] += 1
                self.on_raw(device, d)
            elif leaf == "status" and self.on_status:
                self.on_status(device, text.strip())
            elif leaf == "event" and self.on_event:
                d = json.loads(text)
                self.on_event(device, d if isinstance(d, dict) else {"msg": str(d)})
        except Exception as e:                   # ข้อมูลเสียต้องไม่ทำให้ thread ของ paho ตาย
            self.stats["bad"] += 1
            log.warning("MQTT bad message on %s: %s", topic, e)

    def send_cmd(self, device, cmd):
        if not self.connected:
            return False
        self.stats["cmd"] += 1
        info = self.c.publish(f"{self.prefix}/{device}/cmd", cmd)
        return getattr(info, "rc", 0) == 0

    def _announce(self, device, fields):
        for f in fields:
            key = (device, f["name"])
            if key in self.announced:
                continue
            cls = HA_CLASSES.get(f["name"], (None, f.get("unit") or None, "measurement"))
            label = f["label"].get("en", f["name"]) if isinstance(f["label"], dict) else f["label"]
            uid = f"{device}_{f['name']}".replace("-", "_")
            cfg = {
                "name": label, "unique_id": uid, "object_id": uid,
                "state_topic": f"{self.prefix}/{device}/state",
                "availability_topic": f"{self.prefix}/{device}/availability",
                "value_template": "{{ value_json.%s }}" % f["name"],
                "device": {"identifiers": [f"ecowitt_{device}"], "name": f"Weather {device}",
                           "manufacturer": "ComWinTop / ESP8266", "model": "CWT-UWD RS485"},
            }
            if cls[0]:
                cfg["device_class"] = cls[0]
            if cls[1] or f.get("unit"):
                cfg["unit_of_measurement"] = cls[1] or f.get("unit")
            if cls[2]:
                cfg["state_class"] = cls[2]
            self.c.publish(f"{self.disc}/sensor/{uid}/config", json.dumps(cfg, ensure_ascii=False), retain=True)
            self.announced.add(key)

    def publish(self, device, values, fields, extra=None):
        try:
            self._announce(device, fields + ([{"name": "aqi", "label": "AQI", "unit": ""}] if extra and "aqi" in extra else []))
            state = {**values, **(extra or {})}
            self.c.publish(f"{self.prefix}/{device}/state", json.dumps(state), retain=True)
            self.c.publish(f"{self.prefix}/{device}/availability", "online", retain=True)
        except Exception as e:
            log.warning("mqtt publish failed: %s", e)

    def offline(self, device):
        self.c.publish(f"{self.prefix}/{device}/availability", "offline", retain=True)


# ---------------------------------------------------------------- Weather Underground / Windy
class Uploader:
    """ส่งค่าล่าสุดทุก interval วินาที. get_obs() -> dict ที่มีค่าเป็นหน่วย SI หรือ None"""

    def __init__(self, get_obs, interval=300, wu_id=None, wu_key=None, windy_id=None, windy_password=None):
        self.get_obs = get_obs
        self.interval = max(60, interval)
        self.wu = (wu_id, wu_key) if wu_id and wu_key else None
        self.windy = (windy_id, windy_password) if windy_id and windy_password else None
        self.status = {}
        if self.wu or self.windy:
            threading.Thread(target=self._run, daemon=True, name="uploader").start()
            log.info("uploader: %s every %ds", ", ".join(n for n, v in (("WU", self.wu), ("Windy", self.windy)) if v),
                     self.interval)

    @staticmethod
    def wu_params(o, sid, key):
        p = {"ID": sid, "PASSWORD": key, "dateutc": "now", "action": "updateraw", "softwaretype": UA}
        if o.get("temperature_c") is not None:
            p["tempf"] = round(o["temperature_c"] * 9 / 5 + 32, 1)
        if o.get("dew_point_c") is not None:
            p["dewptf"] = round(o["dew_point_c"] * 9 / 5 + 32, 1)
        if o.get("humidity") is not None:
            p["humidity"] = round(o["humidity"])
        if o.get("wind_speed_ms") is not None:
            p["windspeedmph"] = round(o["wind_speed_ms"] * 2.23694, 1)
        if o.get("wind_gust_ms") is not None:
            p["windgustmph"] = round(o["wind_gust_ms"] * 2.23694, 1)
        if o.get("wind_dir_deg") is not None:
            p["winddir"] = round(o["wind_dir_deg"])
        if o.get("pressure_hpa") is not None:
            p["baromin"] = round(o["pressure_hpa"] * 0.0295300, 3)
        if o.get("rain_1h_mm") is not None:
            p["rainin"] = round(o["rain_1h_mm"] / 25.4, 3)
        if o.get("rain_today_mm") is not None:
            p["dailyrainin"] = round(o["rain_today_mm"] / 25.4, 3)
        if o.get("solar_wm2") is not None:
            p["solarradiation"] = round(o["solar_wm2"])
        if o.get("pm25") is not None:
            p["AqPM2.5"] = o["pm25"]
        if o.get("pm10") is not None:
            p["AqPM10"] = o["pm10"]
        return p

    @staticmethod
    def windy_params(o, sid):
        p = {"id": sid, "time": "now"}
        for k, src in (("temp", "temperature_c"), ("dewpoint", "dew_point_c"), ("humidity", "humidity"),
                       ("wind", "wind_speed_ms"), ("gust", "wind_gust_ms"), ("winddir", "wind_dir_deg"),
                       ("precip", "rain_1h_mm"), ("solarradiation", "solar_wm2")):
            if o.get(src) is not None:
                p[k] = o[src]
        if o.get("pressure_hpa") is not None:
            p["pressure"] = round(o["pressure_hpa"] * 100)      # Pa
        return p

    def upload_once(self):
        o = self.get_obs()
        if not o:
            return
        if self.wu:
            url = ("https://weatherstation.wunderground.com/weatherstation/updateweatherstation.php?" +
                   urllib.parse.urlencode(self.wu_params(o, *self.wu)))
            self._try("wu", url)
        if self.windy:
            url = "https://stations.windy.com/api/v2/observation/update?" + urllib.parse.urlencode(
                self.windy_params(o, self.windy[0]))
            self._try("windy", url, {"Authorization": "Bearer " + self.windy[1]})

    def _try(self, name, url, headers=None):
        try:
            st, body = _http(url, headers=headers)
            self.status[name] = {"ok": 200 <= st < 300, "code": st, "reply": body[:120],
                                 "time": time.strftime("%Y-%m-%d %H:%M:%S")}
        except Exception as e:
            self.status[name] = {"ok": False, "error": str(e)[:160], "time": time.strftime("%Y-%m-%d %H:%M:%S")}
        lvl = logging.INFO if self.status[name].get("ok") else logging.WARNING
        log.log(lvl, "upload %s: %s", name, self.status[name])

    def _run(self):
        time.sleep(30)
        while True:
            try:
                self.upload_once()
            except Exception:
                log.exception("uploader crashed (continuing)")
            time.sleep(self.interval)
