import pytest

import weather_calc as wc


def test_dew_point_known_value():
    assert wc.dew_point(30, 70) == pytest.approx(23.9, abs=0.2)
    assert wc.dew_point(25, None) is None
    assert wc.dew_point(25, 0) is None


def test_heat_index_below_threshold_returns_temp():
    assert wc.heat_index(26.0, 90) == 26.0


def test_heat_index_noaa_reference():
    # NOAA table: 90 °F, 70 % -> 105 °F (40.6 °C)
    assert wc.heat_index((90 - 32) * 5 / 9, 70) == pytest.approx(40.6, abs=0.6)


@pytest.mark.parametrize("hi,key", [(26, "heat_normal"), (30, "heat_caution"), (35, "heat_warning"),
                                    (45, "heat_danger"), (60, "heat_extreme")])
def test_heat_level(hi, key):
    assert wc.heat_level(hi)["key"] == key


@pytest.mark.parametrize("pm25,aqi,key", [(0, 0, "aqi_excellent"), (15, 25, "aqi_excellent"), (25, 50, "aqi_good"),
                                          (37.5, 100, "aqi_moderate"), (75, 200, "aqi_unhealthy_start"),
                                          (100, 266, "aqi_unhealthy")])
def test_thai_aqi_pm25_breakpoints(pm25, aqi, key):
    r = wc.thai_aqi(pm25, None)
    assert r["aqi"] == aqi and r["key"] == key and r["main"] == "pm25"


def test_thai_aqi_takes_worst_pollutant():
    r = wc.thai_aqi(10, 150)
    assert r["main"] == "pm10" and r["aqi"] > 100


def test_thai_aqi_none():
    assert wc.thai_aqi() is None


def test_rain_total_with_counter_reset():
    # ตาม CLAUDE.md: 100.0 -> 101.5 -> 0.3 (reset) -> 0.8 = 2.3 mm
    assert wc.rain_total([100.0, 101.5, 0.3, 0.8]) == 2.3
    assert wc.rain_total([None, 5, None, 5.4]) == 0.4


def test_pressure_trend():
    t0 = 1_766_000_000
    falling = [(t0 + i * 600, 1010 - i * 0.2) for i in range(19)]      # -0.2 hPa / 10 min = -3.6 / 3 h
    assert wc.pressure_trend(falling)["key"] == "fc_storm"
    steady = [(t0 + i * 600, 1008 + (i % 2) * 0.1) for i in range(19)]
    assert wc.pressure_trend(steady)["key"] == "fc_steady"
    assert wc.pressure_trend(falling[:3]) is None                      # ข้อมูลไม่พอ


def test_wind_rose_bins_and_directions():
    r = wc.wind_rose([(0.2, 0), (1.0, 0), (3.0, 90), (9.0, 350), (None, 10)])
    assert r["n"] == 4 and r["calm_pct"] == 25.0
    assert r["pct"][0][1] == 25.0           # N, 0.5–2
    assert r["pct"][4][2] == 25.0           # E, 2–4
    assert r["pct"][0][5] == 25.0           # 350° -> N, ≥8


def test_calibration_and_derive():
    out = wc.derive(wc.apply_calibration({"temperature_c": 30.0, "humidity": 60.0},
                                         {"temperature_c": {"factor": 1, "offset": -0.5}}))
    assert out["temperature_c"] == 29.5
    assert out["heat_index_c"] > 29.5 and out["dew_point_c"] < 29.5


def test_version_tuple():
    assert wc.version_tuple("2.10.0") > wc.version_tuple("2.9.9")
    assert wc.version_tuple("demo") == (0,)
