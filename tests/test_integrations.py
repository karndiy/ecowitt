from integrations import Uploader

OBS = {"temperature_c": 30.0, "dew_point_c": 24.0, "humidity": 70.0, "wind_speed_ms": 2.0, "wind_dir_deg": 180,
       "pressure_hpa": 1008.0, "rain_1h_mm": 2.54, "rain_today_mm": 25.4, "solar_wm2": 500, "pm25": 20}


def test_wu_params_units():
    p = Uploader.wu_params(OBS, "IBKK1", "key")
    assert p["tempf"] == 86.0 and p["windspeedmph"] == 4.5 and p["baromin"] == 29.766
    assert p["rainin"] == 0.1 and p["dailyrainin"] == 1.0 and p["AqPM2.5"] == 20
    assert p["action"] == "updateraw" and p["dateutc"] == "now"


def test_windy_params_units():
    p = Uploader.windy_params(OBS, "abc")
    assert p["temp"] == 30.0 and p["pressure"] == 100800 and p["precip"] == 2.54 and p["wind"] == 2.0
    assert "pm25" not in p


def test_uploader_disabled_without_credentials():
    u = Uploader(lambda: OBS)
    assert u.wu is None and u.windy is None
