import os
import sys

import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)


@pytest.fixture()
def server(tmp_path, monkeypatch):
    """app.py พร้อม DB ชั่วคราว (ไม่เปิดพอร์ตจริง ไม่รัน thread ดูแลฐานข้อมูล)"""
    monkeypatch.chdir(ROOT)
    import app as A
    monkeypatch.setattr(A.socketio, "run", lambda *a, **k: None)
    A.rs485_latest.clear()
    A.device_online.clear()
    A._insights_cache.clear()
    A._cal_cache.update(mtime=None, data={})
    A.esp_mqtt.clear()
    A.mqtt = None
    A.main(["--source", "none", "--db", str(tmp_path / "t.db"), "--no-maintenance",
            "--calibration", str(tmp_path / "cal.json"), "--firmware-dir", str(tmp_path / "fw"),
            "--backup-dir", str(tmp_path / "bk")])
    yield A, A.app.test_client()
    A.store.conn.close()


# register ตัวอย่างจากเซ็นเซอร์จริง (rs485-2, 2026-12-24): 0.7 m/s, 53 %, 26.0 °C, 1008 hPa
REGS = [7, 1, 0, 200, 530, 260, 549, 16, 17, 1008, 0, 175, 1, 12, 0, 1]
