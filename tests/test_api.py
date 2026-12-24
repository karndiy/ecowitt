import json
import os
import time
from datetime import datetime, timedelta

from conftest import REGS


def ingest(c, **kw):
    body = {"device": "rs485-2", "start": 500, "regs": REGS, "fw": "2.8.0", "ip": "172.22.1.178", **kw}
    return c.post("/api/ingest", json=body)


def test_ingest_decodes_and_derives(server):
    A, c = server
    r = ingest(c).json
    v = r["values"]
    assert r["ok"] and v["temperature_c"] == 26.0 and v["humidity"] == 53.0 and v["pressure_hpa"] == 1008
    assert v["light_lux"] == 175 and "heat_index_c" in v and "dew_point_c" in v


def test_ingest_rejects_bad_payload(server):
    _, c = server
    assert c.post("/api/ingest", json={"regs": [1]}).status_code == 400
    assert c.post("/api/ingest", data="nope").status_code == 400


def test_ingest_token(server):
    A, c = server
    A.cfg.ingest_token = "s3cret"
    assert ingest(c).status_code == 401
    assert c.post("/api/ingest", json={"device": "x", "start": 500, "regs": REGS},
                  headers={"X-Token": "s3cret"}).status_code == 200


def test_backfill_uses_esp_time_and_dedups(server):
    A, c = server
    ingest(c)
    t = time.time() - 3600
    assert ingest(c, ts=t).json.get("backfill")
    assert ingest(c, ts=t).json.get("duplicate")
    rows = A.store.query("SELECT ts FROM rs485_readings ORDER BY ts")
    assert len(rows) == 2
    assert rows[0]["ts"] == datetime.fromtimestamp(t).isoformat(timespec="seconds")
    # ค่าล่าสุดยังเป็นของปัจจุบัน ไม่ถูกทับด้วยข้อมูลย้อนหลัง
    assert A.rs485_latest["rs485-2"]["ts"] == rows[1]["ts"]


def test_latest_has_insights(server):
    _, c = server
    ingest(c)
    d = c.get("/api/rs485/latest").json[0]
    assert d["insights"]["aqi"]["main"] == "pm25"
    assert d["meta"]["heat_index_c"]["unit"] == "°C"


def test_history_and_csv(server):
    _, c = server
    ingest(c)
    h = c.get("/api/rs485/history?hours=1").json
    assert h["device"] == "rs485-2" and len(h["points"]) == 1
    assert {"temperature_c", "heat_index_c"} <= {f["name"] for f in h["fields"]}
    csv = c.get("/api/rs485/export.csv?hours=1").data.decode()
    assert csv.splitlines()[0].startswith("ts,") and "26.0" in csv


def test_calibration_roundtrip(server):
    A, c = server
    r = c.post("/api/calibration", json={"rs485-2": {"temperature_c": {"factor": 1, "offset": -1.5},
                                                     "humidity": {"factor": 1, "offset": 0}}}).json
    assert r["ok"] and r["calibration"] == {"rs485-2": {"temperature_c": {"factor": 1.0, "offset": -1.5}}}
    assert ingest(c).json["values"]["temperature_c"] == 24.5
    assert c.post("/api/calibration", json={"x": {"t": {"factor": "abc"}}}).status_code == 400


def test_calibration_requires_admin_token(server):
    A, c = server
    A.cfg.admin_token = "adm"
    assert c.post("/api/calibration", json={}).status_code == 403
    assert c.post("/api/calibration", json={}, headers={"X-Token": "adm"}).json["ok"]


def test_stale_device_goes_offline(server, monkeypatch):
    A, c = server
    ingest(c)
    events = []
    monkeypatch.setattr(A.socketio, "emit", lambda ev, data=None, **k: events.append((ev, data)))
    A.rs485_latest["rs485-2"]["seen"] = time.time() - 6 * 60
    for dev, row in list(A.rs485_latest.items()):       # หนึ่งรอบของ stale_watcher
        if time.time() - row["seen"] > A.cfg.stale_min * 60 and A.device_online.get(dev, True):
            A.mark_online(dev, False)
    assert ("device_status", {"device": "rs485-2", "online": False, "last_seen": A.rs485_latest["rs485-2"]["ts"],
                              "ip": "172.22.1.178"}) in events
    assert c.get("/api/devices").json["devices"][0]["online"] is False
    ingest(c)
    assert A.device_online["rs485-2"] is True


def test_summary_and_windrose(server):
    A, c = server
    ingest(c)
    s = c.get("/api/rs485/summary?days=2").json
    assert s["daily"][0]["temperature_c"]["max"] == 26.0
    w = c.get("/api/rs485/windrose?hours=24").json
    assert w["n"] == 1 and len(w["pct"]) == 16


def test_firmware_manifest_picks_highest_version(server, tmp_path):
    A, c = server
    assert c.get("/firmware/manifest.json").json == {"version": None}
    os.makedirs(A.cfg.firmware_dir)
    for v in ("2.8.0", "2.10.0", "2.9.1"):
        open(os.path.join(A.cfg.firmware_dir, f"esp8266_rs485-{v}.bin"), "wb").write(b"\x00" * 4)
    m = c.get("/firmware/manifest.json").json
    assert m["version"] == "2.10.0" and m["url"] == "/firmware/esp8266_rs485-2.10.0.bin"
    assert c.get(m["url"]).status_code == 200
    assert c.get("/firmware/secret.txt").status_code == 404


def test_maintenance_downsamples_old_rows(server):
    A, c = server
    from maintenance import Maintenance
    old = (datetime.now() - timedelta(days=40)).replace(minute=0, second=0, microsecond=0)
    with A.store.lock:
        for i in range(6):
            A.store.conn.execute('INSERT INTO rs485_readings (ts, device, start, regs, "values") VALUES (?,?,?,?,?)',
                                 ((old + timedelta(minutes=10 * i)).isoformat(timespec="seconds"), "rs485-2", 500, "[]",
                                  json.dumps({"temperature_c": 20 + i, "rain_mm": i})))
        A.store.conn.commit()
    m = Maintenance(A.store, A.all_fields, A._aggregate, 30, A.cfg.backup_dir, 2)
    res = m.run_once()
    assert res["ok"] and res["downsampled"] == 6 and os.path.exists(res["backup"])
    hourly = A.store.query('SELECT n, "values" FROM rs485_hourly')
    assert hourly[0]["n"] == 6
    v = json.loads(hourly[0]["values"])
    assert v["temperature_c"] == 22.5 and v["rain_mm"] == 5      # เฉลี่ย / ค่าสูงสุดสำหรับฝน
    assert A.store.query("SELECT COUNT(*) AS n FROM rs485_readings")[0]["n"] == 0
    assert len(c.get("/api/rs485/history?hours=1200&device=rs485-2").json["points"]) == 1


def test_pages_render(server):
    _, c = server
    for path in ("/", "/summary", "/devices", "/help", "/sw.js", "/manifest.webmanifest"):
        assert c.get(path).status_code == 200, path
