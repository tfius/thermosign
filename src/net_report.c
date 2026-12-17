/**
 * @file net_report.c
 * @brief Wi-Fi + ThermoSign server protocol.
 *
 * One worker thread owns Wi-Fi (re)connection and all HTTP traffic, so callers never block.
 * Plain HTTP/1.1 over TCP, JSON bodies. Three server roles (addresses from the settings; the
 * same server can play all of them):
 *
 *   log server:     POST /api/readings  {"id","reason","sensor","temp","humidity","motion",
 *                                        "setpoint","heating","alarm","measured_at","uptime_s"}
 *   message server: GET  /api/config?id=ID&lang=en|sl|zh  -> {"messages":[...], ...}  (device picks at random)
 *   thermostat:     GET  /api/config?id=ID  -> {"now","rev","settings":{...}|null,
 *                                               "location","weather":{"temp","text","wind"}|null}
 *                   POST /api/settings {"id","settings":{...}} -> {"rev","settings"}
 *
 *   log server:     POST /api/visitors {"id","period":"day|week|month","key","count","final":true}
 *                   POST /api/ads {"id","text","source","audience","duration_ms","at"}  (proof of play)
 *
 * settings = {"setpoint","temp_min","temp_max","pin","log_ip","msg_ip","thermo_ip","tz_min","dst"}
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tal_api.h"
#include "tal_wifi.h"
#include "tal_network.h"
#include "tal_kv.h"
#include "tkl_system.h"
#include "cJSON.h"

#include "app_config.h"
#include "net_report.h"
#include "clock.h"
#include "settings.h"
#include "i18n.h"
#include "stats.h"
#include "thermo_log.h"

/***********************************************************
*************************micro define***********************
***********************************************************/
#define RECONNECT_INTERVAL_MS (15 * 1000)
#define SOCKET_TIMEOUT_MS     5000
#define CONNECT_TIMEOUT_MS    3000
#define RESP_BUF_LEN          4096


/***********************************************************
***********************typedef define***********************
***********************************************************/

/***********************************************************
***********************variable define**********************
***********************************************************/
static THREAD_HANDLE sg_net_thrd = NULL;
static MUTEX_HANDLE sg_mutex = NULL;
static SEM_HANDLE sg_sem = NULL;

static volatile bool sg_wifi_up = false;
static volatile NET_STATUS_E sg_status = NET_ST_CONNECTING;
static char sg_ip[16] = {0};
static char sg_id[32] = {0};

static bool sg_has_pending = false;
static NET_REPORT_T sg_pending;

static NET_CONFIG_T sg_cfg;
static volatile bool sg_cfg_requested = true;


static char sg_resp[RESP_BUF_LEN];

static volatile bool sg_scan_req = false, sg_scan_done = false, sg_wifi_change = false;
static NET_AP_T sg_aps[NET_AP_MAX];
static int sg_ap_cnt = 0;
static uint32_t sg_wifi_fails = 0;          // connect attempts since the last success
static char sg_cur_ssid[SETTINGS_SSID_LEN]; // network of the current attempt

/* proof-of-play queue (oldest dropped when full) */
#define AD_QUEUE_LEN 12
typedef struct {
    char text[NET_MSG_MAX];
    const char *source;
    bool audience;
    uint32_t duration_ms;
    uint32_t at;  // unix time, 0 unknown
} AD_EVENT_T;
static AD_EVENT_T sg_adq[AD_QUEUE_LEN];
static uint32_t sg_adq_head = 0, sg_adq_cnt = 0;

/***********************************************************
***********************function define**********************
***********************************************************/
static uint32_t __uptime_s(void)
{
    return (uint32_t)(tal_system_get_millisecond() / 1000);
}

uint32_t net_time_now(void)
{
    return clock_now();
}

/* ---------------- config / settings JSON ---------------- */

static int16_t __to_x10(double v)
{
    return (int16_t)(v * 10.0 + (v >= 0 ? 0.5 : -0.5));
}

static void __apply_time(cJSON *root)
{
    cJSON *it = cJSON_GetObjectItemCaseSensitive(root, "now");

    if (cJSON_IsNumber(it) && it->valuedouble > 1600000000.0) {
        clock_sync((uint32_t)it->valuedouble);
    }
}

static void __apply_message(cJSON *root)
{
    cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "messages");
    cJSON *it;
    NET_CONFIG_T n;

    memset(&n, 0, sizeof(n));
    if (cJSON_IsArray(list)) {
        cJSON_ArrayForEach(it, list)
        {
            if (n.count < NET_MSG_COUNT && cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
                snprintf(n.messages[n.count++], NET_MSG_MAX, "%s", it->valuestring);
            }
        }
    } else {  // older server: one random message per request
        it = cJSON_GetObjectItemCaseSensitive(root, "message");
        if (cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
            snprintf(n.messages[n.count++], NET_MSG_MAX, "%s", it->valuestring);
        }
    }
    if (0 == n.count) {
        snprintf(n.messages[n.count++], NET_MSG_MAX, "%s", DEFAULT_MESSAGE);
    }

    tal_mutex_lock(sg_mutex);
    if (!sg_cfg.from_server || n.count != sg_cfg.count ||
        0 != memcmp(n.messages, sg_cfg.messages, sizeof(n.messages))) {
        memcpy(sg_cfg.messages, n.messages, sizeof(n.messages));
        sg_cfg.count = n.count;
        sg_cfg.from_server = true;
        sg_cfg.version++;
        PR_NOTICE("%u message(s) from server", n.count);
    }
    tal_mutex_unlock(sg_mutex);
}

static void __copy_str(char *dst, size_t len, cJSON *obj, const char *key)
{
    cJSON *it = cJSON_IsObject(obj) ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    snprintf(dst, len, "%s", (cJSON_IsString(it) && it->valuestring) ? it->valuestring : "");
}

/* "sky":{"sunrise","sunset","day_len","moon":{"phase","illum","name"}} (call with sg_mutex held) */
static void __apply_sky(cJSON *sky)
{
    cJSON *m = cJSON_IsObject(sky) ? cJSON_GetObjectItemCaseSensitive(sky, "moon") : NULL;
    cJSON *ph = cJSON_IsObject(m) ? cJSON_GetObjectItemCaseSensitive(m, "phase") : NULL;
    cJSON *il = cJSON_IsObject(m) ? cJSON_GetObjectItemCaseSensitive(m, "illum") : NULL;

    __copy_str(sg_cfg.sunrise, sizeof(sg_cfg.sunrise), sky, "sunrise");
    __copy_str(sg_cfg.sunset, sizeof(sg_cfg.sunset), sky, "sunset");
    __copy_str(sg_cfg.day_len, sizeof(sg_cfg.day_len), sky, "day_len");
    sg_cfg.sun_valid = sg_cfg.sunrise[0] && sg_cfg.sunset[0];
    sg_cfg.moon_phase = cJSON_IsNumber(ph) ? (int16_t)(ph->valuedouble * 1000) : -1;
    sg_cfg.moon_illum = cJSON_IsNumber(il) ? (int16_t)il->valuedouble : 0;
    __copy_str(sg_cfg.moon_name, sizeof(sg_cfg.moon_name), m, "name");
}

/* "location" and "weather":{"temp","text","wind"} (null = no location / no data). */
static void __apply_weather(cJSON *root)
{
    cJSON *loc = cJSON_GetObjectItemCaseSensitive(root, "location");
    cJSON *wx = cJSON_GetObjectItemCaseSensitive(root, "weather");
    cJSON *t = cJSON_IsObject(wx) ? cJSON_GetObjectItemCaseSensitive(wx, "temp") : NULL;
    cJSON *txt = cJSON_IsObject(wx) ? cJSON_GetObjectItemCaseSensitive(wx, "text") : NULL;
    cJSON *wind = cJSON_IsObject(wx) ? cJSON_GetObjectItemCaseSensitive(wx, "wind") : NULL;

    cJSON *lat = cJSON_GetObjectItemCaseSensitive(root, "lat");
    cJSON *lon = cJSON_GetObjectItemCaseSensitive(root, "lon");

    tal_mutex_lock(sg_mutex);
    if (cJSON_IsString(loc) && loc->valuestring && loc->valuestring[0]) {
        snprintf(sg_cfg.location, sizeof(sg_cfg.location), "%s", loc->valuestring);
    }
    if (cJSON_IsNumber(lat) && cJSON_IsNumber(lon)) {
        sg_cfg.lat = (float)lat->valuedouble;
        sg_cfg.lon = (float)lon->valuedouble;
    }
    sg_cfg.wx_valid = cJSON_IsNumber(t);
    {
        cJSON *day = cJSON_IsObject(wx) ? cJSON_GetObjectItemCaseSensitive(wx, "is_day") : NULL;
        sg_cfg.wx_is_day = !cJSON_IsFalse(day);
    }
    __apply_sky(cJSON_GetObjectItemCaseSensitive(root, "sky"));
    if (sg_cfg.wx_valid) {
        sg_cfg.wx_temp_x10 = __to_x10(t->valuedouble);
        sg_cfg.wx_wind_kmh = cJSON_IsNumber(wind) ? (int16_t)(wind->valuedouble + 0.5) : 0;
        __copy_str(sg_cfg.wx_dir, sizeof(sg_cfg.wx_dir), wx, "dir");
        {
            cJSON *code = cJSON_GetObjectItemCaseSensitive(wx, "code");
            sg_cfg.wx_code = cJSON_IsNumber(code) ? (int16_t)code->valuedouble : 3;
        }
        sg_cfg.wx_at_s = __uptime_s();
        snprintf(sg_cfg.wx_text, sizeof(sg_cfg.wx_text), "%s",
                 (cJSON_IsString(txt) && txt->valuestring) ? txt->valuestring : "");
    }
    tal_mutex_unlock(sg_mutex);
}

/* Parse {"setpoint","temp_min","temp_max","pin"} (addresses are ignored: device-owned). */
static bool __parse_settings(cJSON *obj, TS_SETTINGS_T *s)
{
    cJSON *it;

    if (!cJSON_IsObject(obj)) {
        return false;
    }
    settings_get(s, NULL);  // keep local addresses
    it = cJSON_GetObjectItemCaseSensitive(obj, "setpoint");
    if (!cJSON_IsNumber(it)) {
        return false;
    }
    s->setpoint_x10 = __to_x10(it->valuedouble);
    it = cJSON_GetObjectItemCaseSensitive(obj, "temp_min");
    s->min_set = cJSON_IsNumber(it);
    s->min_x10 = s->min_set ? __to_x10(it->valuedouble) : 0;
    it = cJSON_GetObjectItemCaseSensitive(obj, "temp_max");
    s->max_set = cJSON_IsNumber(it);
    s->max_x10 = s->max_set ? __to_x10(it->valuedouble) : 0;
    it = cJSON_GetObjectItemCaseSensitive(obj, "show_visitors");
    s->show_visitors = !cJSON_IsFalse(it);  // missing = shown
    it = cJSON_GetObjectItemCaseSensitive(obj, "visitor_sound");
    s->visitor_sound = !cJSON_IsFalse(it);  // missing = on
    s->show_thermostat = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(obj, "show_thermostat"));
    s->show_humidity = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(obj, "show_humidity"));
    it = cJSON_GetObjectItemCaseSensitive(obj, "language");
    if (cJSON_IsString(it) && LANG_COUNT != i18n_from_code(it->valuestring)) {
        s->lang = (uint8_t)i18n_from_code(it->valuestring);
    }  // missing / unknown: keep ours
    it = cJSON_GetObjectItemCaseSensitive(obj, "pin");
    if (cJSON_IsString(it) && it->valuestring && 4 == strlen(it->valuestring)) {
        snprintf(s->pin, sizeof(s->pin), "%s", it->valuestring);
    }
    return true;
}

/* Thermostat server answer to GET /api/config: clock + settings (+ message if same server). */
static void __apply_thermo_config(const char *json, bool with_message)
{
    cJSON *root = cJSON_Parse(json), *it;
    TS_SETTINGS_T remote;
    uint32_t rev = 0;

    if (NULL == root) {
        PR_ERR("config: bad json");
        return;
    }
    __apply_time(root);
    if (with_message) {
        __apply_message(root);
    }
    __apply_weather(root);
    it = cJSON_GetObjectItemCaseSensitive(root, "rev");
    if (cJSON_IsNumber(it)) {
        rev = (uint32_t)it->valuedouble;
    }
    if (__parse_settings(cJSON_GetObjectItemCaseSensitive(root, "settings"), &remote)) {
        settings_sync_remote(true, rev, &remote);
    } else {
        settings_sync_remote(false, 0, NULL);  // server has no backup for this device yet
    }
    cJSON_Delete(root);
}

/* ---------------- Wi-Fi ---------------- */

static void __wifi_event_cb(WF_EVENT_E event, void *arg)
{
    NW_IP_S ip;

    (void)arg;

    switch (event) {
    case WFE_CONNECTED:
        memset(&ip, 0, sizeof(ip));
        if (OPRT_OK == tal_wifi_get_ip(WF_STATION, &ip)) {
            snprintf(sg_ip, sizeof(sg_ip), "%s", ip.ip);
        }
        PR_NOTICE("wifi connected to \"%s\", ip %s gw %s", sg_cur_ssid, ip.ip, ip.gw);
        sg_wifi_fails = 0;
        sg_wifi_up = true;
        sg_status = NET_ST_CONNECTED;
        sg_cfg_requested = true;
        tal_semaphore_post(sg_sem);
        break;

    case WFE_CONNECT_FAILED:
        PR_ERR("wifi connect failed");
        sg_wifi_up = false;
        sg_status = NET_ST_CONNECTING;
        break;

    case WFE_DISCONNECTED:
        PR_NOTICE("wifi disconnected");
        sg_wifi_up = false;
        sg_status = NET_ST_CONNECTING;
        break;

    default:
        break;
    }
}

/* Lowercase letters and digits only: "Bob’s iPhone" == "bob's iphone" == "bobsiphone". */
static void __ssid_key(const char *in, char *out, size_t len)
{
    size_t n = 0;

    for (; *in && n + 1 < len; in++) {
        char c = *in;
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            out[n++] = c;
        }
    }
    out[n] = '\0';
}

/* Find the real SSID bytes (iPhones may use a typographic apostrophe). A hidden-looking
 * hotspot (iPhone only beacons while its settings page is open) falls back to WIFI_SSID. */
static void __resolve_ssid(char *ssid, size_t len, const char *wanted)
{
    AP_IF_S *aps = NULL;
    uint32_t num = 0, i;
    char want[WIFI_SSID_LEN + 1], have[WIFI_SSID_LEN + 1];

    snprintf(ssid, len, "%s", wanted);
    __ssid_key(wanted, want, sizeof(want));

    if (OPRT_OK != tal_wifi_all_ap_scan(&aps, &num) || NULL == aps) {
        return;
    }
    for (i = 0; i < num; i++) {
        __ssid_key((const char *)aps[i].ssid, have, sizeof(have));
        if (0 == strcmp(want, have)) {
            snprintf(ssid, len, "%s", (const char *)aps[i].ssid);
            break;
        }
    }
    tal_wifi_release_ap(aps);
}

/* The network from the settings; after two failures every third attempt tries the built-in
 * one (secrets.h), so a wrong password typed on the device can't lock it out for good. */
static void __wifi_connect(void)
{
    char ssid[WIFI_SSID_LEN + 1];
    TS_SETTINGS_T st;
    bool builtin;

    settings_get(&st, NULL);
    builtin = (0 == st.wifi_ssid[0]) || (sg_wifi_fails >= 2 && 2 == sg_wifi_fails % 3);
    if (builtin) {
        __resolve_ssid(ssid, sizeof(ssid), WIFI_SSID);
    } else {
        __resolve_ssid(ssid, sizeof(ssid), st.wifi_ssid);
    }
    snprintf(sg_cur_ssid, sizeof(sg_cur_ssid), "%s", ssid);
    PR_NOTICE("connecting to \"%s\"%s", ssid, builtin && st.wifi_ssid[0] ? " (built-in fallback)" : "");
    sg_wifi_fails++;
    tal_wifi_station_connect((int8_t *)ssid, (int8_t *)(builtin ? WIFI_PASSWORD : st.wifi_pass));
}

/* Scan and keep the strongest networks, one entry per name. */
static void __wifi_scan(void)
{
    AP_IF_S *aps = NULL;
    uint32_t num = 0, i;
    int n = 0, k, j;

    if (OPRT_OK == tal_wifi_all_ap_scan(&aps, &num) && aps) {
        for (i = 0; i < num; i++) {
            const char *name = (const char *)aps[i].ssid;
            if (!name[0]) {
                continue;  // hidden
            }
            for (k = 0; k < n && strcmp(sg_aps[k].ssid, name); k++) {
            }
            if (k < n) {  // seen: keep the stronger one
                if (aps[i].rssi > sg_aps[k].rssi) {
                    sg_aps[k].rssi = aps[i].rssi;
                }
                continue;
            }
            if (n < NET_AP_MAX) {
                snprintf(sg_aps[n].ssid, sizeof(sg_aps[n].ssid), "%s", name);
                sg_aps[n].rssi = aps[i].rssi;
                sg_aps[n].open = (0 == aps[i].security);
                n++;
            }
        }
        tal_wifi_release_ap(aps);
    }
    for (k = 1; k < n; k++) {  // strongest first
        for (j = k; j > 0 && sg_aps[j].rssi > sg_aps[j - 1].rssi; j--) {
            NET_AP_T t = sg_aps[j];
            sg_aps[j] = sg_aps[j - 1];
            sg_aps[j - 1] = t;
        }
    }
    sg_ap_cnt = n;
    PR_NOTICE("wifi scan: %d networks", n);
}

static void __make_id(void)
{
    NW_MAC_S mac;

    if (sizeof(SENSOR_ID) > 1) {
        snprintf(sg_id, sizeof(sg_id), "%s", SENSOR_ID);
        return;
    }
    memset(&mac, 0, sizeof(mac));
    tal_wifi_get_mac(WF_STATION, &mac);
    snprintf(sg_id, sizeof(sg_id), "t5-%02x%02x%02x%02x%02x%02x", mac.mac[0], mac.mac[1], mac.mac[2], mac.mac[3],
             mac.mac[4], mac.mac[5]);
}

/* ---------------- HTTP ---------------- */

static int __send_all(int fd, const char *buf, int len)
{
    int sent = 0, r;

    while (sent < len) {
        r = tal_net_send(fd, buf + sent, len - sent);
        if (r <= 0) {
            return -1;
        }
        sent += r;
    }
    return sent;
}

/* connect() with a time limit: a server that isn't there would otherwise block for the whole
 * TCP SYN retry period (tens of seconds). A refused/failed connection shows up on send. */
static bool __connect_timeout(int fd, const char *host)
{
    TUYA_FD_SET_T wfds;
    int r;

    tal_net_set_block(fd, FALSE);
    tal_net_connect(fd, tal_net_str2addr(host), REPORT_SERVER_PORT);  // EINPROGRESS expected
    tal_net_fd_zero(&wfds);
    tal_net_fd_set(fd, &wfds);
    r = tal_net_select(fd + 1, NULL, &wfds, NULL, CONNECT_TIMEOUT_MS);
    tal_net_set_block(fd, TRUE);
    return r > 0;
}

/* One request with Connection: close. Returns the HTTP status (or -1) and, on success,
 * the response body (NUL-terminated, inside sg_resp) in *body. */
static int __http(const char *host, const char *method, const char *path, const char *json, char **body)
{
    char head[256];
    int fd, head_len, json_len = json ? (int)strlen(json) : 0;
    int got = 0, r, status = -1;
    char *p;

    *body = NULL;
    head_len = snprintf(head, sizeof(head),
                        "%s %s HTTP/1.1\r\n"
                        "Host: %s:%d\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: %d\r\n"
                        "Connection: close\r\n"
                        "\r\n",
                        method, path, host, REPORT_SERVER_PORT, json_len);

    fd = tal_net_socket_create(PROTOCOL_TCP);
    if (fd < 0) {
        return -1;
    }
    tal_net_set_timeout(fd, SOCKET_TIMEOUT_MS, TRANS_SEND);
    tal_net_set_timeout(fd, SOCKET_TIMEOUT_MS, TRANS_RECV);

    if (!__connect_timeout(fd, host)) {
        PR_ERR("connect %s:%d failed", host, REPORT_SERVER_PORT);
        goto __exit;
    }
    if (__send_all(fd, head, head_len) < 0 || (json_len && __send_all(fd, json, json_len) < 0)) {
        PR_ERR("send failed");
        goto __exit;
    }

    while (got < RESP_BUF_LEN - 1) {
        r = tal_net_recv(fd, sg_resp + got, RESP_BUF_LEN - 1 - got);
        if (r <= 0) {
            break;  // closed (or timeout)
        }
        got += r;
    }
    sg_resp[got] = '\0';

    if (got >= 12 && 0 == strncmp(sg_resp, "HTTP/1.", 7)) {
        status = atoi(sg_resp + 9);
        p = strstr(sg_resp, "\r\n\r\n");
        if (p) {
            *body = p + 4;
        }
    }

__exit:
    tal_net_close(fd);
    return status;
}

static void __fmt_x10(char *buf, size_t len, bool valid, int32_t v)
{
    if (!valid) {
        snprintf(buf, len, "null");
        return;
    }
    snprintf(buf, len, "%s%d.%d", (v < 0) ? "-" : "", (int)((v < 0 ? -v : v) / 10), (int)((v < 0 ? -v : v) % 10));
}

static OPERATE_RET __post_reading(const NET_REPORT_T *rep, uint32_t measured_at)
{
    char json[448], temp[16], humi[16], sp[16], at[16];
    char *body;
    int status;

    __fmt_x10(temp, sizeof(temp), rep->temp_valid, rep->temp_x10);
    __fmt_x10(humi, sizeof(humi), rep->temp_valid, rep->humi_x10);
    __fmt_x10(sp, sizeof(sp), true, rep->setpoint_x10);
    if (measured_at) {
        snprintf(at, sizeof(at), "%u", (unsigned)measured_at);
    } else {
        snprintf(at, sizeof(at), "null");
    }

    snprintf(json, sizeof(json),
             "{\"id\":\"%s\",\"reason\":\"%s\",\"sensor\":\"%s\",\"temp\":%s,\"humidity\":%s,\"motion\":%s,"
             "\"setpoint\":%s,\"heating\":%s,\"alarm\":\"%s\",\"measured_at\":%s,\"uptime_s\":%u,"
             "\"visitors_today\":%u}",
             sg_id, rep->reason, rep->sensor ? rep->sensor : "none", temp, humi, rep->motion ? "true" : "false", sp,
             rep->heating ? "true" : "false", rep->alarm ? rep->alarm : "none", at, (unsigned)__uptime_s(),
             (unsigned)rep->visitors_today);

    TS_SETTINGS_T st;

    settings_get(&st, NULL);
    status = __http(st.log_ip, "POST", "/api/readings", json, &body);
    if (status >= 200 && status < 300) {
        PR_NOTICE("report sent: %s", json);
        return OPRT_OK;
    }
    PR_ERR("report failed (http %d)", status);
    return OPRT_COM_ERROR;
}

static void __fetch_config(void)
{
    TS_SETTINGS_T st;
    char path[96];
    char *body;
    int status;
    bool same;

    settings_get(&st, NULL);
    same = (0 == strcmp(st.msg_ip, st.thermo_ip));
    snprintf(path, sizeof(path), "/api/config?id=%s&lang=%s", sg_id, i18n_code((LANG_E)st.lang));  // messages in our language

    status = __http(st.thermo_ip, "GET", path, NULL, &body);
    if (200 == status && body) {
        __apply_thermo_config(body, same);
    } else {
        PR_ERR("config from thermostat server %s failed (http %d)", st.thermo_ip, status);
    }

    if (!same) {
        status = __http(st.msg_ip, "GET", path, NULL, &body);
        if (200 == status && body) {
            cJSON *root = cJSON_Parse(body);
            if (root) {
                __apply_message(root);
                cJSON_Delete(root);
            }
        } else {
            PR_ERR("message from %s failed (http %d)", st.msg_ip, status);
        }
    }
}

static void __push_settings(void)
{
    TS_SETTINGS_T st;
    uint32_t token;
    char json[768], sp[16], mn[16], mx[16];
    char *body;
    cJSON *root, *it;
    int status;

    if (!settings_sync_pending(&st, &token)) {
        return;
    }
    __fmt_x10(sp, sizeof(sp), true, st.setpoint_x10);
    __fmt_x10(mn, sizeof(mn), st.min_set, st.min_x10);
    __fmt_x10(mx, sizeof(mx), st.max_set, st.max_x10);
    snprintf(json, sizeof(json),
             "{\"id\":\"%s\",\"settings\":{\"setpoint\":%s,\"temp_min\":%s,\"temp_max\":%s,\"pin\":\"%s\","
             "\"log_ip\":\"%s\",\"msg_ip\":\"%s\",\"thermo_ip\":\"%s\",\"tz_min\":%d,\"dst\":%s,\"show_visitors\":%s,\"visitor_sound\":%s,\"show_thermostat\":%s,\"show_humidity\":%s,\"language\":\"%s\","
             "\"wifi_ssid\":\"%s\"}}",
             sg_id, sp, mn, mx, st.pin, st.log_ip, st.msg_ip, st.thermo_ip, st.tz_min, st.dst ? "true" : "false",
             st.show_visitors ? "true" : "false", st.visitor_sound ? "true" : "false",
             st.show_thermostat ? "true" : "false", st.show_humidity ? "true" : "false", i18n_code((LANG_E)st.lang), sg_cur_ssid);

    status = __http(st.thermo_ip, "POST", "/api/settings", json, &body);
    if (200 != status || NULL == body) {
        PR_ERR("settings upload to %s failed (http %d)", st.thermo_ip, status);
        return;
    }
    root = cJSON_Parse(body);
    it = root ? cJSON_GetObjectItemCaseSensitive(root, "rev") : NULL;
    if (cJSON_IsNumber(it)) {
        settings_sync_ack(token, (uint32_t)it->valuedouble);
        PR_NOTICE("settings uploaded (rev %u)", (unsigned)it->valuedouble);
    }
    cJSON_Delete(root);
}

/* JSON string escaping for the ad text (quotes, backslashes, control characters). */
static void __json_str(char *out, size_t len, const char *in)
{
    size_t n = 0;

    for (; *in && n + 7 < len; in++) {
        unsigned char c = (unsigned char)*in;
        if ('"' == c || '\\' == c) {
            out[n++] = '\\';
            out[n++] = (char)c;
        } else if (c < 0x20) {
            n += snprintf(out + n, len - n, "\\u%04x", c);
        } else {
            out[n++] = (char)c;  // UTF-8 passes through
        }
    }
    out[n] = '\0';
}

/* Send the oldest queued ad event. Returns true if one was sent. */
static bool __send_ad_one(void)
{
    AD_EVENT_T e;
    TS_SETTINGS_T st;
    char json[512], text[NET_MSG_MAX * 2], at[16], *body;
    int status;

    tal_mutex_lock(sg_mutex);
    if (0 == sg_adq_cnt) {
        tal_mutex_unlock(sg_mutex);
        return false;
    }
    e = sg_adq[sg_adq_head];
    tal_mutex_unlock(sg_mutex);

    settings_get(&st, NULL);
    __json_str(text, sizeof(text), e.text);
    if (e.at) {
        snprintf(at, sizeof(at), "%u", (unsigned)e.at);
    } else {
        snprintf(at, sizeof(at), "null");
    }
    snprintf(json, sizeof(json),
             "{\"id\":\"%s\",\"text\":\"%s\",\"source\":\"%s\",\"audience\":%s,\"duration_ms\":%u,\"at\":%s}", sg_id,
             text, e.source, e.audience ? "true" : "false", (unsigned)e.duration_ms, at);
    status = __http(st.log_ip, "POST", "/api/ads", json, &body);
    if (status < 200 || status >= 300) {
        PR_ERR("ad stat upload failed (http %d)", status);
        return false;
    }
    tal_mutex_lock(sg_mutex);
    sg_adq_head = (sg_adq_head + 1) % AD_QUEUE_LEN;
    sg_adq_cnt--;
    tal_mutex_unlock(sg_mutex);
    return true;
}

/* Send one finished visitor period. Returns true if one was sent. */
static bool __send_visitors_one(void)
{
    static const char *const names[] = {"day", "week", "month"};
    STATS_FINAL_T f;
    TS_SETTINGS_T st;
    char json[160], *body;
    int status;

    if (!tstats_next_final(&f)) {
        return false;
    }
    settings_get(&st, NULL);
    snprintf(json, sizeof(json), "{\"id\":\"%s\",\"period\":\"%s\",\"key\":%u,\"count\":%u,\"final\":true}", sg_id,
             names[f.period], (unsigned)f.key, (unsigned)f.count);
    status = __http(st.log_ip, "POST", "/api/visitors", json, &body);
    if (status < 200 || status >= 300) {
        PR_ERR("visitors upload failed (http %d)", status);
        return false;
    }
    PR_NOTICE("visitors sent: %s", json);
    tstats_mark_sent(&f);
    return true;
}

/* Send one undelivered hourly entry from the local log. Returns true if one was sent. */
static bool __send_backlog_one(void)
{
    THERMO_LOG_ENTRY_T e;
    TS_SETTINGS_T st;
    NET_REPORT_T rep;

    if (!thermo_log_next_unsent(&e)) {
        return false;
    }
    settings_get(&st, NULL);
    memset(&rep, 0, sizeof(rep));
    rep.reason = "hourly";
    rep.temp_valid = e.valid;
    rep.temp_x10 = e.temp_x10;
    rep.humi_x10 = e.humi_x10;
    rep.setpoint_x10 = st.setpoint_x10;
    rep.sensor = "log";
    rep.alarm = "none";
    if (OPRT_OK != __post_reading(&rep, e.epoch)) {
        return false;
    }
    thermo_log_mark_sent(e.seq);
    return true;
}

static void __net_task(void *arg)
{
    SYS_TIME_T last_attempt = 0, last_cfg = 0, now;
    NET_REPORT_T rep;
    bool have;

    (void)arg;

    __make_id();
    PR_NOTICE("sensor id: %s", sg_id);

    for (;;) {
        now = tal_system_get_millisecond();
        if (sg_wifi_change) {  // other network chosen on the device
            sg_wifi_change = false;
            sg_wifi_fails = 0;
            tal_wifi_station_disconnect();
            sg_wifi_up = false;
            sg_status = NET_ST_CONNECTING;
            last_attempt = 0;
        }
        if (sg_scan_req) {
            sg_scan_req = false;
            __wifi_scan();
            sg_scan_done = true;
        }
        if (!sg_wifi_up && (0 == last_attempt || now - last_attempt >= RECONNECT_INTERVAL_MS)) {
            last_attempt = now;
            __wifi_connect();
        }

        tal_semaphore_wait(sg_sem, 1000);

        if (!sg_wifi_up) {
            continue;
        }

        /* 1. settings changed on the device (or server has no backup yet) */
        __push_settings();

        /* 2. event report */
        tal_mutex_lock(sg_mutex);
        have = sg_has_pending;
        rep = sg_pending;
        sg_has_pending = false;
        tal_mutex_unlock(sg_mutex);
        if (have) {
            sg_status = NET_ST_SENDING;
            sg_status = (OPRT_OK == __post_reading(&rep, net_time_now())) ? NET_ST_SENT_OK : NET_ST_SEND_FAILED;
        }

        /* 3. config: message, settings from the server, clock */
        now = tal_system_get_millisecond();
        if (sg_cfg_requested || 0 == last_cfg || now - last_cfg >= CONFIG_POLL_MS) {
            sg_cfg_requested = false;
            last_cfg = now;
            __fetch_config();
        }

        /* 4. local-log backlog and finished visitor periods, one per round */
        if (__send_backlog_one() || __send_visitors_one() || __send_ad_one()) {
            tal_semaphore_post(sg_sem);  // more may be waiting
        }
    }
}

/* ---------------- public API ---------------- */

OPERATE_RET net_report_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    TUYA_CALL_ERR_RETURN(tal_mutex_create_init(&sg_mutex));
    TUYA_CALL_ERR_RETURN(tal_semaphore_create_init(&sg_sem, 0, 1));
    memset(&sg_cfg, 0, sizeof(sg_cfg));
    snprintf(sg_cfg.messages[0], NET_MSG_MAX, "%s", DEFAULT_MESSAGE);
    sg_cfg.count = 1;
    snprintf(sg_cfg.location, sizeof(sg_cfg.location), "%s", DEFAULT_LOCATION);
    sg_cfg.lat = DEFAULT_LAT;
    sg_cfg.lon = DEFAULT_LON;
    sg_cfg.moon_phase = -1;
    sg_cfg.version = 1;

    TUYA_CALL_ERR_RETURN(tal_wifi_init(__wifi_event_cb));
    TUYA_CALL_ERR_RETURN(tal_wifi_set_work_mode(WWM_STATION));

    THREAD_CFG_T thrd_param = {0};
    thrd_param.stackDepth = 1024 * 8;
    thrd_param.priority = THREAD_PRIO_3;
    thrd_param.thrdname = "net";
    TUYA_CALL_ERR_RETURN(tal_thread_create_and_start(&sg_net_thrd, NULL, NULL, __net_task, NULL, &thrd_param));

    return rt;
}

void net_report_send(const NET_REPORT_T *report)
{
    if (NULL == sg_mutex || NULL == report) {
        return;
    }
    tal_mutex_lock(sg_mutex);
    sg_pending = *report;
    sg_has_pending = true;
    tal_mutex_unlock(sg_mutex);
    tal_semaphore_post(sg_sem);
}

void net_config_get(NET_CONFIG_T *out)
{
    tal_mutex_lock(sg_mutex);
    *out = sg_cfg;
    tal_mutex_unlock(sg_mutex);
}

void net_message_random(char *out, size_t len)
{
    static int last = -1;
    int i;

    tal_mutex_lock(sg_mutex);
    i = (int)tkl_system_get_random(sg_cfg.count);
    if (sg_cfg.count > 1 && i == last) {
        i = (i + 1) % sg_cfg.count;
    }
    if (i < 0 || i >= sg_cfg.count) {
        i = 0;
    }
    last = i;
    snprintf(out, len, "%s", sg_cfg.messages[i]);
    tal_mutex_unlock(sg_mutex);
}

void net_config_refresh(void)
{
    sg_cfg_requested = true;
    tal_semaphore_post(sg_sem);
}

void net_ad_played(const char *text, const char *source, bool audience, uint32_t duration_ms)
{
    AD_EVENT_T *e;

    if (NULL == sg_mutex) {
        return;
    }
    tal_mutex_lock(sg_mutex);
    if (AD_QUEUE_LEN == sg_adq_cnt) {  // full: drop the oldest
        sg_adq_head = (sg_adq_head + 1) % AD_QUEUE_LEN;
        sg_adq_cnt--;
    }
    e = &sg_adq[(sg_adq_head + sg_adq_cnt) % AD_QUEUE_LEN];
    snprintf(e->text, sizeof(e->text), "%s", text);
    e->source = source;
    e->audience = audience;
    e->duration_ms = duration_ms;
    e->at = clock_now();
    sg_adq_cnt++;
    tal_mutex_unlock(sg_mutex);
    tal_semaphore_post(sg_sem);
}

void net_wifi_scan_start(void)
{
    sg_scan_done = false;
    sg_scan_req = true;
    tal_semaphore_post(sg_sem);
}

int net_wifi_scan_result(NET_AP_T *list, int max)
{
    int n;

    if (!sg_scan_done) {
        return -1;
    }
    n = (sg_ap_cnt < max) ? sg_ap_cnt : max;
    memcpy(list, sg_aps, n * sizeof(NET_AP_T));
    return n;
}

void net_wifi_changed(void)
{
    sg_wifi_change = true;
    tal_semaphore_post(sg_sem);
}

void net_wifi_ssid(char *out, size_t len)
{
    snprintf(out, len, "%s", sg_cur_ssid[0] ? sg_cur_ssid : WIFI_SSID);
}

void net_settings_changed(void)
{
    tal_semaphore_post(sg_sem);
}

NET_STATUS_E net_report_status(const char **ip)
{
    if (ip) {
        *ip = sg_wifi_up ? sg_ip : NULL;
    }
    return sg_status;
}
