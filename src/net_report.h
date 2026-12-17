/**
 * @file net_report.h
 * @brief Wi-Fi + ThermoSign server protocol: readings and local-log backlog (log server),
 *        random messages (message server), settings sync and clock (thermostat server).
 */
#ifndef __NET_REPORT_H__
#define __NET_REPORT_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NET_MSG_MAX   160
#define NET_MSG_COUNT 10   // messages kept from the server (random pick on the device)

typedef enum {
    NET_ST_CONNECTING = 0,
    NET_ST_CONNECTED,
    NET_ST_SENDING,
    NET_ST_SENT_OK,
    NET_ST_SEND_FAILED,
} NET_STATUS_E;

typedef struct {
    const char *reason;  // "touch", "alarm_high", ... (string literal)
    bool temp_valid;
    int16_t temp_x10;
    uint16_t humi_x10;
    bool motion;
    const char *sensor;  // "sht40", "dht11", "none" (string literal)
    int16_t setpoint_x10;
    bool heating;
    const char *alarm;  // "none", "high", "low" (string literal)
    uint32_t visitors_today;
} NET_REPORT_T;

typedef struct {
    uint32_t version;  // increments on every change
    bool from_server;  // at least one config received from the message server
    uint8_t count;     // messages[] in use (>= 1: the default when the server has none)
    char messages[NET_MSG_COUNT][NET_MSG_MAX];
    /* outside weather for the location set on the server (thermostat server) */
    char location[40];
    float lat, lon;     // for sunrise/sunset (default: app_config.h)
    bool wx_valid;
    int16_t wx_temp_x10;
    int16_t wx_wind_kmh;
    char wx_dir[4];     // wind from: "SW"
    char wx_text[32];   // "Partly cloudy"
    bool wx_is_day;
    int16_t wx_code;    // WMO weather code (icon)
    uint32_t wx_at_s;   // uptime (s) when the weather was received
    /* sky: sun times (local, from the server) and moon phase */
    bool sun_valid;
    char sunrise[6], sunset[6];  // "07:38"
    char day_len[16];            // "8 h 39 min"
    int16_t moon_phase;          // 0..1000: 0 new, 500 full
    int16_t moon_illum;          // %
    char moon_name[20];
} NET_CONFIG_T;

/** Start Wi-Fi and the worker thread. Call after settings_init() and thermo_log_init(). */
OPERATE_RET net_report_init(void);

/** Queue an event report (replaces a still-pending one). Non-blocking. */
void net_report_send(const NET_REPORT_T *report);

/** Messages from the server (the default until the server sends some). */
void net_config_get(NET_CONFIG_T *out);

/** A random message, not the same as the previous pick when there is a choice. */
void net_message_random(char *out, size_t len);

/** Fetch config as soon as possible (new random message, settings from the server). */
void net_config_refresh(void);

/** Settings were changed on the device: upload them as soon as possible. */
void net_settings_changed(void);

/* ---- Wi-Fi networks ---- */
#define NET_AP_MAX 12

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open;  // no password
} NET_AP_T;

/** Start a scan in the background; poll net_wifi_scan_result(). */
void net_wifi_scan_start(void);

/** Number of networks found (strongest first), or -1 while still scanning. */
int net_wifi_scan_result(NET_AP_T *list, int max);

/** The Wi-Fi network in the settings changed: reconnect. */
void net_wifi_changed(void);

/** SSID the device is connected to (or trying). */
void net_wifi_ssid(char *out, size_t len);

/** An ad (message) has been played: queued for the proof-of-play statistics on the log server.
 *  @source "wake" or "tap"; @audience: the motion sensor saw someone while it played. */
void net_ad_played(const char *text, const char *source, bool audience, uint32_t duration_ms);

/** Unix time from the server clock, 0 until the first config was received. */
uint32_t net_time_now(void);

/** Connection state for the UI. @ip gets the device IP when connected (may be NULL). */
NET_STATUS_E net_report_status(const char **ip);

#ifdef __cplusplus
}
#endif

#endif /* __NET_REPORT_H__ */
