"""
weather_calc.py — ฟังก์ชันคำนวณล้วน ๆ (ไม่มี I/O) ใช้ร่วมกันระหว่าง app.py, integrations และ tests

- dew_point / heat_index / heat_level       ดัชนีความร้อน (NOAA) + ระดับเตือนแบบกรมอนามัย
- thai_aqi                                   AQI ไทย (ประกาศ คพ. 2566) จาก PM2.5 / PM10 เฉลี่ย 24 ชม.
- pressure_trend                             แนวโน้มความกดอากาศ 3 ชม. -> พยากรณ์อย่างง่าย
- rain_total                                 ฝนจากค่าสะสม (รองรับตัวนับรีเซ็ต)
- wind_rose                                  ความถี่ลมแยก 16 ทิศ x ช่วงความเร็ว
- apply_calibration / derive                 ปรับค่าเพี้ยน + ค่าคำนวณเพิ่ม
"""
import math

# ---------------------------------------------------------------- heat
def dew_point(t, rh):
    """จุดน้ำค้าง (Magnus formula) °C"""
    if t is None or not rh or rh <= 0:
        return None
    a, b = 17.62, 243.12
    g = math.log(rh / 100.0) + a * t / (b + t)
    return round(b * g / (a - g), 1)


def heat_index(t, rh):
    """ดัชนีความร้อน / รู้สึกเหมือน (NOAA Rothfusz) °C — ต่ำกว่า 27°C คืนค่าอุณหภูมิเดิม"""
    if t is None or rh is None:
        return None
    if t < 27:
        return round(t, 1)
    f = t * 9 / 5 + 32
    hi = (-42.379 + 2.04901523 * f + 10.14333127 * rh - 0.22475541 * f * rh
          - 6.83783e-3 * f * f - 5.481717e-2 * rh * rh + 1.22874e-3 * f * f * rh
          + 8.5282e-4 * f * rh * rh - 1.99e-6 * f * f * rh * rh)
    return round((hi - 32) * 5 / 9, 1)


# ระดับดัชนีความร้อน (ตามเกณฑ์ NOAA ที่กรมอนามัย/กรมอุตุฯ ใช้สื่อสาร)
HEAT_LEVELS = [  # (ต่ำสุด °C, key, color)
    (54, "heat_extreme", "#be4bdb"),
    (41, "heat_danger", "#fa5252"),
    (32, "heat_warning", "#fd7e14"),
    (27, "heat_caution", "#fab005"),
    (-99, "heat_normal", "#40c057"),
]


def heat_level(hi):
    if hi is None:
        return None
    for lo, key, color in HEAT_LEVELS:
        if hi >= lo:
            return {"key": key, "color": color}
    return None


# ---------------------------------------------------------------- Thai AQI (คพ. 2566)
# ช่วงความเข้มข้นเฉลี่ย 24 ชม. -> ช่วง AQI  (I_low, I_high, C_low, C_high)
AQI_PM25 = [(0, 25, 0.0, 15.0), (26, 50, 15.1, 25.0), (51, 100, 25.1, 37.5), (101, 200, 37.6, 75.0)]
AQI_PM10 = [(0, 25, 0, 50), (26, 50, 51, 80), (51, 100, 81, 120), (101, 200, 121, 180)]
AQI_LEVELS = [  # (AQI สูงสุดของระดับ, key, color)
    (25, "aqi_excellent", "#3bc9db"),
    (50, "aqi_good", "#40c057"),
    (100, "aqi_moderate", "#fab005"),
    (200, "aqi_unhealthy_start", "#fd7e14"),
    (10 ** 9, "aqi_unhealthy", "#fa5252"),
]


def _sub_index(c, table):
    if c is None:
        return None
    c = max(0.0, float(c))
    for il, ih, cl, ch in table:
        if c <= ch:
            if c < cl:            # ช่องว่างระหว่างช่วง (เช่น 15.05) ปัดเข้าช่วงนี้
                c = cl
            return round((ih - il) / (ch - cl) * (c - cl) + il)
    # เกินช่วงสุดท้าย: ต่อเส้นตรงจากช่วงบนสุด (> 200)
    il, ih, cl, ch = table[-1]
    return round((ih - il) / (ch - cl) * (c - cl) + il)


def thai_aqi(pm25_24h=None, pm10_24h=None):
    """AQI ไทยจากค่าเฉลี่ย 24 ชม. -> {aqi, key, color, main} หรือ None"""
    subs = {}
    if pm25_24h is not None:
        subs["pm25"] = _sub_index(pm25_24h, AQI_PM25)
    if pm10_24h is not None:
        subs["pm10"] = _sub_index(pm10_24h, AQI_PM10)
    if not subs:
        return None
    main = max(subs, key=subs.get)
    aqi = subs[main]
    for top, key, color in AQI_LEVELS:
        if aqi <= top:
            return {"aqi": aqi, "key": key, "color": color, "main": main, "sub": subs}
    return None


# ---------------------------------------------------------------- pressure trend
def pressure_trend(samples):
    """samples: [(epoch_seconds, hPa), ...] ช่วง ~3 ชม.
    -> {delta_3h, trend, key} โดยประมาณค่า 3 ชม. ด้วย linear regression"""
    pts = [(t, p) for t, p in samples if p is not None]
    if len(pts) < 6:
        return None
    span = pts[-1][0] - pts[0][0]
    if span < 3600:               # ต้องมีข้อมูลอย่างน้อย 1 ชม.
        return None
    n = len(pts)
    mt = sum(t for t, _ in pts) / n
    mp = sum(p for _, p in pts) / n
    den = sum((t - mt) ** 2 for t, _ in pts)
    if den == 0:
        return None
    slope = sum((t - mt) * (p - mp) for t, p in pts) / den   # hPa / s
    d3 = round(slope * 3 * 3600, 1)
    if d3 <= -3.0:
        trend, key = "falling_fast", "fc_storm"
    elif d3 <= -1.0:
        trend, key = "falling", "fc_rain"
    elif d3 < 1.0:
        trend, key = "steady", "fc_steady"
    elif d3 < 3.0:
        trend, key = "rising", "fc_fair"
    else:
        trend, key = "rising_fast", "fc_clearing"
    return {"delta_3h": d3, "trend": trend, "key": key, "hours": round(span / 3600, 1)}


# ---------------------------------------------------------------- rain
def rain_total(values):
    """ฝนจากลำดับค่าสะสม: รวมผลต่างที่เป็นบวก ถ้าค่าลดลง = ตัวนับรีเซ็ต -> นับค่าใหม่จาก 0"""
    total, prev = 0.0, None
    for v in values:
        if v is None:
            continue
        if prev is not None:
            d = v - prev
            if d > 0:
                total += d
            elif d < 0:
                total += v
        prev = v
    return round(total, 1)


# ---------------------------------------------------------------- wind rose
WIND_BINS = [0.5, 2, 4, 6, 8]          # m/s: calm<0.5, 0.5-2, 2-4, 4-6, 6-8, >=8
WIND_BIN_LABELS = ["<0.5", "0.5–2", "2–4", "4–6", "6–8", "≥8"]
DIRS16 = ["N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"]


def wind_rose(pairs):
    """pairs: [(speed m/s, dir °), ...] -> {bins, dirs, pct[16][6], calm_pct, n}"""
    counts = [[0] * (len(WIND_BINS) + 1) for _ in range(16)]
    n = 0
    for sp, d in pairs:
        if sp is None or d is None:
            continue
        b = sum(1 for edge in WIND_BINS if sp >= edge)
        counts[int(((d % 360) + 11.25) // 22.5) % 16][b] += 1
        n += 1
    pct = [[round(c * 100 / n, 2) if n else 0 for c in row] for row in counts]
    calm = round(sum(row[0] for row in counts) * 100 / n, 1) if n else 0
    return {"bins": WIND_BIN_LABELS, "dirs": DIRS16, "pct": pct, "calm_pct": calm, "n": n}


# ---------------------------------------------------------------- calibration + derived
def apply_calibration(values, cal):
    """cal: {field: {"factor": f, "offset": o}} -> ค่าใหม่ = ค่า * factor + offset"""
    if not cal:
        return dict(values)
    out = dict(values)
    for k, c in cal.items():
        if k in out and isinstance(out[k], (int, float)) and isinstance(c, dict):
            f = float(c.get("factor", 1) or 1)
            o = float(c.get("offset", 0) or 0)
            out[k] = round(out[k] * f + o, 3)
    return out


DERIVED_META = [
    {"name": "heat_index_c", "label": {"th": "ดัชนีความร้อน (รู้สึกเหมือน)", "en": "Heat index (feels like)",
                                       "zh": "酷热指数（体感）"}, "unit": "°C", "decimals": 1, "color": "#e76624"},
    {"name": "dew_point_c", "label": {"th": "จุดน้ำค้าง", "en": "Dew point", "zh": "露点"},
     "unit": "°C", "decimals": 1, "color": "#00a888"},
]


def derive(values):
    """เพิ่มค่าคำนวณ: heat_index_c, dew_point_c (ถ้ามี temperature_c + humidity)"""
    t, rh = values.get("temperature_c"), values.get("humidity")
    out = dict(values)
    if isinstance(t, (int, float)) and isinstance(rh, (int, float)):
        out["heat_index_c"] = heat_index(t, rh)
        out["dew_point_c"] = dew_point(t, rh)
    return out


def version_tuple(v):
    """'2.8.0' -> (2, 8, 0) สำหรับเทียบเวอร์ชัน firmware"""
    out = []
    for part in str(v or "0").split("."):
        num = "".join(ch for ch in part if ch.isdigit())
        out.append(int(num) if num else 0)
    return tuple(out)
