/**
 * @file settings.h
 * @brief ThermoSign device settings: persisted in flash and synced with the thermostat server.
 *
 * Shared settings (setpoint, alarm limits, PIN) can be changed on the device or on the server;
 * the last change wins. Server addresses are device-owned: the server keeps a backup copy but
 * can never change them (a wrong address from the server would cut the device off for good).
 *
 * Sync uses a server revision number: a local change is "dirty" until the server acknowledges
 * it, and while dirty the server cannot overwrite it. A server change (higher revision) is
 * adopted on the next poll. A device the server doesn't know pushes its settings; a device
 * with no settings of its own (revision 0) restores the server's backup.
 */
#ifndef __SETTINGS_H__
#define __SETTINGS_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SETTINGS_IP_LEN  16
#define SETTINGS_PIN_LEN 4
#define SETTINGS_SSID_LEN 33
#define SETTINGS_PASS_LEN 65

typedef struct {
    int16_t setpoint_x10;
    bool min_set;
    bool max_set;
    int16_t min_x10;
    int16_t max_x10;
    char pin[SETTINGS_PIN_LEN + 1];
    char log_ip[SETTINGS_IP_LEN];     // readings / local-log delivery
    char msg_ip[SETTINGS_IP_LEN];     // random messages
    char thermo_ip[SETTINGS_IP_LEN];  // thermostat, alarm limits, settings backup, clock
    int16_t tz_min;                   // local time: minutes from UTC (device-owned)
    bool dst;                         // + EU summer time (device-owned)
    bool show_visitors;               // visitor count shown on the sign (counting goes on anyway)
    bool visitor_sound;               // chime on a new visitor
    bool show_thermostat;             // SET/HEAT chip under the temperature
    bool show_humidity;               // humidity under the temperature
    char wifi_ssid[SETTINGS_SSID_LEN];  // "" = the built-in network (secrets.h); device-owned
    char wifi_pass[SETTINGS_PASS_LEN];  // never sent anywhere
    uint8_t lang;                     // LANG_E (i18n.h); in the struct's former padding byte
} TS_SETTINGS_T;

/** Load from flash (defaults from app_config.h). Call after tal_kv_init(). */
OPERATE_RET settings_init(void);

/** Copy of the current settings; @version (optional) changes whenever they change. */
void settings_get(TS_SETTINGS_T *out, uint32_t *version);

/** Local change from the device UI: persisted, marked for upload. */
void settings_set(const TS_SETTINGS_T *s);

/** "a.b.c.d" with every part 0..255. */
bool settings_ip_valid(const char *ip);

/* ---- used by the network worker ---- */

/** If there is a local change to upload: copy it and return true (@token identifies the snapshot). */
bool settings_sync_pending(TS_SETTINGS_T *out, uint32_t *token);

/** Server acknowledged the upload with @rev. Clears the dirty flag unless changed meanwhile. */
void settings_sync_ack(uint32_t token, uint32_t rev);

/** Settings received from the thermostat server (@has_record false: server doesn't know us). */
void settings_sync_remote(bool has_record, uint32_t rev, const TS_SETTINGS_T *remote);

#ifdef __cplusplus
}
#endif

#endif /* __SETTINGS_H__ */
