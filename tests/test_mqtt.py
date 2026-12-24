"""MQTT: แยก topic / ส่งเข้า ingest / LWT / คำสั่ง (ใช้ client ปลอม ไม่ต้องมี broker)
และทดสอบกับ mosquitto จริงถ้ามีในเครื่อง"""
import json
import shutil
import socket
import subprocess
import time

import pytest

from conftest import REGS
from integrations import MqttBridge


class FakeClient:
    def __init__(self):
        self.published, self.subscribed = [], []

    def username_pw_set(self, u, p): self.auth = (u, p)
    def will_set(self, *a, **k): self.will = a
    def reconnect_delay_set(self, *a): pass
    def connect_async(self, *a, **k): pass
    def loop_start(self): pass
    def subscribe(self, t): self.subscribed.append(t)

    def publish(self, topic, payload=None, retain=False):
        self.published.append((topic, payload, retain))
        return type("Info", (), {"rc": 0})()


def make_bridge(**cb):
    c = FakeClient()
    b = MqttBridge("broker.local", "u", "p", "ecowitt", client=c, **cb)
    b._on_connect(c, None, {}, 0)
    return b, c


def test_connect_subscribes_and_announces_online():
    b, c = make_bridge()
    assert b.connected and set(c.subscribed) == {"ecowitt/+/raw", "ecowitt/+/status", "ecowitt/+/event"}
    assert ("ecowitt/server/status", "online", True) in c.published


def test_topic_routing():
    got = []
    b, _ = make_bridge(on_raw=lambda d, x: got.append(("raw", d, x)), on_status=lambda d, x: got.append(("st", d, x)),
                       on_event=lambda d, x: got.append(("ev", d, x)))
    b.handle("ecowitt/rs485-2/raw", json.dumps({"start": 500, "regs": [1]}).encode())
    b.handle("ecowitt/rs485-2/status", b"offline")
    b.handle("ecowitt/rs485-2/event", b'{"cmd":"read","ok":true}')
    b.handle("other/rs485-2/raw", b"{}")                # prefix อื่น: ไม่สนใจ
    b.handle("ecowitt/rs485-2/raw", b"not json")        # ข้อมูลเสีย: นับ bad ไม่ล่ม
    assert got[0] == ("raw", "rs485-2", {"start": 500, "regs": [1], "device": "rs485-2"})
    assert got[1] == ("st", "rs485-2", "offline") and got[2][0] == "ev"
    assert len(got) == 3 and b.stats["bad"] == 1


def test_send_cmd():
    b, c = make_bridge()
    assert b.send_cmd("rs485-2", "read") and c.published[-1][:2] == ("ecowitt/rs485-2/cmd", "read")
    b.connected = False
    assert not b.send_cmd("rs485-2", "read")


def test_mqtt_raw_goes_through_ingest(server):
    A, c = server
    b, fake = make_bridge(on_raw=A.on_mqtt_raw, on_status=A.on_mqtt_status, on_event=A.on_mqtt_event)
    A.mqtt = b
    b.handle("ecowitt/rs485-2/raw", json.dumps({"start": 500, "regs": REGS, "fw": "2.9.0"}).encode())
    latest = A.rs485_latest["rs485-2"]
    assert latest["via"] == "mqtt" and latest["values"]["temperature_c"] == 26.0
    # server ส่งค่าที่แปลงแล้วออกไปที่ state topic
    assert any(t == "ecowitt/rs485-2/state" for t, *_ in fake.published)
    # LWT offline -> ขาดการติดต่อทันที
    b.handle("ecowitt/rs485-2/status", b"offline")
    assert A.device_online["rs485-2"] is False
    dev = c.get("/api/devices").json["devices"][0]
    assert dev["via"] == "mqtt" and dev["mqtt"]["status"] == "offline"
    b.handle("ecowitt/rs485-2/event", b'{"cmd":"info","ok":true,"msg":"fw 2.9.0"}')
    assert c.get("/api/devices").json["devices"][0]["mqtt"]["event"]["msg"] == "fw 2.9.0"
    A.mqtt = None


def test_command_api(server):
    A, c = server
    assert c.post("/api/devices/rs485-2/cmd", json={"cmd": "read"}).status_code == 400     # ไม่ได้รัน --mqtt
    b, fake = make_bridge()
    A.mqtt = b
    assert c.post("/api/devices/rs485-2/cmd", json={"cmd": "read"}).json["ok"]
    assert fake.published[-1][:2] == ("ecowitt/rs485-2/cmd", "read")
    assert c.post("/api/devices/rs485-2/cmd", json={"cmd": "interval 30"}).json["ok"]
    assert c.post("/api/devices/rs485-2/cmd", json={"cmd": "rm -rf"}).status_code == 400
    assert c.post("/api/devices/bad%2Fdev/cmd", json={"cmd": "read"}).status_code in (400, 404)
    A.cfg.admin_token = "adm"
    assert c.post("/api/devices/rs485-2/cmd", json={"cmd": "read"}).status_code == 403
    A.mqtt = None


def _free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


@pytest.mark.skipif(not shutil.which("mosquitto"), reason="mosquitto not installed")
def test_real_broker_roundtrip(server, tmp_path):
    pytest.importorskip("paho.mqtt.client")
    import paho.mqtt.client as mqtt
    A, c = server
    port = _free_port()
    conf = tmp_path / "m.conf"
    conf.write_text(f"listener {port} 127.0.0.1\nallow_anonymous true\n")
    broker = subprocess.Popen(["mosquitto", "-c", str(conf)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        # รอจน broker เปิดพอร์ตจริง (เครื่อง CI อาจช้า)
        for _ in range(100):
            if broker.poll() is not None:
                pytest.skip("mosquitto exited: " + broker.stderr.read().decode(errors="replace")[:200])
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        A.mqtt = MqttBridge(f"127.0.0.1:{port}", prefix="ecowitt", on_raw=A.on_mqtt_raw,
                            on_status=A.on_mqtt_status, on_event=A.on_mqtt_event)
        for _ in range(150):
            if A.mqtt.connected:
                break
            time.sleep(0.1)
        assert A.mqtt.connected
        time.sleep(0.3)
        # ESP จำลอง: ส่ง raw ทาง broker แล้วรอรับคำสั่ง
        esp = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        cmds = []
        esp.on_message = lambda cl, u, m: cmds.append(m.payload.decode())
        esp.connect("127.0.0.1", port)
        esp.subscribe("ecowitt/esp-x/cmd")
        esp.loop_start()
        time.sleep(0.3)
        esp.publish("ecowitt/esp-x/raw", json.dumps({"start": 500, "regs": REGS}))
        for _ in range(100):
            if "esp-x" in A.rs485_latest:
                break
            time.sleep(0.1)
        assert A.rs485_latest["esp-x"]["values"]["humidity"] == 53.0
        assert c.post("/api/devices/esp-x/cmd", json={"cmd": "info"}).json["ok"]
        for _ in range(30):
            if cmds:
                break
            time.sleep(0.1)
        assert cmds == ["info"]
        esp.loop_stop()
        esp.disconnect()
    finally:
        if A.mqtt:
            A.mqtt.c.loop_stop()
            A.mqtt.c.disconnect()
        A.mqtt = None
        broker.terminate()
