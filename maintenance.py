"""
maintenance.py — ดูแลฐานข้อมูลอัตโนมัติ (รันใน thread ของ app.py)

ทุกวัน (ครั้งแรกหลังเปิด server 2 นาที จากนั้นทุก 24 ชม.):
  1. ย่อข้อมูล RS485 ที่เก่ากว่า keep_days -> ค่ารายชั่วโมงในตาราง rs485_hourly แล้วลบแถวดิบ
  2. WAL checkpoint (TRUNCATE) -> ไฟล์ .db-wal ไม่โตเรื่อย ๆ
  3. สำรองฐานข้อมูล (sqlite backup API, ปลอดภัยแม้ server กำลังเขียน) เก็บ keep_backups ไฟล์ล่าสุด
  4. VACUUM สัปดาห์ละครั้ง (วันอาทิตย์) คืนพื้นที่ดิสก์
"""
import json
import logging
import os
import sqlite3
import threading
import time
from datetime import datetime, timedelta

log = logging.getLogger("ws90.maint")

HOURLY_SCHEMA = """
CREATE TABLE IF NOT EXISTS rs485_hourly (
    device TEXT NOT NULL,
    ts TEXT NOT NULL,          -- ต้นชั่วโมง (local naive ISO)
    n INTEGER,                 -- จำนวนแถวดิบที่รวม
    "values" TEXT,
    PRIMARY KEY (device, ts)
);
"""


class Maintenance:
    def __init__(self, store, fields_fn, aggregate_fn, keep_days=30, backup_dir="backups", keep_backups=7):
        self.store = store
        self.fields_fn = fields_fn          # () -> [field_meta, ...] (มี name, agg, decimals)
        self.aggregate_fn = aggregate_fn    # (values, how) -> value
        self.keep_days = keep_days
        self.backup_dir = backup_dir
        self.keep_backups = keep_backups
        self.last = {}                      # สรุปผลรอบล่าสุด (แสดงใน /api/system)
        with store.lock:
            store.conn.executescript(HOURLY_SCHEMA)
            store.conn.commit()

    # ------------------------------------------------------------ steps
    def downsample(self):
        """รวมแถวดิบที่เก่ากว่า keep_days เป็นรายชั่วโมง"""
        if self.keep_days <= 0:
            return 0
        cutoff = (datetime.now() - timedelta(days=self.keep_days)).replace(minute=0, second=0, microsecond=0)
        cutoff_s = cutoff.isoformat(timespec="seconds")
        rows = self.store.query('SELECT device, ts, "values" FROM rs485_readings '
                                'WHERE ts < ? AND error IS NULL ORDER BY id', (cutoff_s,))
        if not rows:
            with self.store.lock:   # แถว error เก่าทิ้งได้เลย
                self.store.conn.execute("DELETE FROM rs485_readings WHERE ts < ?", (cutoff_s,))
                self.store.conn.commit()
            return 0
        fields = self.fields_fn()
        groups = {}
        for r in rows:
            hour = r["ts"][:13] + ":00:00"
            groups.setdefault((r["device"], hour), []).append(json.loads(r["values"] or "{}"))
        out = []
        for (dev, hour), vs in groups.items():
            agg = {}
            for f in fields:
                a = self.aggregate_fn([x.get(f["name"]) for x in vs], f["agg"])
                if a is not None:
                    agg[f["name"]] = round(a, f["decimals"])
            out.append((dev, hour, len(vs), json.dumps(agg)))
        with self.store.lock:
            self.store.conn.executemany(
                'INSERT OR REPLACE INTO rs485_hourly (device, ts, n, "values") VALUES (?,?,?,?)', out)
            self.store.conn.execute("DELETE FROM rs485_readings WHERE ts < ?", (cutoff_s,))
            self.store.conn.commit()
        log.info("downsampled %d raw rows -> %d hourly rows (older than %s)", len(rows), len(out), cutoff_s)
        return len(rows)

    def checkpoint(self):
        with self.store.lock:
            self.store.conn.execute("PRAGMA wal_checkpoint(TRUNCATE)")

    def backup(self):
        os.makedirs(self.backup_dir, exist_ok=True)
        name = os.path.join(self.backup_dir, "ws90-" + datetime.now().strftime("%Y%m%d") + ".db")
        dst = sqlite3.connect(name)
        try:
            with self.store.lock:
                self.store.conn.backup(dst)
        finally:
            dst.close()
        files = sorted(f for f in os.listdir(self.backup_dir) if f.startswith("ws90-") and f.endswith(".db"))
        for old in files[:-self.keep_backups] if self.keep_backups > 0 else []:
            try:
                os.remove(os.path.join(self.backup_dir, old))
            except OSError:
                pass
        return name

    def vacuum(self):
        with self.store.lock:
            self.store.conn.execute("VACUUM")

    # ------------------------------------------------------------ loop
    def run_once(self):
        t0 = time.time()
        res = {"started": datetime.now().isoformat(timespec="seconds")}
        try:
            res["downsampled"] = self.downsample()
            self.checkpoint()
            res["backup"] = self.backup()
            if datetime.now().weekday() == 6:
                self.vacuum()
                res["vacuum"] = True
            res["ok"] = True
        except Exception as e:      # ไม่ให้ thread ตาย
            log.exception("maintenance failed")
            res["ok"] = False
            res["error"] = str(e)
        res["seconds"] = round(time.time() - t0, 2)
        self.last = res
        return res

    def start(self, first_delay=120, every=24 * 3600):
        def loop():
            time.sleep(first_delay)
            while True:
                self.run_once()
                time.sleep(every)
        threading.Thread(target=loop, daemon=True, name="maintenance").start()
