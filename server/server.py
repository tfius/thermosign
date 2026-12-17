#!/usr/bin/env python3
"""ThermoSign server (temporary, runs on the Mac on the same Wi-Fi).

    python3 server/server.py [--port 8080]

Device API
  GET  /api/config?id=ID&lang=en|sl|zh   {"now","messages","message","rev","settings","location","weather","sky"}
                           messages = the message list in that language (max 10, the device picks at random)
                           message  = one random pick (for older firmware)
                           settings = this device's settings backup, or null if unknown
  POST /api/settings       {"id","settings"} -> {"rev","settings"}   (device uploads a change)
  POST /api/readings       reading/event JSON from the device
  POST /api/visitors       {"id","period":"day|week|month","key","count","final"}  (finished periods)
  POST /api/ads            {"id","text","source","audience","duration_ms","at"}  (proof of play)

Weather (current + sunrise/sunset) comes from Open-Meteo for each device's location (set on the
dashboard, default Ljubljana), refreshed every 10 minutes; the moon phase is computed here.

settings = {"setpoint","temp_min","temp_max","pin","log_ip","msg_ip","thermo_ip"}
setpoint/temp_min/temp_max/pin can also be changed here (web or API); the device adopts them
on its next poll. The *_ip fields are device-owned: kept as a backup, never pushed back.

Other
  GET  /                   dashboard
  GET  /api/readings       all readings
  GET  /api/state          messages + all devices
  POST /api/device         {"id", any of setpoint/temp_min/temp_max/pin}
  POST /api/messages       {"messages":[...], "messages_sl":[...], "messages_zh":[...], "default_message":"..."}

Data: server/state.json (messages, devices), server/readings.jsonl (readings and events).
"""
import argparse
import html
import json
import random
import socket
import threading
import math
import time
import urllib.parse
import urllib.request
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

HERE = Path(__file__).parent
STATE_FILE = HERE / "state.json"
DATA_FILE = HERE / "readings.jsonl"
ADS_FILE = HERE / "ads.jsonl"  # every ad play (proof of play)

SETPOINT_MIN, SETPOINT_MAX = 5.0, 35.0
MAX_DEVICE_MESSAGES = 10  # the device keeps at most this many
DEFAULT_STATE = {
    "default_message": "Welcome To Mu",
    "messages": [
        "Today 10% off for Duo 300mb Vitamins",
        "Fresh coffee 2 for 1 until noon",
        "Happy hour 17-19h: all smoothies only 3 EUR",
        "Weekend sale: winter jackets -30%",
        "New: protein bars, now 1.99 EUR",
        "Ask about ThermoSign smart displays at the counter",
    ],
    "devices": {},
}
SHARED_KEYS = ("setpoint", "temp_min", "temp_max", "pin", "show_visitors", "visitor_sound", "show_thermostat",
               "show_humidity", "language")
LANGUAGES = {"en": "English", "sl": "Slovenščina", "zh": "中文"}
MSG_KEYS = {"en": "messages", "sl": "messages_sl", "zh": "messages_zh"}  # message list per language
DEFAULT_LOCATION = {"name": "Ljubljana", "lat": 46.0569, "lon": 14.5058}
IP_KEYS = ("log_ip", "msg_ip", "thermo_ip", "tz_min", "dst", "wifi_ssid")  # device-owned: backup only

lock = threading.Lock()


# ---------------- storage ----------------

def load_state():
    try:
        state = json.loads(STATE_FILE.read_text())
    except (FileNotFoundError, json.JSONDecodeError):
        state = {}
    state = {**DEFAULT_STATE, "messages_sl": [], "messages_zh": [], **state}
    for k in ("setpoint", "setpoint_rev", "temp_min", "temp_max"):  # pre-per-device format
        state.pop(k, None)
    return state


def save_state(state):
    tmp = STATE_FILE.with_suffix(".tmp")
    tmp.write_text(json.dumps(state, indent=2))
    tmp.replace(STATE_FILE)


def append_record(rec):
    with DATA_FILE.open("a") as f:
        f.write(json.dumps(rec) + "\n")


def load_records(limit=None):
    if not DATA_FILE.exists():
        return []
    out = []
    for line in DATA_FILE.read_text().splitlines():
        try:
            out.append(json.loads(line))
        except json.JSONDecodeError:
            pass
    return out[-limit:] if limit else out


def now_iso():
    return datetime.now().isoformat(timespec="seconds")


# ---------------- settings ----------------

def num_or_none(v):
    if v is None:
        return None
    if isinstance(v, (int, float)):
        return round(float(v), 1)
    v = str(v).strip().replace(",", ".")
    return round(float(v), 1) if v else None


def clean_settings(new, old=None):
    """Validate shared settings (merged over @old); raises ValueError."""
    out = dict(old or {})
    for k in SHARED_KEYS:
        if k in new:
            out[k] = new[k]
    sp = num_or_none(out.get("setpoint"))
    if sp is None:
        raise ValueError("setpoint is required")
    out["setpoint"] = round(min(SETPOINT_MAX, max(SETPOINT_MIN, sp)) * 2) / 2  # 0.5 °C steps
    out["temp_min"] = num_or_none(out.get("temp_min"))
    out["temp_max"] = num_or_none(out.get("temp_max"))
    if out["temp_min"] is not None and out["temp_max"] is not None and out["temp_min"] >= out["temp_max"]:
        raise ValueError("alarm 'below' must be lower than 'above'")
    for key in ("show_visitors", "visitor_sound", "show_thermostat", "show_humidity"):
        sv = out.get(key, True)
        out[key] = sv if isinstance(sv, bool) else str(sv).lower() in ("1", "true", "on", "yes")
    if out.get("language") not in LANGUAGES:
        out["language"] = "en"
    pin = str(out.get("pin") or "0000").strip()
    if not (len(pin) == 4 and pin.isdigit()):
        raise ValueError("PIN must be 4 digits")
    out["pin"] = pin
    for k in IP_KEYS:
        if k in new:
            out[k] = new[k] if k in ("tz_min", "dst") else str(new[k])[:32]
    return out


def update_device(dev_id, new, source):
    """Store settings for @dev_id; bumps its revision. Returns the device record."""
    dev_id = str(dev_id or "").strip()[:40]
    if not dev_id:
        raise ValueError("device id missing")
    with lock:
        state = load_state()
        dev = state["devices"].get(dev_id, {"rev": 0, "settings": None})
        if source != "device":  # web/API may not touch device-owned addresses
            new = {k: v for k, v in new.items() if k in SHARED_KEYS}
        dev["settings"] = clean_settings(new, dev.get("settings"))
        dev["rev"] = dev.get("rev", 0) + 1
        dev["updated_by"] = source
        dev["updated_at"] = now_iso()
        state["devices"][dev_id] = dev
        save_state(state)
    s = dev["settings"]
    print(f"{now_iso()}  settings {dev_id} rev {dev['rev']} from {source}: set={s['setpoint']} "
          f"min={s['temp_min']} max={s['temp_max']}", flush=True)
    append_record({"received_at": now_iso(), "id": dev_id, "reason": f"settings_{source}",
                   "setpoint": s["setpoint"]})
    return dev


def update_messages(changes):
    with lock:
        state = load_state()
        for key in MSG_KEYS.values():
            if key in changes:
                msgs = changes[key]
                if isinstance(msgs, str):
                    msgs = msgs.splitlines()
                state[key] = [m.strip()[:150] for m in msgs if m.strip()]
        if "default_message" in changes:
            state["default_message"] = (str(changes["default_message"]).strip()
                                        or DEFAULT_STATE["default_message"])[:150]
        save_state(state)
        return state


# ---------------- weather / sky ----------------

WMO = {0: "Clear", 1: "Mostly clear", 2: "Partly cloudy", 3: "Overcast", 45: "Fog", 48: "Rime fog",
       51: "Light drizzle", 53: "Drizzle", 55: "Heavy drizzle", 56: "Freezing drizzle", 57: "Freezing drizzle",
       61: "Light rain", 63: "Rain", 65: "Heavy rain", 66: "Freezing rain", 67: "Freezing rain",
       71: "Light snow", 73: "Snow", 75: "Heavy snow", 77: "Snow grains", 80: "Rain showers",
       81: "Rain showers", 82: "Violent showers", 85: "Snow showers", 86: "Snow showers",
       95: "Thunderstorm", 96: "Thunderstorm, hail", 99: "Thunderstorm, hail"}
weather_cache = {}  # (lat, lon) -> {"at": ts, "weather": {...}, "sun": {...}}


def http_json(url, timeout=6):
    req = urllib.request.Request(url, headers={"User-Agent": "ThermoSign/1.0"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read())


def geocode(name):
    q = urllib.parse.urlencode({"name": name, "count": 1, "language": "en"})
    res = http_json("https://geocoding-api.open-meteo.com/v1/search?" + q).get("results") or []
    if not res:
        raise ValueError(f"location '{name}' not found")
    r = res[0]
    return {"name": r["name"], "lat": round(r["latitude"], 4), "lon": round(r["longitude"], 4)}


def fetch_weather(loc):
    q = urllib.parse.urlencode({
        "latitude": loc["lat"], "longitude": loc["lon"], "timezone": "auto", "forecast_days": 1,
        "current": "temperature_2m,weather_code,wind_speed_10m,wind_direction_10m,is_day",
        "daily": "sunrise,sunset"})
    d = http_json("https://api.open-meteo.com/v1/forecast?" + q)
    c = d["current"]
    weather = {"temp": round(c["temperature_2m"], 1), "text": WMO.get(c["weather_code"], "Weather"),
               "wind": round(c["wind_speed_10m"]), "is_day": bool(c.get("is_day", 1)), "code": c["weather_code"],
               "dir": ["N", "NE", "E", "SE", "S", "SW", "W", "NW"][round(c.get("wind_direction_10m", 0) / 45) % 8]}
    rise, sset = d["daily"]["sunrise"][0], d["daily"]["sunset"][0]  # local "YYYY-MM-DDTHH:MM"
    rs, ss = datetime.fromisoformat(rise), datetime.fromisoformat(sset)
    day_min = int((ss - rs).total_seconds() // 60)
    sun = {"sunrise": rise[11:16], "sunset": sset[11:16], "day_len": f"{day_min // 60} h {day_min % 60:02d} min"}
    return weather, sun


def moon(now=None):
    """Moon phase from the mean synodic month (good to a few hours): phase 0 = new, 0.5 = full."""
    now = now or time.time()
    synodic = 29.530588853
    ref_new = datetime(2000, 1, 6, 18, 14, tzinfo=timezone.utc).timestamp()
    phase = ((now - ref_new) / 86400 / synodic) % 1.0
    illum = round((1 - math.cos(2 * math.pi * phase)) / 2 * 100)
    names = ["New moon", "Waxing crescent", "First quarter", "Waxing gibbous",
             "Full moon", "Waning gibbous", "Last quarter", "Waning crescent"]
    return {"phase": round(phase, 3), "illum": illum, "name": names[int((phase * 8) + 0.5) % 8]}


def weather_loop():
    """Refresh weather for every device location every 10 minutes."""
    while True:
        state = load_state()
        locs = {(d.get("location") or DEFAULT_LOCATION)["name"]: d.get("location") or DEFAULT_LOCATION
                for d in state["devices"].values()} or {DEFAULT_LOCATION["name"]: DEFAULT_LOCATION}
        for loc in locs.values():
            key = (loc["lat"], loc["lon"])
            try:
                w, sun = fetch_weather(loc)
                weather_cache[key] = {"at": time.time(), "weather": w, "sun": sun}
                print(f"{now_iso()}  weather {loc['name']}: {w['temp']} °C {w['text']}, "
                      f"sun {sun['sunrise']}-{sun['sunset']}", flush=True)
            except Exception as e:  # offline: keep the last values
                print(f"{now_iso()}  weather {loc['name']} failed: {e}", flush=True)
        time.sleep(600)


def device_location(dev):
    return (dev or {}).get("location") or DEFAULT_LOCATION


def device_config(state, dev_id, lang=None):
    dev = state["devices"].get(dev_id)
    if lang not in MSG_KEYS:  # an older device: its language setting
        lang = ((dev or {}).get("settings") or {}).get("language", "en")
    msgs = state.get(MSG_KEYS.get(lang, "messages")) or []
    # an empty list: the default message (the device shows its own greeting in its language)
    return {
        "now": int(time.time()),
        "messages": msgs[:MAX_DEVICE_MESSAGES] or [state["default_message"]],
        "message": random.choice(msgs) if msgs else state["default_message"],
        "rev": dev["rev"] if dev else 0,
        "settings": dev["settings"] if dev else None,
        **sky_config(dev),
    }


def sky_config(dev):
    loc = device_location(dev)
    cached = weather_cache.get((loc["lat"], loc["lon"]))
    out = {"location": loc["name"], "lat": loc["lat"], "lon": loc["lon"], "weather": None, "sky": {"moon": moon()}}
    if cached and time.time() - cached["at"] < 3 * 3600:
        out["weather"] = cached["weather"]
        out["sky"].update(cached["sun"])
    return out


def set_location(dev_id, name):
    loc = geocode(name.strip())
    with lock:
        state = load_state()
        dev = state["devices"].setdefault(dev_id, {"rev": 0, "settings": None})
        dev["location"] = loc
        save_state(state)
    threading.Thread(target=lambda: refresh_one(loc), daemon=True).start()
    return loc


def refresh_one(loc):
    try:
        w, sun = fetch_weather(loc)
        weather_cache[(loc["lat"], loc["lon"])] = {"at": time.time(), "weather": w, "sun": sun}
    except Exception as e:
        print(f"{now_iso()}  weather {loc['name']} failed: {e}", flush=True)


def store_ad(req):
    text = str(req.get("text") or "")[:200]
    if not text:
        raise ValueError("ad text missing")
    at = req.get("at")
    rec = {"received_at": now_iso(), "id": str(req.get("id") or "")[:40], "text": text,
           "source": str(req.get("source") or ""), "audience": bool(req.get("audience")),
           "duration_ms": int(req.get("duration_ms") or 0),
           "at": datetime.fromtimestamp(at).isoformat(timespec="seconds") if at else None}
    with lock:
        with ADS_FILE.open("a") as f:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
    print(f"{now_iso()}  {rec['id']}  ad ({rec['source']}, {'audience' if rec['audience'] else 'nobody'}): "
          f"{text}", flush=True)


def ad_stats():
    """Per message: plays, plays with someone in front, last play."""
    stats = {}
    if ADS_FILE.exists():
        for line in ADS_FILE.read_text().splitlines():
            try:
                r = json.loads(line)
            except json.JSONDecodeError:
                continue
            s = stats.setdefault(r["text"], {"shown": 0, "audience": 0, "tap": 0, "last": ""})
            s["shown"] += 1
            s["audience"] += 1 if r.get("audience") else 0
            s["tap"] += 1 if r.get("source") == "tap" else 0
            s["last"] = max(s["last"], r.get("at") or r.get("received_at", ""))
    return stats


def ads_html():
    stats = ad_stats()
    if not stats:
        return "<p class=muted>No ad has been played yet.</p>"
    rows = "".join(
        f"<tr><td>{html.escape(t)}</td><td class=n>{s['shown']}</td><td class=n>{s['audience']}</td>"
        f"<td class=n>{round(100 * s['audience'] / s['shown'])} %</td><td class=n>{s['tap']}</td>"
        f"<td>{html.escape(s['last'])}</td></tr>"
        for t, s in sorted(stats.items(), key=lambda kv: -kv[1]["shown"]))
    return ("<div class=wrap><table><tr><th>Message</th><th>Plays</th><th>With someone</th><th>Share</th>"
            "<th>By tap</th><th>Last</th></tr>" + rows + "</table></div>")


def store_visitors(req):
    dev_id = str(req.get("id") or "")[:40]
    period, key, count = str(req.get("period")), str(req.get("key")), int(req.get("count", 0))
    if period not in ("day", "week", "month") or not dev_id:
        raise ValueError("bad visitors record")
    with lock:
        state = load_state()
        dev = state["devices"].setdefault(dev_id, {"rev": 0, "settings": None})
        dev.setdefault("visitors", {}).setdefault(period, {})[key] = count
        save_state(state)
    append_record({"received_at": now_iso(), "id": dev_id, "reason": f"visitors_{period}", "key": key,
                   "visitors": count})
    print(f"{now_iso()}  {dev_id}  visitors {period} {key}: {count}", flush=True)


def touch_device(dev_id):
    """Remember when a device last asked for config."""
    if not dev_id:
        return
    with lock:
        state = load_state()
        if dev_id in state["devices"]:
            state["devices"][dev_id]["last_seen"] = now_iso()
            save_state(state)


# ---------------- HTML ----------------

def fmt(v, unit=""):
    return "–" if v is None else f"{v}{unit}"


def latest_reading(records):
    for r in reversed(records):
        if r.get("temp") is not None:
            return r
    return None


def device_html(dev_id, dev, records):
    st = dev.get("settings") or {}
    mine = [r for r in records if r.get("id") == dev_id]
    last = latest_reading(mine)
    v = lambda x: "" if x is None else html.escape(str(x))
    if last:
        alarm = last.get("alarm", "none")
        alarm_txt = {"high": "TOO HOT", "low": "TOO COLD"}.get(alarm, "OK")
        cards = f"""
<div class=cards>
  <div class=card><div class=k>Temperature</div><div class="v big">{fmt(last.get('temp'), ' °C')}</div></div>
  <div class=card><div class=k>Humidity</div><div class=v>{fmt(last.get('humidity'), ' %')}</div></div>
  <div class=card><div class=k>Heating</div><div class=v>{'ON' if last.get('heating') else 'off'}</div></div>
  <div class=card><div class=k>Alarm</div><div class="v {'alarm' if alarm in ('high', 'low') else ''}">{alarm_txt}</div></div>
</div>"""
    else:
        cards = "<p class=muted>No readings from this device yet.</p>"
    return f"""
<section class=device>
  <h2>{html.escape(dev_id)}</h2>
  <p class=muted>Last seen {html.escape(dev.get('last_seen', 'never'))} ·
     settings rev {dev.get('rev', 0)}, changed by {html.escape(dev.get('updated_by', '?'))}
     at {html.escape(dev.get('updated_at', '?'))}</p>
  {cards}
  {visitors_html(dev, mine)}
  <form method=post action=/location class=inline>
    <input type=hidden name=id value="{v(dev_id)}">
    <label>Location (city)<input name=name value="{v(device_location(dev)['name'])}"></label>
    <button>Set location</button>
    <span class=muted>{weather_line(dev)}</span>
  </form>
  <form method=post action=/device>
    <input type=hidden name=id value="{v(dev_id)}">
    <div class=row>
      <label>Thermostat (°C)<input type=number name=setpoint step=0.5 min={SETPOINT_MIN} max={SETPOINT_MAX} value="{v(st.get('setpoint'))}"></label>
      <label>Alarm below (°C, empty = off)<input type=number name=temp_min step=0.5 value="{v(st.get('temp_min'))}"></label>
      <label>Alarm above (°C, empty = off)<input type=number name=temp_max step=0.5 value="{v(st.get('temp_max'))}"></label>
      <label>PIN<input name=pin inputmode=numeric pattern="[0-9]{{4}}" maxlength=4 value="{v(st.get('pin'))}"></label>
      <label>Visitor count on the sign<select name=show_visitors>
        <option value=true {'selected' if st.get('show_visitors', True) else ''}>shown</option>
        <option value=false {'' if st.get('show_visitors', True) else 'selected'}>hidden</option></select></label>
      <label>Thermostat chip<select name=show_thermostat>
        <option value=true {'selected' if st.get('show_thermostat', True) else ''}>shown</option>
        <option value=false {'' if st.get('show_thermostat', True) else 'selected'}>hidden</option></select></label>
      <label>Humidity<select name=show_humidity>
        <option value=true {'selected' if st.get('show_humidity', True) else ''}>shown</option>
        <option value=false {'' if st.get('show_humidity', True) else 'selected'}>hidden</option></select></label>
      <label>Language<select name=language>
        {"".join(f"<option value={k} {'selected' if st.get('language', 'en') == k else ''}>{n}</option>"
                 for k, n in LANGUAGES.items())}</select></label>
      <label>Sound on a new visitor<select name=visitor_sound>
        <option value=true {'selected' if st.get('visitor_sound', True) else ''}>on</option>
        <option value=false {'' if st.get('visitor_sound', True) else 'selected'}>off</option></select></label>
    </div>
    <p class=muted>Set on the device: Wi-Fi {v(st.get('wifi_ssid'))} · servers: log {v(st.get('log_ip'))} ·
       messages {v(st.get('msg_ip'))} · thermostat {v(st.get('thermo_ip'))}</p>
    <button>Save for this device</button>
  </form>
</section>"""


def visitors_html(dev, mine):
    today = next((r.get("visitors_today") for r in reversed(mine) if r.get("visitors_today") is not None), None)
    v = dev.get("visitors", {})
    def last(period, n):
        items = sorted(v.get(period, {}).items())[-n:]
        return ", ".join(f"{k}: {c}" for k, c in items) or "–"
    return (f"<p class=muted>Visitors today: <b>{fmt(today)}</b> · finished days: {html.escape(last('day', 7))}"
            f" · weeks: {html.escape(last('week', 4))} · months: {html.escape(last('month', 6))}</p>")


def weather_line(dev):
    sc = sky_config(dev)
    w, sky = sc["weather"], sc["sky"]
    if not w:
        return "weather: waiting for Open-Meteo…"
    return html.escape(f"{w['temp']} °C {w['text']}, sun {sky.get('sunrise')}–{sky.get('sunset')}, "
                       f"moon {sky['moon']['name'].lower()} {sky['moon']['illum']}%")


def live_html():
    records = load_records(300)
    rows = []
    for r in reversed(records[-200:]):
        reason = str(r.get("reason", ""))
        cls = "alarm" if reason.startswith("alarm_") and reason != "alarm_clear" else ""
        when = r.get("measured_at_iso") or r.get("received_at", "")
        rows.append(
            f"<tr class='{cls}'><td>{html.escape(when)}</td><td>{html.escape(str(r.get('id', '')))}</td>"
            f"<td>{html.escape(reason)}</td><td class=n>{html.escape(fmt(r.get('temp'), ' °C'))}</td>"
            f"<td class=n>{html.escape(fmt(r.get('humidity'), ' %'))}</td>"
            f"<td class=n>{html.escape(fmt(r.get('setpoint'), ' °C'))}</td>"
            f"<td>{'yes' if r.get('heating') else ''}</td><td>{'yes' if r.get('motion') else ''}</td></tr>")
    if not rows:
        return "<p class=muted>No readings yet. Tap the device screen to send one.</p>"
    return ("<div class=wrap><table><tr><th>Time</th><th>Device</th><th>Event</th><th>Temp</th><th>Humidity</th>"
            "<th>Setpoint</th><th>Heat</th><th>Motion</th></tr>" + "".join(rows) + "</table></div>")


def page_html(notice=""):
    s = load_state()
    v = lambda x: "" if x is None else html.escape(str(x))
    return f"""<!doctype html><html lang=en><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1">
<title>ThermoSign</title>
<style>
:root{{--bg:#fff;--fg:#14171a;--muted:#667085;--line:#e4e7ec;--card:#f7f8fa;--accent:#e8892c;--alarm:#d92d20}}
@media (prefers-color-scheme:dark){{:root{{--bg:#0f1115;--fg:#eceef1;--muted:#98a2b3;--line:#262a31;--card:#171a20}}}}
body{{font:15px/1.45 system-ui,sans-serif;margin:0;background:var(--bg);color:var(--fg)}}
main{{max-width:980px;margin:0 auto;padding:24px 16px}}
h1{{margin:0 0 4px}} h2{{margin:28px 0 10px;font-size:18px}}
.muted{{color:var(--muted)}}
.cards{{display:grid;grid-template-columns:repeat(auto-fit,minmax(180px,1fr));gap:12px}}
.card{{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:14px}}
.k{{color:var(--muted);font-size:13px}} .v{{font-size:22px;font-weight:600}} .big{{font-size:30px}}
.alarm{{color:var(--alarm)}} tr.alarm td{{color:var(--alarm)}}
.tag{{font-size:12px;font-weight:600;border:1px solid var(--line);border-radius:999px;padding:2px 8px;margin-left:6px;color:var(--muted)}}
.tag.heat{{background:var(--accent);border-color:var(--accent);color:#111}}
form{{display:grid;gap:14px;background:var(--card);border:1px solid var(--line);border-radius:12px;padding:16px}}
.row{{display:flex;gap:16px;flex-wrap:wrap}} label{{display:grid;gap:4px;font-size:13px;color:var(--muted)}}
input,textarea{{font:inherit;color:var(--fg);background:var(--bg);border:1px solid var(--line);border-radius:8px;padding:8px}}
input[type=number]{{width:110px}} textarea{{width:100%;box-sizing:border-box;min-height:110px}}
button{{font:inherit;font-weight:600;background:var(--accent);color:#111;border:0;border-radius:8px;padding:10px 16px;cursor:pointer;justify-self:start}}
table{{border-collapse:collapse;width:100%;font-size:14px}} td,th{{padding:6px 10px;border-bottom:1px solid var(--line);text-align:left;white-space:nowrap}}
td.n{{text-align:right;font-variant-numeric:tabular-nums}}
.wrap{{overflow-x:auto}} .device{{margin-top:28px;padding-top:4px;border-top:1px solid var(--line)}}
.device form{{margin-top:12px}} form.inline{{display:flex;flex-wrap:wrap;gap:12px;align-items:end}}
select{{font:inherit;color:var(--fg);background:var(--bg);border:1px solid var(--line);border-radius:8px;padding:8px}} .notice{{background:var(--card);border-left:4px solid var(--accent);padding:8px 12px;margin:12px 0}}
</style>
<main>
<h1>ThermoSign</h1>
{f'<div class=notice>{html.escape(notice)}</div>' if notice else ''}
{''.join(device_html(k, d, load_records(300)) for k, d in s['devices'].items())
  or '<p class=muted>No device has connected yet.</p>'}

<h2>Messages</h2>
<form method=post action=/messages>
  <p class=muted>One per line (max 10 reach the device). A random one scrolls by when the screen wakes up,
    and after a full round of views when you tap. Each device gets the list of its language; an empty
    list shows the greeting in that language. Chinese: only the characters in tools/cjk_ads.txt.</p>
  {"".join(f'<label>{n}<textarea name={MSG_KEYS[k]}>{html.escape(chr(10).join(s.get(MSG_KEYS[k], [])))}</textarea></label>'
           for k, n in LANGUAGES.items())}
  <label>Default message (when the list is empty)<input name=default_message value="{v(s['default_message'])}"></label>
  <button>Save messages</button>
</form>

<h2>Ad statistics (proof of play)</h2>
{ads_html()}

<h2>Log</h2>
<div id=live>{live_html()}</div>
<p class=muted>Devices pick up changes within 30 s, or right away when their screen wakes up.</p>
</main>
<script>
setInterval(async () => {{
  try {{ const r = await fetch('/live'); if (r.ok) document.getElementById('live').innerHTML = await r.text(); }} catch (e) {{}}
}}, 5000);
</script>
</html>"""


# ---------------- HTTP ----------------

class Handler(BaseHTTPRequestHandler):
    def _send(self, code, body, ctype="application/json"):
        data = body.encode() if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _json(self, code, obj):
        self._send(code, json.dumps(obj))

    def _body(self):
        return self.rfile.read(int(self.headers.get("Content-Length") or 0))

    def do_GET(self):
        url = urlparse(self.path)
        if url.path == "/api/config":
            dev_id = parse_qs(url.query).get("id", [""])[0]
            touch_device(dev_id)
            lang = parse_qs(url.query).get("lang", [""])[0]
            return self._json(200, device_config(load_state(), dev_id, lang))
        if url.path == "/api/readings":
            return self._json(200, load_records())
        if url.path == "/api/ads":
            return self._json(200, ad_stats())
        if url.path == "/api/state":
            return self._json(200, load_state())
        if url.path == "/live":
            return self._send(200, live_html(), "text/html; charset=utf-8")
        if url.path == "/":
            notice = parse_qs(url.query).get("notice", [""])[0]
            return self._send(200, page_html(notice), "text/html; charset=utf-8")
        self._json(404, {"error": "not found"})

    def do_POST(self):
        url = urlparse(self.path)
        try:
            if url.path == "/api/readings":
                rec = json.loads(self._body())
                rec["received_at"] = now_iso()
                rec["from_ip"] = self.client_address[0]
                if rec.get("measured_at"):
                    rec["measured_at_iso"] = datetime.fromtimestamp(rec["measured_at"]).isoformat(timespec="seconds")
                append_record(rec)
                print(f"{rec.get('measured_at_iso') or rec['received_at']}  {rec.get('id')}  "
                      f"{str(rec.get('reason')):<11}  temp={fmt(rec.get('temp'), ' °C')}  "
                      f"hum={fmt(rec.get('humidity'), ' %')}  set={fmt(rec.get('setpoint'))}  "
                      f"heat={rec.get('heating')}  alarm={rec.get('alarm')}", flush=True)
                return self._json(200, {"ok": True})

            if url.path == "/api/settings":
                req = json.loads(self._body())
                dev = update_device(req.get("id"), req.get("settings") or {}, "device")
                return self._json(200, {"rev": dev["rev"], "settings": dev["settings"]})

            if url.path == "/api/ads":
                store_ad(json.loads(self._body()))
                return self._json(200, {"ok": True})

            if url.path == "/api/visitors":
                store_visitors(json.loads(self._body()))
                return self._json(200, {"ok": True})

            if url.path == "/api/device":
                req = json.loads(self._body())
                return self._json(200, update_device(req.get("id"), req, "api"))

            if url.path == "/api/messages":
                return self._json(200, update_messages(json.loads(self._body())))

            if url.path in ("/device", "/messages", "/location"):
                form = {k: v[0] for k, v in parse_qs(self._body().decode(), keep_blank_values=True).items()}
                try:
                    if url.path == "/location":
                        loc = set_location(form.get("id", ""), form.get("name", ""))
                        raise_notice = f"Location set to {loc['name']} ({loc['lat']}, {loc['lon']})."
                    elif url.path == "/device":
                        update_device(form.get("id"), form, "web")
                    else:
                        for key in MSG_KEYS.values():
                            form.setdefault(key, "")
                        update_messages(form)
                    notice = "Saved." if url.path != "/location" else raise_notice
                except (ValueError, OSError) as e:
                    notice = f"Not saved: {e}"
                self.send_response(303)
                self.send_header("Location", "/?notice=" + notice.replace(" ", "+"))
                self.end_headers()
                return
        except (json.JSONDecodeError, ValueError, TypeError) as e:
            return self._json(400, {"error": str(e)})
        self._json(404, {"error": "not found"})

    def log_message(self, *args):  # one console line per reading instead
        pass


def local_ip():
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("10.255.255.255", 1))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except OSError:
        return "?"


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    args = ap.parse_args()
    if not STATE_FILE.exists():
        save_state(DEFAULT_STATE)
    print(f"ThermoSign server on http://{local_ip()}:{args.port}  (device must use this IP)", flush=True)
    threading.Thread(target=weather_loop, daemon=True).start()
    ThreadingHTTPServer(("0.0.0.0", args.port), Handler).serve_forever()
