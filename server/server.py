#!/usr/bin/env python3
"""ThermoSign server (temporary, runs on the Mac on the same Wi-Fi).

    python3 server/server.py [--port 8080]

Device API
  GET  /api/config?id=ID   {"now","messages","message","rev","settings"}
                           messages = the message list (max 10, the device picks at random)
                           message  = one random pick (for older firmware)
                           settings = this device's settings backup, or null if unknown
  POST /api/settings       {"id","settings"} -> {"rev","settings"}   (device uploads a change)
  POST /api/readings       reading/event JSON from the device

settings = {"setpoint","temp_min","temp_max","pin","log_ip","msg_ip","thermo_ip"}
setpoint/temp_min/temp_max/pin can also be changed here (web or API); the device adopts them
on its next poll. The *_ip fields are device-owned: kept as a backup, never pushed back.

Other
  GET  /                   dashboard
  GET  /api/readings       all readings
  GET  /api/state          messages + all devices
  POST /api/device         {"id", any of setpoint/temp_min/temp_max/pin}
  POST /api/messages       {"messages":[...], "default_message":"..."}

Data: server/state.json (messages, devices), server/readings.jsonl (readings and events).
"""
import argparse
import html
import json
import random
import socket
import threading
import time
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

HERE = Path(__file__).parent
STATE_FILE = HERE / "state.json"
DATA_FILE = HERE / "readings.jsonl"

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
SHARED_KEYS = ("setpoint", "temp_min", "temp_max", "pin")
IP_KEYS = ("log_ip", "msg_ip", "thermo_ip", "tz_min", "dst")  # device-owned: backup only

lock = threading.Lock()


# ---------------- storage ----------------

def load_state():
    try:
        state = json.loads(STATE_FILE.read_text())
    except (FileNotFoundError, json.JSONDecodeError):
        state = {}
    state = {**DEFAULT_STATE, **state}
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
    pin = str(out.get("pin") or "0000").strip()
    if not (len(pin) == 4 and pin.isdigit()):
        raise ValueError("PIN must be 4 digits")
    out["pin"] = pin
    for k in IP_KEYS:
        if k in new:
            out[k] = new[k] if k in ("tz_min", "dst") else str(new[k])[:15]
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
        if "messages" in changes:
            msgs = changes["messages"]
            if isinstance(msgs, str):
                msgs = msgs.splitlines()
            state["messages"] = [m.strip()[:150] for m in msgs if m.strip()]
        if "default_message" in changes:
            state["default_message"] = (str(changes["default_message"]).strip()
                                        or DEFAULT_STATE["default_message"])[:150]
        save_state(state)
        return state


def device_config(state, dev_id):
    msgs = state["messages"]
    dev = state["devices"].get(dev_id)
    return {
        "now": int(time.time()),
        "messages": msgs[:MAX_DEVICE_MESSAGES] or [state["default_message"]],
        "message": random.choice(msgs) if msgs else state["default_message"],
        "rev": dev["rev"] if dev else 0,
        "settings": dev["settings"] if dev else None,
    }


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
  <form method=post action=/device>
    <input type=hidden name=id value="{v(dev_id)}">
    <div class=row>
      <label>Thermostat (°C)<input type=number name=setpoint step=0.5 min={SETPOINT_MIN} max={SETPOINT_MAX} value="{v(st.get('setpoint'))}"></label>
      <label>Alarm below (°C, empty = off)<input type=number name=temp_min step=0.5 value="{v(st.get('temp_min'))}"></label>
      <label>Alarm above (°C, empty = off)<input type=number name=temp_max step=0.5 value="{v(st.get('temp_max'))}"></label>
      <label>PIN<input name=pin inputmode=numeric pattern="[0-9]{{4}}" maxlength=4 value="{v(st.get('pin'))}"></label>
    </div>
    <p class=muted>Servers (set on the device): log {v(st.get('log_ip'))} · messages {v(st.get('msg_ip'))} ·
       thermostat {v(st.get('thermo_ip'))}</p>
    <button>Save for this device</button>
  </form>
</section>"""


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
.device form{{margin-top:12px}} .notice{{background:var(--card);border-left:4px solid var(--accent);padding:8px 12px;margin:12px 0}}
</style>
<main>
<h1>ThermoSign</h1>
{f'<div class=notice>{html.escape(notice)}</div>' if notice else ''}
{''.join(device_html(k, d, load_records(300)) for k, d in s['devices'].items())
  or '<p class=muted>No device has connected yet.</p>'}

<h2>Messages</h2>
<form method=post action=/messages>
  <label>One per line (max 10 reach the device). A random one scrolls by when the screen wakes up,
    and after 1 h / 24 h when you tap the chart. Plain ASCII only (no č, š, ž, €).<textarea name=messages>{html.escape(chr(10).join(s['messages']))}</textarea></label>
  <label>Default message (when the list is empty)<input name=default_message value="{v(s['default_message'])}"></label>
  <button>Save messages</button>
</form>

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
            return self._json(200, device_config(load_state(), dev_id))
        if url.path == "/api/readings":
            return self._json(200, load_records())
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

            if url.path == "/api/device":
                req = json.loads(self._body())
                return self._json(200, update_device(req.get("id"), req, "api"))

            if url.path == "/api/messages":
                return self._json(200, update_messages(json.loads(self._body())))

            if url.path in ("/device", "/messages"):
                form = {k: v[0] for k, v in parse_qs(self._body().decode(), keep_blank_values=True).items()}
                try:
                    if url.path == "/device":
                        update_device(form.get("id"), form, "web")
                    else:
                        form.setdefault("messages", "")
                        update_messages(form)
                    notice = "Saved."
                except ValueError as e:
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
    ThreadingHTTPServer(("0.0.0.0", args.port), Handler).serve_forever()
