# ThermoSign

**Presentation:** https://tfius.github.io/thermosign/

ThermoSign is a thermometer, a thermostat and a small digital sign on one round screen. It wakes
when someone walks by, shows the temperature, scrolls a message from the server and then shows a
temperature chart. When nobody is around it fades out on its own.

It runs on the Waveshare T5-E1 Touch AMOLED 1.75 (Tuya T5 / BK7258, 466x466 round AMOLED) with
TuyaOpen and LVGL 9. Sensors are an SHT40 (DHT11 fallback) and an HC-SR501 PIR. A small Python
server (standard library only) provides logging, messages, settings sync and a dashboard.

## Quick start

1. `cp src/secrets.example.h src/secrets.h` and enter your 2.4 GHz Wi-Fi name and password
   (`secrets.h` is git-ignored).
2. Set `REPORT_SERVER_IP` in `src/app_config.h` to the server machine's IP (it can be changed later
   on the device: gear icon, PIN `0000`).
3. Build and flash (see below), then run `python3 server/server.py`.

## What it does

- **Wake-up sequence:** big temperature, then it shrinks to the top, a message from the server
  scrolls across, and the temperature chart appears. Tap to skip.
- **Screen** fades out 15 s after the last activity. Motion (PIR), touch or a button wakes it.
- **Chart:** last hour in 5 min steps; tap the background to switch to 24 h in 1 h steps.
- **Thermostat:** tap the `SET 21.5°` button, change with − / +, saved 3 s after the last touch
  and pushed to the server. A setpoint changed on the server is picked up by the device.
  The button turns orange (`HEAT`) while the temperature is below the setpoint (simulated heating).
- **Alarm:** min/max limits are set on the server. Outside them: red banner, beeps, screen stays on.
  First tap mutes. Alarm start/clear is reported to the server.
- **Local log:** hourly averages are stored in flash (48 h) and delivered when the server is
  reachable, with the original measurement time. The 24 h chart survives a reboot.
- **Messages:** the server returns a random message from its list on every config request;
  default is "Welcome To Mu".

## microSD log

With a FAT32 microSD card in the slot, a reading is appended every minute to
`/thermosign/YYYY-MM-DD.csv` (local time, `TZ_OFFSET_MIN` in `src/app_config.h`; `nodate.csv`
until the clock is known from the server). Columns: `time, epoch, uptime_s, temp_c,
humidity_pct, sensor, setpoint_c, heating, alarm, motion`. Without a card everything else works.

## Wiring (header H3)

| Module | Pin → H3 |
|---|---|
| SHT40 | VCC → 3 (3V3), GND → 2, SCL → 4 (IO14), SDA → 5 (IO15) |
| HC-SR501 PIR | VCC → 1 (5V, USB power only), GND → 2, OUT → 7 (IO17) |
| DHT11 (fallback, only if no SHT40 answers) | S → 8 (IO47), + → 3, − → 2 |

## Settings

`src/app_config.h`: Wi-Fi, server IP/port, sensor ID, default message, thermostat range.
The Mac running the server must be on the same Wi-Fi, and `REPORT_SERVER_IP` must be its IP.

## Server

```sh
python3 server/server.py          # http://<mac-ip>:8080
```

Dashboard: live readings, thermostat setpoint, alarm limits, message list.
Data: `server/state.json` (settings) and `server/readings.jsonl` (readings/events).

| Device API | |
|---|---|
| `GET /api/config?id=…` | `{"now","message","setpoint","setpoint_rev","temp_min","temp_max"}` |
| `POST /api/setpoint` | `{"id","setpoint"}` → config |
| `POST /api/readings` | `{"id","reason","sensor","temp","humidity","motion","setpoint","heating","alarm","measured_at","uptime_s"}` |

`reason`: `touch`, `hourly`, `alarm_high`, `alarm_low`, `alarm_clear`.

## Build / flash

```sh
cd TuyaOpen && . ./export.sh
ln -s /path/to/opentuya-tempsensor apps/
cd apps/opentuya-tempsensor
tos.py build && tos.py flash && tos.py monitor
```
