/**
 * @file app_config.h
 * @brief ThermoSign settings. Edit before building.
 */
#ifndef __APP_CONFIG_H__
#define __APP_CONFIG_H__

/* Wi-Fi credentials live in secrets.h (not in git): copy secrets.example.h to secrets.h.
 * 2.4 GHz only; on iPhone enable "Maximize Compatibility" for the hotspot. Apostrophe style
 * (' vs ’) and letter case in the SSID don't matter. */
#include "secrets.h"

/* Default server (server/server.py on the Mac, same Wi-Fi). Used for logging, messages and the
 * thermostat until changed in the device settings (gear icon, PIN). */
#define REPORT_SERVER_IP "192.168.1.122"
#define OLD_SERVER_IP    "172.20.10.4"  // addresses still set to this move to REPORT_SERVER_IP
#define REPORT_SERVER_PORT 8080

/* Sensor ID sent with every report. Empty = derive from Wi-Fi MAC ("t5-aabbccddeeff"). */
#define SENSOR_ID          ""

/* How often the device asks the server for config (random message, thermostat, alarm limits). */
#define CONFIG_POLL_MS     (30 * 1000)

/* UI language at first start: LANG_EN, LANG_SL or LANG_ZH (i18n.h); changed in the settings. */
#define DEFAULT_LANG LANG_EN

/* Shown on wake-up until the server sends messages (č, š, ž, ć, đ, € are in the message font). */
#define DEFAULT_MESSAGE    "Welcome To Mu"

/* Thermostat (°C x 10) */
#define SETPOINT_DEFAULT_X10 215
#define SETPOINT_MIN_X10     50
#define SETPOINT_MAX_X10     350
#define SETPOINT_STEP_X10    5

/* Alarm limits editor range and the value offered when a limit is first turned on (°C x 10) */
#define ALARM_RANGE_MIN_X10   (-200)
#define ALARM_RANGE_MAX_X10   600
#define ALARM_DEFAULT_MIN_X10 160
#define ALARM_DEFAULT_MAX_X10 280

/* No sensor connected: show simulated 19-21 °C data (reported as sensor "demo") so the screen
 * and chart can be tried out. A real SHT40/DHT11 takes over as soon as it answers. */
#define DEMO_WHEN_NO_SENSOR   1

/* Default local time zone (changeable in the settings): minutes from UTC, plus EU summer
 * time. Slovenia: 60 + summer time. The clock comes from the server and is kept in the RTC. */
#define DEFAULT_TZ_MIN       60
#define DEFAULT_DST          true

/* Location until the server sends the one set on its dashboard (sunrise/sunset are computed
 * on the device from it) */
#define DEFAULT_LOCATION     "Ljubljana"
#define DEFAULT_LAT          46.0511f
#define DEFAULT_LON          14.5051f

/* How often a reading is appended to the SD card log */
#define SDLOG_INTERVAL_MS    (60 * 1000)

/* Settings PIN (4 digits), changeable on the device and on the server */
#define DEFAULT_PIN          "0000"

#endif /* __APP_CONFIG_H__ */
