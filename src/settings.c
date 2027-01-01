/**
 * @file settings.c
 * @brief ThermoSign device settings: persisted in flash and synced with the thermostat server.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tal_api.h"
#include "tal_kv.h"

#include "app_config.h"
#include "settings.h"
#include "i18n.h"

#define SETTINGS_KV_KEY "ts_set"
#define SETTINGS_MAGIC  0x54535337  // "TSS7"

typedef struct {
    uint32_t magic;
    TS_SETTINGS_T s;
    uint32_t rev;    // last server revision these settings match (0 = never synced)
    uint8_t dirty;   // local change not yet acknowledged by the server
    uint8_t resv[3];
} SETTINGS_STORE_T;

/* "lang" took the struct's last padding byte: the stored size (and older flash data) is unchanged */
_Static_assert(sizeof(TS_SETTINGS_T) == 168, "TS_SETTINGS_T size changed: bump SETTINGS_MAGIC");

static SETTINGS_STORE_T sg_st;
static MUTEX_HANDLE sg_mutex = NULL;
static uint32_t sg_version = 1;  // bumps on every change (for the UI)
static uint32_t sg_change = 0;   // bumps on every local change (for the upload token)

static void __save(void)  // with sg_mutex held
{
    if (OPRT_OK != tal_kv_set(SETTINGS_KV_KEY, (const uint8_t *)&sg_st, sizeof(sg_st))) {
        PR_ERR("settings save failed");
    }
}

static void __defaults(TS_SETTINGS_T *s)
{
    memset(s, 0, sizeof(*s));
    s->setpoint_x10 = SETPOINT_DEFAULT_X10;
    snprintf(s->pin, sizeof(s->pin), "%s", DEFAULT_PIN);
    snprintf(s->log_ip, sizeof(s->log_ip), "%s", REPORT_SERVER_IP);
    snprintf(s->msg_ip, sizeof(s->msg_ip), "%s", REPORT_SERVER_IP);
    snprintf(s->thermo_ip, sizeof(s->thermo_ip), "%s", REPORT_SERVER_IP);
    s->tz_min = DEFAULT_TZ_MIN;
    s->dst = DEFAULT_DST;
    s->show_visitors = true;
    s->visitor_sound = true;
    s->show_thermostat = true;
    s->show_humidity = true;
    s->lang = DEFAULT_LANG;
}

bool settings_ip_valid(const char *ip)
{
    int parts = 0, digits = 0, val = 0;

    if (NULL == ip || '\0' == *ip) {
        return false;
    }
    for (;; ip++) {
        if (*ip >= '0' && *ip <= '9') {
            val = val * 10 + (*ip - '0');
            if (++digits > 3 || val > 255) {
                return false;
            }
        } else if ('.' == *ip || '\0' == *ip) {
            if (0 == digits) {
                return false;
            }
            parts++;
            digits = val = 0;
            if ('\0' == *ip) {
                break;
            }
        } else {
            return false;
        }
    }
    return 4 == parts;
}

OPERATE_RET settings_init(void)
{
    OPERATE_RET rt = OPRT_OK;
    uint8_t *buf = NULL;
    size_t len = 0;

    TUYA_CALL_ERR_RETURN(tal_mutex_create_init(&sg_mutex));

    memset(&sg_st, 0, sizeof(sg_st));
    if (OPRT_OK == tal_kv_get(SETTINGS_KV_KEY, &buf, &len) && buf && len == sizeof(sg_st) &&
        ((SETTINGS_STORE_T *)buf)->magic == SETTINGS_MAGIC) {
        memcpy(&sg_st, buf, sizeof(sg_st));
        PR_NOTICE("settings restored (rev %u%s)", (unsigned)sg_st.rev, sg_st.dirty ? ", unsynced" : "");
    } else {
        sg_st.magic = SETTINGS_MAGIC;
        __defaults(&sg_st.s);
        PR_NOTICE("settings: defaults");
    }
    if (buf) {
        tal_kv_free(buf);
    }
    if (sg_st.s.lang >= LANG_COUNT) {
        sg_st.s.lang = DEFAULT_LANG;
    }
#ifdef OLD_SERVER_IP
    {  /* the server moved (Mac on another network): follow it */
        char *ips[] = {sg_st.s.log_ip, sg_st.s.msg_ip, sg_st.s.thermo_ip};
        for (int i = 0; i < 3; i++) {
            if (0 == strcmp(ips[i], OLD_SERVER_IP)) {
                snprintf(ips[i], SETTINGS_IP_LEN, "%s", REPORT_SERVER_IP);
                sg_st.dirty = 1;
                __save();
                PR_NOTICE("settings: server %s -> %s", OLD_SERVER_IP, REPORT_SERVER_IP);
            }
        }
    }
#endif
    /* never run with an address that can't work */
    if (!settings_ip_valid(sg_st.s.log_ip)) {
        snprintf(sg_st.s.log_ip, SETTINGS_IP_LEN, "%s", REPORT_SERVER_IP);
    }
    if (!settings_ip_valid(sg_st.s.msg_ip)) {
        snprintf(sg_st.s.msg_ip, SETTINGS_IP_LEN, "%s", REPORT_SERVER_IP);
    }
    if (!settings_ip_valid(sg_st.s.thermo_ip)) {
        snprintf(sg_st.s.thermo_ip, SETTINGS_IP_LEN, "%s", REPORT_SERVER_IP);
    }
    return rt;
}

void settings_get(TS_SETTINGS_T *out, uint32_t *version)
{
    tal_mutex_lock(sg_mutex);
    *out = sg_st.s;
    if (version) {
        *version = sg_version;
    }
    tal_mutex_unlock(sg_mutex);
}

void settings_set(const TS_SETTINGS_T *s)
{
    tal_mutex_lock(sg_mutex);
    if (0 != strcmp(s->thermo_ip, sg_st.s.thermo_ip)) {
        sg_st.rev = 0;  // new thermostat server: our settings win there, don't adopt its old ones
    }
    sg_st.s = *s;
    sg_st.dirty = 1;
    sg_version++;
    sg_change++;
    __save();
    tal_mutex_unlock(sg_mutex);
}

bool settings_sync_pending(TS_SETTINGS_T *out, uint32_t *token)
{
    bool dirty;

    tal_mutex_lock(sg_mutex);
    dirty = sg_st.dirty;
    *out = sg_st.s;
    *token = sg_change;
    tal_mutex_unlock(sg_mutex);
    return dirty;
}

void settings_sync_ack(uint32_t token, uint32_t rev)
{
    tal_mutex_lock(sg_mutex);
    sg_st.rev = rev;
    if (token == sg_change) {
        sg_st.dirty = 0;  // nothing changed while uploading
    }
    __save();
    tal_mutex_unlock(sg_mutex);
}

void settings_sync_remote(bool has_record, uint32_t rev, const TS_SETTINGS_T *remote)
{
    tal_mutex_lock(sg_mutex);
    if (!has_record) {
        if (!sg_st.dirty) {
            PR_NOTICE("settings: server has no backup, uploading");
            sg_st.dirty = 1;
            sg_change++;
            __save();
        }
    } else if (!sg_st.dirty && rev != sg_st.rev) {
        /* adopt shared settings only; addresses and time zone stay device-owned */
        sg_st.s.setpoint_x10 = remote->setpoint_x10;
        sg_st.s.min_set = remote->min_set;
        sg_st.s.max_set = remote->max_set;
        sg_st.s.min_x10 = remote->min_x10;
        sg_st.s.max_x10 = remote->max_x10;
        sg_st.s.show_visitors = remote->show_visitors;
        sg_st.s.visitor_sound = remote->visitor_sound;
        sg_st.s.show_thermostat = remote->show_thermostat;
        sg_st.s.show_humidity = remote->show_humidity;
        sg_st.s.lang = remote->lang;
        if (4 == strlen(remote->pin)) {
            snprintf(sg_st.s.pin, sizeof(sg_st.s.pin), "%s", remote->pin);
        }
        sg_st.rev = rev;
        sg_version++;
        __save();
        PR_NOTICE("settings from server (rev %u): setpoint %d, min %s%d, max %s%d", (unsigned)rev,
                  remote->setpoint_x10, remote->min_set ? "" : "off/", remote->min_x10, remote->max_set ? "" : "off/",
                  remote->max_x10);
    }
    tal_mutex_unlock(sg_mutex);
}
