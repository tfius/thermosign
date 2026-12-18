/**
 * @file thermosign.c
 * @brief ThermoSign: smart temperature sign on the Waveshare T5-E1 1.75" AMOLED.
 *
 * - Shows temperature/humidity (SHT40, DHT11 fallback), a thermostat setpoint and a chart.
 * - On wake-up: big temperature -> shrinks -> a message from the server scrolls -> chart.
 * - Screen stays on 15 s after the last touch/button; then it fades out (the temperature grows
 *   back to the middle as it dissolves). The motion sensor is ignored while the screen is on and
 *   listened to again once it starts fading: motion then brings it back (a "heartbeat"), or
 *   wakes it up when it is off.
 * - Wake-up: big temperature with the time under it; the time dissolves, the temperature
 *   shrinks to the top, an ad scrolls by.
 * - Below it, views step on every ~3.75 s of the 15 s countdown, 4 per wake-up, the next
 *   wake-up continuing where the last one stopped: clock, 1 h (+ forecast), 24 h
 *   (+ yesterday), trend, today (min/max, heating, comfort), visitors, outside weather, sky
 *   (sun over the horizon with sunrise/sunset), moon (drawn in its phase).
 *   A tap moves to the next view; after a full round a tap plays an ad.
 * - Visitors are counted from the motion sensor per day/week/month (stats.c). A tap jumps to the next view (and restarts the countdown); a tap on the
 *   trend plays a random ad from the server, then it starts again at 1 h.
 * - Settings (gear icon, PIN): thermostat setpoint, alarm limits, server addresses, PIN.
 *   Synced with the thermostat server per device ID (see settings.h). "HEAT" = simulated
 *   heating demand (temperature below the setpoint).
 * - Alarm: temperature outside min/max -> red banner + beeps; tap to mute.
 * - Hourly averages go to a local log in flash and are delivered to the server (later, if
 *   offline). Every tap on the background also sends the current reading.
 * - Every minute a reading is appended to a CSV file per day on the microSD card.
 *
 * Wiring (header H3):
 *   SHT40    VCC -> pin 3 (3V3), GND -> pin 2, SCL  -> pin 4 (IO14), SDA -> pin 5 (IO15)
 *   HC-SR501 VCC -> pin 1 (5V),  GND -> pin 2, OUT  -> pin 8 (IO47)
 *   DHT11 (only used if no SHT40 answers): DATA -> pin 7 (IO17), VCC -> 3V3, GND -> GND
 */
#include <stdlib.h>
#include <string.h>

#include "tuya_cloud_types.h"

#include "tal_api.h"
#include "tal_kv.h"
#include "tkl_output.h"
#include "tkl_gpio.h"
#include "tkl_system.h"

#include "board_com_api.h"
#include "tdl_button_manage.h"

#include "app_config.h"
#include "astro.h"
#include "buzzer.h"
#include "clock.h"
#include "dht11.h"
#include "net_report.h"
#include "sdlog.h"
#include "settings.h"
#include "sht40.h"
#include "stats.h"
#include "thermo_log.h"
#include "ui.h"
#include "i18n.h"

/***********************************************************
*************************micro define***********************
***********************************************************/
#define DHT11_PIN           TUYA_GPIO_NUM_17
#define PIR_PIN             TUYA_GPIO_NUM_47
#define PWR_BUTTON_PIN      TUYA_GPIO_NUM_18  // owned by the board (long press = power off), we only read it
#define SHT40_I2C_PORT      TUYA_I2C_NUM_1    // hardware I2C1 is available on IO14/IO15
#define SHT40_SCL_PIN       TUYA_GPIO_NUM_14
#define SHT40_SDA_PIN       TUYA_GPIO_NUM_15

#define LOOP_PERIOD_MS      100
#define SENSOR_INTERVAL_MS  (2 * 1000)
#define SCREEN_TIMEOUT_MS   (15 * 1000)
#define SCREEN_BRIGHTNESS   100
#define DHT11_FAILS_BEFORE_BACKOFF 5
#define DHT11_BACKOFF_MS    (30 * 1000)  // then probe for a DHT11 only this often
#define SETTINGS_IDLE_MS    (30 * 1000)  // settings close after this long without a touch

#define HEAT_HYST_X10       3  // heating on below setpoint-0.3, off above setpoint+0.3
#define ALARM_HYST_X10      3  // alarm clears 0.3 °C back inside the limit

#define BUCKET_SHORT_MS     (5 * 60 * 1000)
#define BUCKET_LONG_MS      (60 * 60 * 1000)
#define HIST_SHORT_LEN      12  // 12 x 5 min = 1 h
#define HIST_LONG_LEN       24  // 24 x 1 h  = 24 h

/***********************************************************
***********************typedef define***********************
***********************************************************/
typedef enum {
    SCREEN_ON = 0,
    SCREEN_FADING,
    SCREEN_OFF,
} SCREEN_STATE_E;

typedef enum {
    MODE_NORMAL = 0,
    MODE_PIN,        // PIN check before the menu
    MODE_MENU,
    MODE_EDIT_NUM,   // setpoint / alarm limit
    MODE_EDIT_IP,
    MODE_PIN_NEW1,
    MODE_PIN_NEW2,
    MODE_EDIT_HOUR,  // set the time by hand: hour, then minute
    MODE_EDIT_MIN,
    MODE_WIFI_SCAN,  // Wi-Fi: scanning, list, password
    MODE_WIFI_LIST,
    MODE_WIFI_PASS,
} UI_MODE_E;

typedef struct {
    int32_t sum;
    uint32_t cnt;
} TEMP_ACC_T;

typedef struct {
    int16_t val[HIST_LONG_LEN];  // completed buckets, oldest first
    uint8_t len;
    uint8_t max;
    TEMP_ACC_T acc;       // current (unfinished) bucket
    SYS_TIME_T start_ms;  // start of current bucket
    uint32_t bucket_ms;
} TEMP_HIST_T;

/***********************************************************
***********************variable define**********************
***********************************************************/
static THREAD_HANDLE sg_main_thrd = NULL;
static TDL_BUTTON_HANDLE sg_button_hdl = NULL;
static volatile bool sg_button_evt = false;

static TEMP_HIST_T sg_hist_short;
static TEMP_HIST_T sg_hist_long;
typedef enum {
    VIEW_CLOCK = 0,
    VIEW_1H,
    VIEW_24H,
    VIEW_TREND,
    VIEW_TODAY,
    VIEW_VISITORS,
    VIEW_WEATHER,
    VIEW_SUN,
    VIEW_SKY,
    VIEW_COUNT
} VIEW_E;
#define VIEW_STEP_MS   3750  // auto-advance during the 15 s countdown ...
#define VIEWS_PER_WAKE 4     // ... so 4 views per wake-up
#define WEATHER_MAX_AGE_S (3 * 3600)  // older outside weather (no internet / server) is not shown
#define SHIFT_EVERY_MS    (2 * 60 * 1000)  // AMOLED burn-in protection: move the content this often ...
#define FORECAST_PTS  6           // 30 min ahead on the 1 h chart

static int sg_view_base = VIEW_CLOCK;  // view the countdown started from (a tap moves it on)
static int sg_view = VIEW_CLOCK;       // view on screen
static int sg_next_view = VIEW_CLOCK;  // where the next wake-up starts
static bool sg_wx_ok = false;          // outside weather available (view shown only then)
static bool sg_sky_ok = false;         // moon phase available
static bool sg_sun_ok = false;         // sunrise/sunset and the clock available
static bool sg_msg_had_clock = false;  // the running message shows the clock under it
/* proof of play: the message on screen now */
static char sg_ad_text[NET_MSG_MAX];
static const char *sg_ad_source = "wake";
static bool sg_ad_audience = false;
static SYS_TIME_T sg_ad_start = 0;
static uint32_t sg_shift_idx = 0;       // ... through these offsets (px), on every wake-up too
static const int8_t sg_shift[][2] = {{0, 0}, {3, 1}, {1, 3}, {-2, 2}, {-3, -1}, {-1, -3}, {2, -2}, {3, 3}, {-3, 3}};

static void __shift_next(void)
{
    sg_shift_idx = (sg_shift_idx + 1) % (sizeof(sg_shift) / sizeof(sg_shift[0]));
    ui_set_shift(sg_shift[sg_shift_idx][0], sg_shift[sg_shift_idx][1]);
}
static int16_t sg_yesterday[HIST_LONG_LEN + 1];  // same hours 24 h earlier, for the 24 h chart
static SCREEN_STATE_E sg_screen = SCREEN_OFF;

static DHT11_DATA_T sg_data = {0};
static OPERATE_RET sg_data_rt = OPRT_TIMEOUT;
static const char *sg_sensor_name = "none";
static bool sg_motion = false;

static TS_SETTINGS_T sg_set;
static uint32_t sg_set_ver = 0;
static bool sg_heating = false;
static UI_ALARM_E sg_alarm = UI_ALARM_NONE;
static bool sg_alarm_muted = false;

static UI_MODE_E sg_mode = MODE_NORMAL;
static int sg_edit_item = 0;
static char sg_new_pin[SETTINGS_PIN_LEN + 1];
static int sg_new_hour = 0;
static NET_AP_T sg_aps[NET_AP_MAX];
static int sg_ap_n = 0;
static char sg_pick_ssid[SETTINGS_SSID_LEN];

/***********************************************************
***********************function define**********************
***********************************************************/
static bool __data_valid(void)
{
    return OPRT_OK == sg_data_rt;
}

static void __fmt_temp(char *buf, size_t len, bool valid, int32_t v)
{
    if (!valid) {
        snprintf(buf, len, "%s", T(S_OFF));
        return;
    }
    snprintf(buf, len, "%s%d.%d°", (v < 0) ? "-" : "", (int)(abs(v) / 10), (int)(abs(v) % 10));
}

/* ---------------- temperature history ---------------- */

static void __hist_init(TEMP_HIST_T *hist, uint8_t max, uint32_t bucket_ms, SYS_TIME_T now)
{
    memset(hist, 0, sizeof(*hist));
    hist->max = max;
    hist->bucket_ms = bucket_ms;
    hist->start_ms = now;
}

static int16_t __acc_avg(const TEMP_ACC_T *acc)
{
    return acc->cnt ? (int16_t)(acc->sum / (int32_t)acc->cnt) : TEMP_NONE;
}

static void __hist_add(TEMP_HIST_T *hist, int16_t temp_x10)
{
    hist->acc.sum += temp_x10;
    hist->acc.cnt++;
}

/* Close finished buckets. Returns true if one closed; *closed gets the last closed average. */
static bool __hist_tick(TEMP_HIST_T *hist, SYS_TIME_T now, int16_t *closed)
{
    bool changed = false;

    while (now - hist->start_ms >= hist->bucket_ms) {
        if (hist->len < hist->max) {
            hist->len++;
        } else {
            memmove(&hist->val[0], &hist->val[1], (hist->max - 1) * sizeof(hist->val[0]));
        }
        hist->val[hist->len - 1] = __acc_avg(&hist->acc);
        if (closed) {
            *closed = hist->val[hist->len - 1];
        }
        memset(&hist->acc, 0, sizeof(hist->acc));
        hist->start_ms += hist->bucket_ms;
        changed = true;
    }
    return changed;
}

/* ---------------- UI refresh helpers ---------------- */

static void __refresh_values(void)
{
    ui_set_values(__data_valid(), sg_data.temp_x10, sg_data.humi_x10, T(S_NO_SENSOR));
}

/* Completed buckets (oldest first, gaps padded on the left) + the running one: max+1 points. */
static uint32_t __hist_points(const TEMP_HIST_T *hist, int16_t *pts)
{
    uint32_t points = hist->max + 1, pad = hist->max - hist->len, i;

    for (i = 0; i < points; i++) {
        pts[i] = (i < pad) ? TEMP_NONE : (i < hist->max) ? hist->val[i - pad] : __acc_avg(&hist->acc);
    }
    return points;
}

/* Valid points in a history (completed buckets + the running one). */
static uint32_t __valid_points(const TEMP_HIST_T *hist)
{
    int16_t pts[HIST_LONG_LEN + 1];
    uint32_t n = __hist_points(hist, pts), i, cnt = 0;

    for (i = 0; i < n; i++) {
        cnt += (TEMP_NONE != pts[i]);
    }
    return cnt;
}

/* Least-squares slope over the 1 h points: °C x10 per 5 min step. False if < 3 points. */
static bool __trend(float *slope, int16_t *now)
{
    int16_t pts[HIST_SHORT_LEN + 1];
    uint32_t n = __hist_points(&sg_hist_short, pts), i, cnt = 0;
    float sx = 0, sy = 0, sxx = 0, sxy = 0, d;

    for (i = 0; i < n; i++) {
        if (TEMP_NONE == pts[i]) {
            continue;
        }
        sx += i;
        sy += pts[i];
        sxx += (float)i * i;
        sxy += (float)i * pts[i];
        cnt++;
        *now = pts[i];
    }
    d = cnt * sxx - sx * sx;
    if (cnt < 3 || d == 0) {
        return false;
    }
    *slope = (cnt * sxy - sx * sy) / d;
    return true;
}

static void __show_trend(bool animate)
{
    int16_t pts[HIST_LONG_LEN + 1], now = 0, lo = INT16_MAX, hi = INT16_MIN;
    uint32_t n = __hist_points(&sg_hist_long, pts), i;
    float slope = 0;
    bool ok = __trend(&slope, &now);

    for (i = 0; i < n; i++) {
        if (TEMP_NONE != pts[i]) {
            lo = (pts[i] < lo) ? pts[i] : lo;
            hi = (pts[i] > hi) ? pts[i] : hi;
        }
    }
    ui_show_trend(ok, (int16_t)(slope * 12), (int16_t)(now + slope * FORECAST_PTS), lo <= hi, lo, hi, animate);
}

static uint32_t __valid_points(const TEMP_HIST_T *hist);
static bool __trend(float *slope, int16_t *now);

/* A view is only shown when it has something to show (no data / no clock / no internet). */
static bool __view_ok(int v)
{
    float slope;
    int16_t now;
    STATS_T st;

    switch (v) {
    case VIEW_CLOCK:
    case VIEW_SUN:
    case VIEW_SKY:
        return sg_sky_ok;  // clock known
    case VIEW_1H:
        return __valid_points(&sg_hist_short) >= 2;
    case VIEW_24H:
        return __valid_points(&sg_hist_long) >= 2;
    case VIEW_TREND:
        return __trend(&slope, &now);
    case VIEW_TODAY:
        tstats_get(&st);
        return st.minmax_valid && OPRT_OK == sg_data_rt;
    case VIEW_VISITORS:
        return sg_set.show_visitors;
    case VIEW_WEATHER:
        return sg_wx_ok;
    default:
        return true;
    }
}

static int __view_next(int v)
{
    for (int i = 1; i <= VIEW_COUNT; i++) {
        if (__view_ok((v + i) % VIEW_COUNT)) {
            return (v + i) % VIEW_COUNT;
        }
    }
    return v;
}

static int __view_at(int base, uint32_t step)
{
    int v = __view_ok(base) ? base : __view_next(base);

    while (step--) {
        v = __view_next(v);
    }
    return v;
}

static const char *__comfort(uint32_t *color)
{
    int16_t t = sg_data.temp_x10;
    uint16_t h = sg_data.humi_x10;

    if (OPRT_OK != sg_data_rt) {
        *color = 0x9AA3AD;
        return T(S_NO_SENSOR);
    }
    if (t < 180) {
        *color = 0x7FB8FF;
        return T(S_COOL);
    }
    if (t > 250) {
        *color = 0xFF7A50;
        return T(S_WARM);
    }
    if (h < 300) {
        *color = 0xFFD25A;
        return T(S_BIT_DRY);
    }
    if (h > 650) {
        *color = 0x7FB8FF;
        return T(S_HUMID);
    }
    *color = 0x3DDC84;
    return T(S_COMFORTABLE);
}

static void __fmt_t(char *buf, size_t len, int32_t v)
{
    snprintf(buf, len, "%s%d.%d", (v < 0) ? "-" : "", (int)(abs(v) / 10), (int)(abs(v) % 10));
}

static void __show_info_view(bool animate)
{
    char big[24], l1[48], l2[64], l3[64], cap[64], t[12], t2[12];
    uint32_t color = 0xFFFFFF;
    STATS_T st;

    tstats_get(&st);
    if (VIEW_TODAY == sg_view) {
        const char *c = __comfort(&color);
        if (st.minmax_valid) {
            __fmt_t(t, sizeof(t), st.tmin_x10);
            snprintf(l2, sizeof(l2), T(S_LOW_AT), t, st.tmin_h, st.tmin_m);
            __fmt_t(t, sizeof(t), st.tmax_x10);
            snprintf(l3, sizeof(l3), T(S_HIGH_AT), t, st.tmax_h, st.tmax_m);
        } else {
            snprintf(l2, sizeof(l2), "%s", T(S_NO_READINGS_TODAY));
            l3[0] = '\0';
        }
        if (st.heat_s >= 60) {
            snprintf(cap, sizeof(cap), T(S_TODAY_HEATING), (unsigned)(st.heat_s / 3600),
                     (unsigned)(st.heat_s / 60 % 60));
        } else {
            snprintf(cap, sizeof(cap), "%s", T(S_TODAY_NO_HEATING));
        }
        ui_show_info(0x3DDC84 == color ? ICON_FACE_GOOD : ICON_FACE_OK, color, NULL, c, color, l2, l3, cap, animate);
    } else if (VIEW_VISITORS == sg_view) {
        snprintf(big, sizeof(big), "%u", (unsigned)st.day);
        snprintf(l2, sizeof(l2), T(S_WEEK_MONTH), (unsigned)st.week, (unsigned)st.month);
        snprintf(cap, sizeof(cap), T(S_VISITORS_YESTERDAY), (unsigned)st.yesterday);
        ui_show_info(ICON_PERSON, 0x9AA3AD, big, T(1 == st.day ? S_VISITOR_TODAY : S_VISITORS_TODAY), 0x9AA3AD, l2, NULL,
                     cap, animate);
    } else {  // weather
        NET_CONFIG_T c;
        net_config_get(&c);
        __fmt_t(t, sizeof(t), c.wx_temp_x10);
        snprintf(big, sizeof(big), "%s °C", t);
        snprintf(l2, sizeof(l2), T(S_WIND), c.wx_wind_kmh, c.wx_dir);
        if (OPRT_OK == sg_data_rt) {
            __fmt_t(t2, sizeof(t2), sg_data.temp_x10);
            snprintf(l3, sizeof(l3), T(S_INSIDE), t2);
        } else {
            l3[0] = '\0';
        }
        snprintf(l1, sizeof(l1), "%s", i18n_wmo(c.wx_code));
        snprintf(cap, sizeof(cap), T(S_OUTSIDE), c.location);
        ui_show_info(icon_for_wmo(c.wx_code, c.wx_is_day), 0, big, l1, 0xFFFFFF, l2, l3, cap, animate);
    }
}

static void __refresh_chart(bool animate)
{
    int16_t pts[HIST_LONG_LEN + 1 + FORECAST_PTS], fc[HIST_LONG_LEN + 1 + FORECAST_PTS];
    UI_CHART_T c = {0};
    uint32_t n, i;
    int16_t now;
    float slope;

    if (VIEW_TREND == sg_view) {
        __show_trend(animate);
        return;
    }
    if (VIEW_CLOCK == sg_view) {
        ui_show_clock(animate);
        return;
    }
    if (VIEW_SKY == sg_view) {  // moon
        NET_CONFIG_T c;
        ASTRO_MOON_T m;
        char l3[40], cap[64];

        net_config_get(&c);
        astro_moon(clock_now(), &m);
        if (m.days_to_full <= 0 || m.days_to_full >= 29) {
            snprintf(l3, sizeof(l3), "%s", T(S_FULL_MOON_TONIGHT));
        } else {
            i18n_full_moon_in(l3, sizeof(l3), m.days_to_full);
        }
        snprintf(cap, sizeof(cap), T(S_MOON), c.location);
        ui_show_moon(m.phase, m.name, m.illum, l3, cap, animate);
        return;
    }
    if (VIEW_SUN == sg_view) {
        NET_CONFIG_T c;
        CLOCK_TM_T tm;
        char mid[40], cap[64], rs[8], ss[8];
        int16_t rise, set;
        int32_t now, left, len;
        uint32_t epoch = clock_now();
        bool up;

        net_config_get(&c);
        clock_local(&tm);
        if (!astro_sun(epoch, clock_zone_s(epoch), c.lat, c.lon, &rise, &set)) {
            ui_show_sun(false, 0, "", "", T(S_NO_SUNRISE), T(S_SUN), animate);
            return;
        }
        now = tm.hour * 60 + tm.min;
        up = now >= rise && now < set;
        left = up ? set - now : (now < rise ? rise - now : rise + 24 * 60 - now);
        len = set - rise;
        snprintf(rs, sizeof(rs), "%02d:%02d", rise / 60, rise % 60);
        snprintf(ss, sizeof(ss), "%02d:%02d", set / 60, set % 60);
        snprintf(mid, sizeof(mid), T(up ? S_SUNSET_IN : S_SUNRISE_IN), (int)(left / 60), (int)(left % 60));
        snprintf(cap, sizeof(cap), T(S_SUN_DAYLIGHT), (int)(len / 60), (int)(len % 60));
        ui_show_sun(up, len > 0 ? (now - rise) * 1000 / len : 0, rs, ss, mid, cap, animate);
        return;
    }
    if (VIEW_TODAY == sg_view || VIEW_VISITORS == sg_view || VIEW_WEATHER == sg_view) {
        __show_info_view(animate);
        return;
    }
    c.setpoint_x10 = sg_set.setpoint_x10;
    c.min_set = sg_set.min_set;
    c.max_set = sg_set.max_set;
    c.min_x10 = sg_set.min_x10;
    c.max_x10 = sg_set.max_x10;
    c.vals = pts;

    if (VIEW_24H == sg_view) {
        c.name = T(S_24H);
        c.n = __hist_points(&sg_hist_long, pts);
        c.ghost = sg_yesterday;
    } else {
        /* 1 h + 30 min forecast continuing from the latest point */
        c.name = T(S_1H);
        n = __hist_points(&sg_hist_short, pts);
        c.n = n + FORECAST_PTS;
        for (i = 0; i < c.n; i++) {
            fc[i] = TEMP_NONE;
        }
        for (i = n; i < c.n; i++) {
            pts[i] = TEMP_NONE;
        }
        if (__trend(&slope, &now) && TEMP_NONE != pts[n - 1]) {
            fc[n - 1] = pts[n - 1];
            for (i = 1; i <= FORECAST_PTS; i++) {
                fc[n - 1 + i] = (int16_t)(pts[n - 1] + slope * i);
            }
            c.forecast = fc;
        }
    }
    ui_show_chart(&c, animate);
}

/* Yesterday's same hours from the local log (48 h): chart index i = today's hour i. */
static void __yesterday_update(void)
{
    int16_t log48[THERMO_LOG_LEN];
    int32_t n = (int32_t)thermo_log_recent(log48, THERMO_LOG_LEN), i, idx;

    for (i = 0; i <= HIST_LONG_LEN; i++) {
        idx = n - 2 * HIST_LONG_LEN + i;
        sg_yesterday[i] = (idx >= 0 && idx < n) ? log48[idx] : TEMP_NONE;
    }
}

#define STATUS_SHOW_MS 1000  // "sent OK" / the IP after connecting disappear after this long

static SYS_TIME_T sg_net_changed = 0;

static void __refresh_net(void)
{
    const char *ip = NULL;
    char buf[48];
    NET_STATUS_E st = net_report_status(&ip);

    if ((NET_ST_CONNECTED == st || NET_ST_SENT_OK == st) &&
        tal_system_get_millisecond() - sg_net_changed >= STATUS_SHOW_MS) {
        ui_set_net_status("");  // all good: keep the top clean
        return;
    }
    switch (st) {
    case NET_ST_CONNECTING:
        snprintf(buf, sizeof(buf), "%s", T(S_WIFI_CONNECTING));
        break;
    case NET_ST_CONNECTED:
        snprintf(buf, sizeof(buf), T(S_WIFI_IP), ip ? ip : "");
        break;
    case NET_ST_SENDING:
        snprintf(buf, sizeof(buf), "%s", T(S_SENDING));
        break;
    case NET_ST_SENT_OK:
        snprintf(buf, sizeof(buf), "%s", T(S_SENT_OK));
        break;
    default:
        snprintf(buf, sizeof(buf), "%s", T(S_SEND_FAILED));
        break;
    }
    ui_set_net_status(buf);
}

static void __refresh_thermostat(void)
{
    ui_set_setpoint(sg_set.setpoint_x10, sg_heating);
}

static void __refresh_alarm(void)
{
    int16_t limit = (UI_ALARM_HIGH == sg_alarm) ? sg_set.max_x10 : sg_set.min_x10;
    ui_set_alarm(sg_alarm, sg_data.temp_x10, limit, sg_alarm_muted);
}

static void __refresh_all(void);

/* A random message from the server; the built-in default in the UI language. */
static void __pick_message(char *msg, size_t len)
{
    net_message_random(msg, len);
    if (0 == strcmp(msg, DEFAULT_MESSAGE)) {
        snprintf(msg, len, "%s", T(S_DEFAULT_MESSAGE));
    }
}

/* Switch the UI to the language in the settings (no-op when it is already). */
static void __apply_lang(void)
{
    if ((LANG_E)sg_set.lang == i18n_get()) {
        return;
    }
    i18n_set((LANG_E)sg_set.lang);
    PR_NOTICE("language: %s", i18n_code(i18n_get()));
    ui_lang_changed();
    __refresh_all();
}

static void __refresh_all(void)
{
    __refresh_values();
    __refresh_chart(false);
    __refresh_net();
    __refresh_thermostat();
    __refresh_alarm();
}

/* ---------------- reporting ---------------- */

static void __report(const char *reason)
{
    NET_REPORT_T rep = {
        .reason = reason,
        .temp_valid = __data_valid(),
        .temp_x10 = sg_data.temp_x10,
        .humi_x10 = sg_data.humi_x10,
        .motion = sg_motion,
        .sensor = sg_sensor_name,
        .setpoint_x10 = sg_set.setpoint_x10,
        .heating = sg_heating,
        .alarm = (UI_ALARM_HIGH == sg_alarm) ? "high" : (UI_ALARM_LOW == sg_alarm) ? "low" : "none",
    };
    STATS_T st;

    tstats_get(&st);
    rep.visitors_today = st.day;
    net_report_send(&rep);
}

/* ---------------- sensor ---------------- */

#if DEMO_WHEN_NO_SENSOR
/* ---- demo data (no sensor connected): 19-21 °C daily wave + small swings + noise ---- */

static int32_t __sin1000(uint32_t phase, uint32_t period)  // 1000 * sin(2*pi*phase/period)
{
    static const int16_t tbl[64] = {0, 98, 195, 290, 383, 471, 556, 634, 707, 773, 831, 882, 924, 957, 981, 995, 1000, 995, 981, 957, 924, 882, 831, 773, 707, 634, 556, 471, 383, 290, 195, 98, 0, -98, -195, -290, -383, -471, -556, -634, -707, -773, -831, -882, -924, -957, -981, -995, -1000, -995, -981, -957, -924, -882, -831, -773, -707, -634, -556, -471, -383, -290, -195, -98};
    uint32_t p = (uint32_t)(((uint64_t)(phase % period) * 64 * 256) / period);  // 8.8 fixed point index
    int32_t a = tbl[(p >> 8) & 63], b = tbl[((p >> 8) + 1) & 63];

    return a + (b - a) * (int32_t)(p & 0xFF) / 256;
}

static uint32_t __demo_now_s(void)
{
    return (uint32_t)(tal_system_get_millisecond() / 1000) + 14 * 3600;  // start "in the afternoon"
}

static int16_t __demo_temp(uint32_t t)
{
    return (int16_t)(200 + __sin1000(t + 18 * 3600, 24 * 3600) / 100   // +-1.0 °C over the day
                     + __sin1000(t, 37 * 60) / 333);                     // +-0.3 °C every ~37 min
}

static void __demo_sample(DHT11_DATA_T *out)
{
    uint32_t t = __demo_now_s();

    out->temp_x10 = (int16_t)(__demo_temp(t) + tkl_system_get_random(3) - 1);  // +-0.1 noise
    out->humi_x10 = (uint16_t)(450 - __sin1000(t + 18 * 3600, 24 * 3600) / 20);
}

/* Fill the chart with a made-up past so it shows something right away. */
static void __demo_prefill(void)
{
    uint32_t t = __demo_now_s(), i;

    sg_hist_short.len = sg_hist_short.max;
    for (i = 0; i < sg_hist_short.max; i++) {
        sg_hist_short.val[i] = __demo_temp(t - (sg_hist_short.max - i) * (BUCKET_SHORT_MS / 1000));
    }
    if (0 == sg_hist_long.len) {  // keep a real 24 h history from the local log
        sg_hist_long.len = sg_hist_long.max;
        for (i = 0; i < sg_hist_long.max; i++) {
            sg_hist_long.val[i] = __demo_temp(t - (sg_hist_long.max - i) * (BUCKET_LONG_MS / 1000));
        }
        for (i = 0; i <= sg_hist_long.max; i++) {  // and a made-up yesterday
            sg_yesterday[i] = (int16_t)(__demo_temp(t - (sg_hist_long.max - i) * (BUCKET_LONG_MS / 1000) - 86400) +
                                        __sin1000(i * 997, 7000) / 250);
        }
    }
}
#endif

/* Prefer SHT40; fall back to DHT11 (and demo data, if enabled). Checked on every read, so a
 * sensor can be plugged in live. */
static OPERATE_RET __sensor_read(DHT11_DATA_T *out)
{
    const char *name = "none";
    OPERATE_RET rt;

    static uint32_t dht_fails = 0;
    static SYS_TIME_T dht_last_try = 0;
    SYS_TIME_T now = tal_system_get_millisecond();

    rt = sht40_read(SHT40_I2C_PORT, &out->temp_x10, &out->humi_x10);
    if (OPRT_OK == rt) {
        name = "sht40";
    } else if (dht_fails < DHT11_FAILS_BEFORE_BACKOFF || now - dht_last_try >= DHT11_BACKOFF_MS) {
        /* the DHT11 read briefly masks interrupts, so don't keep probing for one that isn't there */
        dht_last_try = now;
        rt = dht11_read(DHT11_PIN, out);
        if (OPRT_OK == rt) {
            name = "dht11";
            dht_fails = 0;
        } else {
            dht_fails++;
        }
    }
#if DEMO_WHEN_NO_SENSOR
    if (OPRT_OK != rt) {
        __demo_sample(out);
        name = "demo";
        rt = OPRT_OK;
    }
#endif
    if (name != sg_sensor_name) {
        PR_NOTICE("sensor: %s", name);
        sg_sensor_name = name;
    }
    return rt;
}

/* ---------------- thermostat & alarm ---------------- */

/* Returns true if the heating state changed. */
static bool __thermostat_update(void)
{
    bool heat = sg_heating;

    if (!__data_valid()) {
        heat = false;
    } else if (sg_heating && sg_data.temp_x10 >= sg_set.setpoint_x10 + HEAT_HYST_X10) {
        heat = false;
    } else if (!sg_heating && sg_data.temp_x10 <= sg_set.setpoint_x10 - HEAT_HYST_X10) {
        heat = true;
    }
    if (heat != sg_heating) {
        sg_heating = heat;
        PR_NOTICE("thermostat: heating %s", heat ? "ON" : "off");
        return true;
    }
    return false;
}

/* Returns true if the alarm state changed. */
static bool __alarm_update(void)
{
    UI_ALARM_E a = UI_ALARM_NONE;
    int16_t t = sg_data.temp_x10;

    if (__data_valid()) {
        if (sg_set.max_set && (t > sg_set.max_x10 || (UI_ALARM_HIGH == sg_alarm && t > sg_set.max_x10 - ALARM_HYST_X10))) {
            a = UI_ALARM_HIGH;
        } else if (sg_set.min_set &&
                   (t < sg_set.min_x10 || (UI_ALARM_LOW == sg_alarm && t < sg_set.min_x10 + ALARM_HYST_X10))) {
            a = UI_ALARM_LOW;
        }
    }
    if (a == sg_alarm) {
        return false;
    }

    sg_alarm = a;
    sg_alarm_muted = false;
    buzzer_alarm(UI_ALARM_NONE != a);
    PR_NOTICE("alarm: %s", (UI_ALARM_HIGH == a) ? "HIGH" : (UI_ALARM_LOW == a) ? "LOW" : "cleared");
    __report((UI_ALARM_HIGH == a) ? "alarm_high" : (UI_ALARM_LOW == a) ? "alarm_low" : "alarm_clear");
    return true;
}

/* ---------------- screen power ---------------- */

/* The screen is never dimmed with the backlight: brightness commands share the QSPI bus with
 * frame transfers, and one landing mid-frame during an animation can leave the CO5300 dark.
 * "Off" is an all-black frame instead (AMOLED black = pixels off). */

static void __screen_wake(void)
{
    if (SCREEN_ON == sg_screen) {
        return;
    }
    if (SCREEN_OFF == sg_screen) {
        char msg[NET_MSG_MAX];

        char clk[8] = "";
        CLOCK_TM_T tm;

        sg_view_base = sg_view = __view_at(sg_next_view, 0);
        __shift_next();  // a new position on every wake-up
        __refresh_all();
        ui_blank(false);
        __pick_message(msg, sizeof(msg));
        if (clock_local(&tm)) {
            snprintf(clk, sizeof(clk), "%02d:%02d", tm.hour, tm.min);
        }
        sg_msg_had_clock = (0 != clk[0]);
        snprintf(sg_ad_text, sizeof(sg_ad_text), "%s", msg);
        sg_ad_source = "wake";
        sg_ad_audience = false;
        sg_ad_start = tal_system_get_millisecond();
        ui_play_intro(msg, clk);
        net_config_refresh();  // pick up new messages / settings from the server
        tal_system_sleep(60);  // let LVGL draw the first frame before lighting up
    } else {
        ui_restore_main();  // woken up during the fade-out
        __refresh_chart(false);  // the view below (the clock went with the outro)
    }
    sg_screen = SCREEN_ON;
    PR_NOTICE("screen on");
}

static void __screen_off(void)
{
    /* CO5300 minimum brightness is not fully dark, so also blank the content (black = pixels off). */
    if (MODE_NORMAL != sg_mode) {
        ui_close_overlays();
        sg_mode = MODE_NORMAL;
    }
    ui_skip_intro();
    ui_stop_ad();
    ui_blank(true);
    sg_screen = SCREEN_OFF;
    PR_NOTICE("screen off");
}

static void __screen_fade_step(uint32_t elapsed_ms)
{
    if (elapsed_ms >= ui_outro_ms()) {
        __screen_off();
    }
}

/* ---------------- buttons ---------------- */

static void __button_cb(char *name, TDL_BUTTON_TOUCH_EVENT_E event, void *argc)
{
    (void)name;
    (void)event;
    (void)argc;
    sg_button_evt = true;
}

static void __button_init(void)
{
    /* The board registers the user button (IO12) hardware but does not create it. */
    TDL_BUTTON_CFG_T cfg = {.long_start_valid_time = 3000,
                            .long_keep_timer = 1000,
                            .button_debounce_time = 50,
                            .button_repeat_valid_count = 2,
                            .button_repeat_valid_time = 500};

    if (OPRT_OK != tdl_button_create(BUTTON_NAME, &cfg, &sg_button_hdl)) {
        PR_ERR("button %s create failed", BUTTON_NAME);
        return;
    }
    tdl_button_event_register(sg_button_hdl, TDL_BUTTON_PRESS_DOWN, __button_cb);
    tdl_button_event_register(sg_button_hdl, TDL_BUTTON_LONG_PRESS_HOLD, __button_cb);
}

/* ---------------- settings flow ---------------- */

static void __menu_show(void)
{
    static char sp[16], mn[16], mx[16], tm_s[8], tz[16];
    const char *vals[UI_MENU_COUNT] = {0};
    CLOCK_TM_T tm;

    if (clock_local(&tm)) {
        snprintf(tm_s, sizeof(tm_s), "%02d:%02d", tm.hour, tm.min);
    } else {
        snprintf(tm_s, sizeof(tm_s), "--:--");
    }
    ui_fmt_tz(tz, sizeof(tz), sg_set.tz_min);
    vals[UI_MENU_TIME] = tm_s;
    vals[UI_MENU_TZ] = tz;
    vals[UI_MENU_DST] = T(sg_set.dst ? S_EU_AUTO : S_OFF);
    {
        static char loc[40];
        NET_CONFIG_T c;
        net_config_get(&c);
        snprintf(loc, sizeof(loc), "%s", c.location[0] ? c.location : T(S_SET_ON_SERVER));
        vals[UI_MENU_LOCATION] = loc;
    }
    vals[UI_MENU_VISITORS] = T(sg_set.show_visitors ? S_SHOWN : S_HIDDEN);
    vals[UI_MENU_VISIT_SOUND] = T(sg_set.visitor_sound ? S_ON : S_OFF);
    vals[UI_MENU_SHOW_HEAT] = T(sg_set.show_thermostat ? S_SHOWN : S_HIDDEN);
    vals[UI_MENU_SHOW_HUMI] = T(sg_set.show_humidity ? S_SHOWN : S_HIDDEN);
    vals[UI_MENU_LANG] = i18n_lang_name(i18n_get());
    {
        static char ws[36];
        net_wifi_ssid(ws, sizeof(ws));
        vals[UI_MENU_WIFI] = ws;
    }

    __fmt_temp(sp, sizeof(sp), true, sg_set.setpoint_x10);
    __fmt_temp(mn, sizeof(mn), sg_set.min_set, sg_set.min_x10);
    __fmt_temp(mx, sizeof(mx), sg_set.max_set, sg_set.max_x10);
    vals[UI_MENU_THERMOSTAT] = sp;
    vals[UI_MENU_MIN] = mn;
    vals[UI_MENU_MAX] = mx;
    vals[UI_MENU_LOG_IP] = sg_set.log_ip;
    vals[UI_MENU_MSG_IP] = sg_set.msg_ip;
    vals[UI_MENU_THERMO_IP] = sg_set.thermo_ip;
    vals[UI_MENU_PIN] = "****";
    ui_menu_show(vals);
    sg_mode = MODE_MENU;
}

static void __settings_close(void)
{
    ui_close_overlays();
    sg_mode = MODE_NORMAL;
}

static char *__ip_field(TS_SETTINGS_T *s, int item)
{
    return (UI_MENU_LOG_IP == item) ? s->log_ip : (UI_MENU_MSG_IP == item) ? s->msg_ip : s->thermo_ip;
}

static void __settings_save(const TS_SETTINGS_T *s)
{
    settings_set(s);
    net_settings_changed();
    settings_get(&sg_set, NULL);  // the main loop picks up the version change
}

static void __menu_select(int item)
{
    static const STR_E ip_titles[] = {S_LOG_SERVER_IP, S_MSG_SERVER_IP, S_THERMO_SERVER_IP};

    switch (item) {
    case UI_MENU_THERMOSTAT:
        ui_editor_show(T(S_M_THERMOSTAT), UI_FMT_TEMP, sg_set.setpoint_x10, SETPOINT_MIN_X10, SETPOINT_MAX_X10, SETPOINT_STEP_X10, false,
                       false);
        break;
    case UI_MENU_MIN:
        ui_editor_show(T(S_M_ALARM_BELOW), UI_FMT_TEMP, sg_set.min_set ? sg_set.min_x10 : ALARM_DEFAULT_MIN_X10, ALARM_RANGE_MIN_X10,
                       ALARM_RANGE_MAX_X10, SETPOINT_STEP_X10, true, !sg_set.min_set);
        break;
    case UI_MENU_MAX:
        ui_editor_show(T(S_M_ALARM_ABOVE), UI_FMT_TEMP, sg_set.max_set ? sg_set.max_x10 : ALARM_DEFAULT_MAX_X10, ALARM_RANGE_MIN_X10,
                       ALARM_RANGE_MAX_X10, SETPOINT_STEP_X10, true, !sg_set.max_set);
        break;
    case UI_MENU_LOG_IP:
    case UI_MENU_MSG_IP:
    case UI_MENU_THERMO_IP:
        ui_entry_show(UI_ENTRY_IP, T(ip_titles[item - UI_MENU_LOG_IP]), __ip_field(&sg_set, item));
        sg_edit_item = item;
        sg_mode = MODE_EDIT_IP;
        return;
    case UI_MENU_TIME: {
        CLOCK_TM_T tm;
        bool ok = clock_local(&tm);
        ui_editor_show(T(S_HOUR), UI_FMT_INT2, ok ? tm.hour : 12, 0, 23, 1, false, false);
        sg_mode = MODE_EDIT_HOUR;
        return;
    }
    case UI_MENU_TZ:
        ui_editor_show(T(S_M_TIME_ZONE), UI_FMT_TZ, sg_set.tz_min, -720, 840, 30, false, false);
        break;
    case UI_MENU_DST: {
        TS_SETTINGS_T s = sg_set;
        s.dst = !s.dst;
        __settings_save(&s);
        clock_set_zone(s.tz_min, s.dst);
        __menu_show();
        return;
    }
    case UI_MENU_VISITORS: {
        TS_SETTINGS_T s = sg_set;
        s.show_visitors = !s.show_visitors;
        __settings_save(&s);
        __menu_show();
        return;
    }
    case UI_MENU_VISIT_SOUND: {
        TS_SETTINGS_T s = sg_set;
        s.visitor_sound = !s.visitor_sound;
        __settings_save(&s);
        if (s.visitor_sound) {
            buzzer_chime();  // let them hear it
        }
        __menu_show();
        return;
    }
    case UI_MENU_WIFI:
        net_wifi_scan_start();
        ui_wifi_list_show(NULL, NULL, -1);
        sg_mode = MODE_WIFI_SCAN;
        return;
    case UI_MENU_SHOW_HEAT:
    case UI_MENU_SHOW_HUMI: {
        TS_SETTINGS_T s = sg_set;
        if (UI_MENU_SHOW_HEAT == item) {
            s.show_thermostat = !s.show_thermostat;
        } else {
            s.show_humidity = !s.show_humidity;
        }
        __settings_save(&s);
        ui_set_row_visible(sg_set.show_humidity, sg_set.show_thermostat);
        __menu_show();
        return;
    }
    case UI_MENU_LANG: {  // English -> Slovenščina -> 中文 -> ...
        TS_SETTINGS_T s = sg_set;
        s.lang = (uint8_t)((s.lang + 1) % LANG_COUNT);
        __settings_save(&s);
        __apply_lang();
        net_config_refresh();  // messages in the new language
        __menu_show();
        return;
    }
    case UI_MENU_LOCATION:  // set on the server (a city name needs a keyboard)
        __menu_show();
        return;
    case UI_MENU_PIN:
        ui_entry_show(UI_ENTRY_PIN, T(S_NEW_PIN), "");
        sg_mode = MODE_PIN_NEW1;
        return;
    default:
        __settings_close();
        return;
    }
    sg_edit_item = item;
    sg_mode = MODE_EDIT_NUM;
}

/* Drive the settings screens. Called every loop while the screen is on. */
static void __settings_step(bool gear)
{
    char buf[SETTINGS_IP_LEN + 4];
    TS_SETTINGS_T s;
    UI_RESULT_E r;
    int16_t v;
    bool off;
    int item;

    if (MODE_NORMAL == sg_mode) {
        if (gear) {
            ui_skip_intro();
            ui_entry_show(UI_ENTRY_PIN, T(S_ENTER_PIN), "");
            sg_mode = MODE_PIN;
        }
        return;
    }
    if (ui_inactive_ms() >= SETTINGS_IDLE_MS) {
        __settings_close();
        return;
    }

    switch (sg_mode) {
    case MODE_PIN:
        r = ui_take_entry(buf, sizeof(buf));
        if (UI_RESULT_OK == r) {
            if (0 == strcmp(buf, sg_set.pin)) {
                __menu_show();
            } else {
                PR_NOTICE("wrong PIN");
                ui_entry_title(T(S_WRONG_PIN));
            }
        } else if (UI_RESULT_CANCEL == r) {
            __settings_close();
        }
        break;

    case MODE_MENU:
        item = ui_take_menu();
        if (item >= 0) {
            __menu_select(item);
        }
        break;

    case MODE_EDIT_NUM:
        r = ui_take_editor(&v, &off);
        if (UI_RESULT_CANCEL == r) {
            __menu_show();
        } else if (UI_RESULT_OK == r) {
            s = sg_set;
            if (UI_MENU_THERMOSTAT == sg_edit_item) {
                s.setpoint_x10 = v;
            } else if (UI_MENU_TZ == sg_edit_item) {
                s.tz_min = v;
                clock_set_zone(s.tz_min, s.dst);
            } else if (UI_MENU_MIN == sg_edit_item) {
                s.min_set = !off;
                s.min_x10 = off ? s.min_x10 : v;
            } else {
                s.max_set = !off;
                s.max_x10 = off ? s.max_x10 : v;
            }
            if (s.min_set && s.max_set && s.min_x10 >= s.max_x10) {
                ui_editor_title(T(S_BELOW_LT_ABOVE));
                break;
            }
            __settings_save(&s);
            __menu_show();
        }
        break;

    case MODE_EDIT_IP:
        r = ui_take_entry(buf, sizeof(buf));
        if (UI_RESULT_CANCEL == r) {
            __menu_show();
        } else if (UI_RESULT_OK == r) {
            if (!settings_ip_valid(buf)) {
                ui_entry_title(T(S_INVALID_IP));
                break;
            }
            s = sg_set;
            snprintf(__ip_field(&s, sg_edit_item), SETTINGS_IP_LEN, "%s", buf);
            PR_NOTICE("server %d -> %s", sg_edit_item, buf);
            __settings_save(&s);
            net_config_refresh();
            __menu_show();
        }
        break;

    case MODE_EDIT_HOUR:
        r = ui_take_editor(&v, &off);
        if (UI_RESULT_CANCEL == r) {
            __menu_show();
        } else if (UI_RESULT_OK == r) {
            CLOCK_TM_T tm;
            sg_new_hour = v;
            ui_editor_show(T(S_MINUTE), UI_FMT_INT2, clock_local(&tm) ? tm.min : 0, 0, 59, 1, false, false);
            sg_mode = MODE_EDIT_MIN;
        }
        break;

    case MODE_EDIT_MIN:
        r = ui_take_editor(&v, &off);
        if (UI_RESULT_CANCEL == r) {
            __menu_show();
        } else if (UI_RESULT_OK == r) {
            clock_set_local(sg_new_hour, v);  // the server time corrects it again when reachable
            __menu_show();
        }
        break;

    case MODE_WIFI_SCAN:
        if (ui_take_wifi_pick() == -2) {
            __menu_show();
            break;
        }
        sg_ap_n = net_wifi_scan_result(sg_aps, NET_AP_MAX);
        if (sg_ap_n >= 0) {
            const char *names[NET_AP_MAX];
            int8_t rssi[NET_AP_MAX];
            for (int i = 0; i < sg_ap_n; i++) {
                names[i] = sg_aps[i].ssid;
                rssi[i] = sg_aps[i].rssi;
            }
            ui_wifi_list_show(names, rssi, sg_ap_n);
            sg_mode = MODE_WIFI_LIST;
        }
        break;

    case MODE_WIFI_LIST:
        item = ui_take_wifi_pick();
        if (-2 == item) {
            __menu_show();
        } else if (item >= 0 && item < sg_ap_n) {
            snprintf(sg_pick_ssid, sizeof(sg_pick_ssid), "%s", sg_aps[item].ssid);
            if (sg_aps[item].open) {  // no password needed
                s = sg_set;
                snprintf(s.wifi_ssid, sizeof(s.wifi_ssid), "%s", sg_pick_ssid);
                s.wifi_pass[0] = '\0';
                __settings_save(&s);
                net_wifi_changed();
                __menu_show();
            } else {
                char title[64];
                snprintf(title, sizeof(title), T(S_PASSWORD_FOR), sg_pick_ssid);
                ui_text_show(title, "", true);
                sg_mode = MODE_WIFI_PASS;
            }
        }
        break;

    case MODE_WIFI_PASS: {
        char pass[SETTINGS_PASS_LEN];
        r = ui_take_text(pass, sizeof(pass));
        if (UI_RESULT_CANCEL == r) {
            __menu_show();
        } else if (UI_RESULT_OK == r) {
            s = sg_set;
            snprintf(s.wifi_ssid, sizeof(s.wifi_ssid), "%s", sg_pick_ssid);
            snprintf(s.wifi_pass, sizeof(s.wifi_pass), "%s", pass);
            __settings_save(&s);
            PR_NOTICE("wifi: switching to \"%s\"", sg_pick_ssid);
            net_wifi_changed();
            __menu_show();
        }
        break;
    }

    case MODE_PIN_NEW1:
        r = ui_take_entry(buf, sizeof(buf));
        if (UI_RESULT_CANCEL == r) {
            __menu_show();
        } else if (UI_RESULT_OK == r) {
            snprintf(sg_new_pin, sizeof(sg_new_pin), "%s", buf);
            ui_entry_show(UI_ENTRY_PIN, T(S_REPEAT_PIN), "");
            sg_mode = MODE_PIN_NEW2;
        }
        break;

    case MODE_PIN_NEW2:
        r = ui_take_entry(buf, sizeof(buf));
        if (UI_RESULT_CANCEL == r) {
            __menu_show();
        } else if (UI_RESULT_OK == r) {
            if (0 == strcmp(buf, sg_new_pin)) {
                s = sg_set;
                snprintf(s.pin, sizeof(s.pin), "%s", sg_new_pin);
                __settings_save(&s);
                PR_NOTICE("PIN changed");
                __menu_show();
            } else {
                ui_entry_show(UI_ENTRY_PIN, T(S_PIN_MISMATCH), "");
                sg_mode = MODE_PIN_NEW1;
            }
        }
        break;

    default:
        __settings_close();
        break;
    }
}

/* ---------------- main loop ---------------- */

static void __main_task(void *arg)
{
    SYS_TIME_T now, last_activity, last_read;
    TUYA_GPIO_LEVEL_E pir = TUYA_GPIO_LEVEL_LOW, pwr_btn = TUYA_GPIO_LEVEL_HIGH;
    NET_STATUS_E net_st, net_st_prev = NET_ST_CONNECTING;
    TS_SETTINGS_T set;
    uint32_t set_ver;
    bool tap, gear, button, motion_start, activity, was_on, first_read = true;
    bool values_dirty, chart_dirty, thermo_dirty, alarm_dirty;
    int16_t closed, restored[HIST_LONG_LEN];
    uint32_t n;
    int32_t motion_ema = 0;  // 0..1000
    bool msg_now, msg_was = false;
    SYS_TIME_T last_sdlog = 0, last_sec = 0, last_shift = 0;
    bool net_expired = false;

    (void)arg;

    TUYA_GPIO_BASE_CFG_T pir_cfg = {
        .mode = TUYA_GPIO_PULLDOWN, .direct = TUYA_GPIO_INPUT, .level = TUYA_GPIO_LEVEL_LOW};
    tkl_gpio_init(PIR_PIN, &pir_cfg);
    dht11_init(DHT11_PIN);
    if (OPRT_OK != sht40_init(SHT40_I2C_PORT, SHT40_SCL_PIN, SHT40_SDA_PIN)) {
        PR_ERR("I2C%d init failed", SHT40_I2C_PORT);
    }

    now = tal_system_get_millisecond();
    last_activity = now;
    last_read = now - SENSOR_INTERVAL_MS + 1500;  // first read ~1.5 s after power-up
    __hist_init(&sg_hist_short, HIST_SHORT_LEN, BUCKET_SHORT_MS, now);
    __hist_init(&sg_hist_long, HIST_LONG_LEN, BUCKET_LONG_MS, now);

    /* 24 h chart continues from the local log after a reboot */
    n = thermo_log_recent(restored, HIST_LONG_LEN);
    memcpy(sg_hist_long.val, restored, n * sizeof(restored[0]));
    sg_hist_long.len = (uint8_t)n;
    __yesterday_update();

    settings_get(&sg_set, &sg_set_ver);
    i18n_set((LANG_E)sg_set.lang);
    ui_lang_changed();
    clock_set_zone(sg_set.tz_min, sg_set.dst);
    ui_set_row_visible(sg_set.show_humidity, sg_set.show_thermostat);

    for (;;) {
        now = tal_system_get_millisecond();
        values_dirty = chart_dirty = thermo_dirty = alarm_dirty = false;

        /* ---- settings (device, server or flash) ---- */
        settings_get(&set, &set_ver);
        if (set_ver != sg_set_ver) {
            sg_set = set;
            sg_set_ver = set_ver;
            clock_set_zone(sg_set.tz_min, sg_set.dst);
            ui_set_row_visible(sg_set.show_humidity, sg_set.show_thermostat);
            if ((LANG_E)sg_set.lang != i18n_get()) {
                __apply_lang();  // changed on the server
                net_config_refresh();
            }
            thermo_dirty = true;
            thermo_dirty |= __thermostat_update();
            alarm_dirty = __alarm_update();
            alarm_dirty |= (UI_ALARM_NONE != sg_alarm);  // limit shown in the banner may have changed
            if (MODE_MENU == sg_mode) {
                __menu_show();  // changed from the server while the menu is open
            }
        }

        /* ---- input ---- */
        tap = ui_take_tap();
        gear = ui_take_gear();
        button = sg_button_evt;
        sg_button_evt = false;
        tkl_gpio_read(PIR_PIN, &pir);
        tkl_gpio_read(PWR_BUTTON_PIN, &pwr_btn);
        if ((TUYA_GPIO_LEVEL_HIGH == pir) != sg_motion) {
            sg_motion = (TUYA_GPIO_LEVEL_HIGH == pir);
            PR_NOTICE("PIR: %s", sg_motion ? "motion" : "idle");
        }
        /* Motion eye: share of time the PIR reports motion, smoothed (~3 s). The HC-SR501 only
         * says yes/no, so "how much" = how often and how long it triggers. */
        motion_ema += ((sg_motion ? 1000 : 0) - motion_ema) / 30;
        if (SCREEN_ON == sg_screen) {
            ui_set_motion((uint32_t)motion_ema);
        }

        /* The motion sensor only counts while the screen is fading or off: an HC-SR501 can hold
         * its output high for minutes, and the screen should still time out 15 s after the last
         * touch. Someone staying in front then gives a short dip ("heartbeat") every 15 s. */
        motion_start = sg_motion && (SCREEN_ON != sg_screen);
        activity = tap || gear || button || motion_start || (TUYA_GPIO_LEVEL_LOW == pwr_btn) ||
                   (SCREEN_ON == sg_screen && ui_inactive_ms() < 2 * LOOP_PERIOD_MS);
        if (SCREEN_ON == sg_screen && (ui_intro_running() || ui_ad_running())) {
            last_activity = now;  // don't fade out in the middle of a message
        }

        /* A sounding alarm is muted by the first tap or button press (which does nothing else). */
        if (UI_ALARM_NONE != sg_alarm && !sg_alarm_muted && (tap || gear || button)) {
            sg_alarm_muted = true;
            buzzer_alarm(false);
            alarm_dirty = true;
            tap = gear = false;
            PR_NOTICE("alarm muted");
        }

        /* ---- screen state ---- */
        was_on = (SCREEN_ON == sg_screen);
        if (UI_ALARM_NONE != sg_alarm && !sg_alarm_muted) {
            activity = true;  // a sounding alarm keeps the screen on
        }
        if (activity) {
            if (SCREEN_ON != sg_screen) {
                PR_NOTICE("wake: %s", tap ? "touch" : gear ? "gear" : button ? "button" : motion_start ? "motion"
                                      : (TUYA_GPIO_LEVEL_LOW == pwr_btn) ? "power button" : "alarm");
            }
            last_activity = now;
            __screen_wake();
        } else if (SCREEN_ON == sg_screen &&
                   now - last_activity >= (MODE_NORMAL == sg_mode ? SCREEN_TIMEOUT_MS : SETTINGS_IDLE_MS)) {
            if (MODE_NORMAL != sg_mode) {
                ui_close_overlays();
                sg_mode = MODE_NORMAL;
            }
            last_activity = now - SCREEN_TIMEOUT_MS;  // the fade runs from here
            sg_next_view = __view_next(sg_view);       // the next wake-up continues from here
            sg_screen = SCREEN_FADING;
            {
                CLOCK_TM_T tm;
                ui_play_outro(clock_local(&tm));
            }
            PR_NOTICE("screen fading");
        }
        if (SCREEN_FADING == sg_screen) {
            __screen_fade_step((uint32_t)(now - last_activity - SCREEN_TIMEOUT_MS));
        }
        if (SCREEN_ON == sg_screen) {
            uint32_t timeout = (MODE_NORMAL == sg_mode) ? SCREEN_TIMEOUT_MS : SETTINGS_IDLE_MS;
            uint32_t idle = (uint32_t)(now - last_activity);
            ui_set_countdown(idle >= timeout ? 0 : (timeout - idle) * 1000 / timeout);
        } else if (SCREEN_FADING == sg_screen) {
            ui_set_countdown(0);
        }

        /* ---- touch actions (only if the screen was already on; the first touch just wakes) ---- */
        if (was_on && tap && MODE_NORMAL == sg_mode) {
            if (ui_intro_running()) {
                ui_skip_intro();
            } else if (ui_ad_running()) {
                ui_stop_ad();  // back to the (1 h) chart
            } else {
                int next = __view_next(sg_view);

                sg_view_base = next;  // next view now; the countdown restarts from it
                __report("touch");    // test trigger: a tap sends the current reading
                if (next <= sg_view) {  // a full round: an ad first
                    char msg[NET_MSG_MAX];

                    char clk[8] = "";
                    CLOCK_TM_T tm;

                    __pick_message(msg, sizeof(msg));
                    if (clock_local(&tm)) {
                        snprintf(clk, sizeof(clk), "%02d:%02d", tm.hour, tm.min);
                    }
                    sg_msg_had_clock = (0 != clk[0]);
                    snprintf(sg_ad_text, sizeof(sg_ad_text), "%s", msg);
                    sg_ad_source = "tap";
                    sg_ad_audience = true;  // someone tapped it
                    sg_ad_start = now;
                    ui_play_ad(msg, clk);
                    PR_NOTICE("ad: %s", msg);
                }
            }
        }
        if (SCREEN_ON == sg_screen) {
            __settings_step(was_on && gear);
        }

        /* ---- burn-in protection while the screen stays on ---- */
        if (SCREEN_ON == sg_screen && now - last_shift >= SHIFT_EVERY_MS) {
            last_shift = now;
            __shift_next();
        }

        /* ---- visitors / today's stats; weather availability ---- */
        if (tstats_motion(sg_motion, (uint32_t)now) && sg_set.visitor_sound) {
            buzzer_chime();  // ding-dong: a new visitor
        }
        if (now - last_sec >= 1000) {
            NET_CONFIG_T c;

            last_sec = now;
            tstats_tick((uint32_t)now);
            net_config_get(&c);
            sg_wx_ok = c.wx_valid && (uint32_t)(now / 1000) - c.wx_at_s < WEATHER_MAX_AGE_S;
            {  /* sun and moon are computed here from the clock (and the location) */
                CLOCK_TM_T tm;
                sg_sky_ok = sg_sun_ok = clock_local(&tm);
            }
        }

        /* ---- clock (small one at the top, and the clock view; also while fading out) ---- */
        if (SCREEN_OFF != sg_screen) {
            CLOCK_TM_T tm;
            bool ok = clock_local(&tm);
            ui_set_clock(ok, &tm);
        }

        /* ---- chart view: steps on through the countdown; redrawn after a message ---- */
        msg_now = ui_intro_running() || ui_ad_running();
        if (msg_now && sg_motion) {
            sg_ad_audience = true;  // someone in front of the sign while the ad plays
        }
        if (msg_was && !msg_now && sg_ad_text[0]) {
            net_ad_played(sg_ad_text, sg_ad_source, sg_ad_audience, (uint32_t)(now - sg_ad_start));
            PR_NOTICE("ad played (%s, %s): %s", sg_ad_source, sg_ad_audience ? "audience" : "nobody", sg_ad_text);
        }
        if (msg_was && !msg_now && sg_msg_had_clock && VIEW_CLOCK == __view_at(sg_view_base, 0)) {
            sg_view_base = __view_next(VIEW_CLOCK);  // the clock was just shown with the message
        }
        if (SCREEN_ON == sg_screen && !msg_now) {
            uint32_t step = (uint32_t)(now - last_activity) / VIEW_STEP_MS;
            int view = __view_at(sg_view_base, step > VIEWS_PER_WAKE - 1 ? VIEWS_PER_WAKE - 1 : step);

            if (view != sg_view || msg_was) {
                static const char *const vnames[] = {"clock", "1h", "24h", "trend", "today", "visitors",
                                                     "weather", "sun", "moon"};
                if (view != sg_view) {
                    PR_NOTICE("view: %s", vnames[view % VIEW_COUNT]);
                }
                sg_view = view;
                __refresh_chart(true);
                chart_dirty = false;
            }
        }
        msg_was = msg_now;

        /* ---- sensor ---- */
        if (now - last_read >= SENSOR_INTERVAL_MS) {
            OPERATE_RET rt;

            last_read = now;
            rt = __sensor_read(&sg_data);
            if (OPRT_OK == rt) {
                __hist_add(&sg_hist_short, sg_data.temp_x10);
                __hist_add(&sg_hist_long, sg_data.temp_x10);
                chart_dirty = true;
            } else {
                PR_DEBUG("sensor read failed: %d", rt);
            }
            /* keep the last good value through a single failed read */
            if (OPRT_OK == rt || OPRT_OK != sg_data_rt) {
                sg_data_rt = rt;
                values_dirty = true;
            }
            thermo_dirty |= __thermostat_update();
            alarm_dirty |= __alarm_update();
            tstats_sample(OPRT_OK == sg_data_rt, sg_data.temp_x10, sg_heating, SENSOR_INTERVAL_MS);
            if (alarm_dirty && UI_ALARM_NONE != sg_alarm) {
                last_activity = now;
                __screen_wake();
            }

            if (first_read) {  // power-up: play the wake-up sequence once data is there
                first_read = false;
#if DEMO_WHEN_NO_SENSOR
                if (0 == strcmp(sg_sensor_name, "demo")) {
                    __demo_prefill();
                }
#endif
                __screen_wake();
            }
        }

        /* ---- SD card log ---- */
        if (now - last_sdlog >= SDLOG_INTERVAL_MS && !first_read) {
            SDLOG_REC_T r = {
                .epoch = net_time_now(),
                .uptime_s = (uint32_t)(now / 1000),
                .valid = __data_valid(),
                .temp_x10 = sg_data.temp_x10,
                .humi_x10 = sg_data.humi_x10,
                .sensor = sg_sensor_name,
                .setpoint_x10 = sg_set.setpoint_x10,
                .heating = sg_heating,
                .alarm = (UI_ALARM_HIGH == sg_alarm) ? "high" : (UI_ALARM_LOW == sg_alarm) ? "low" : "none",
                .motion = sg_motion,
            };
            last_sdlog = now;
            sdlog_add(&r);
        }

        /* ---- history / local log ---- */
        if (__hist_tick(&sg_hist_short, now, NULL)) {
            chart_dirty = true;
        }
        if (__hist_tick(&sg_hist_long, now, &closed)) {
            chart_dirty = true;
            thermo_log_add(net_time_now(), TEMP_NONE != closed, closed, sg_data.humi_x10);
            __yesterday_update();
        }

        net_st = net_report_status(NULL);
        if (net_st != net_st_prev) {
            sg_net_changed = now;
            net_expired = false;
        }

        /* ---- redraw (only while fully on; waking refreshes everything) ---- */
        if (SCREEN_ON == sg_screen) {
            if (values_dirty || alarm_dirty) {
                __refresh_values();
            }
            if (chart_dirty) {
                __refresh_chart(false);
            }
            if (thermo_dirty) {
                __refresh_thermostat();
            }
            if (alarm_dirty) {
                __refresh_alarm();
            }
            if (net_st != net_st_prev || (!net_expired && now - sg_net_changed >= STATUS_SHOW_MS)) {
                net_expired = (now - sg_net_changed >= STATUS_SHOW_MS);
                __refresh_net();  // on change, and once more when a transient status expires
            }
        }
        net_st_prev = net_st;

        tal_system_sleep(LOOP_PERIOD_MS);
    }
}

void user_main(void)
{
    OPERATE_RET rt = OPRT_OK;

    tal_log_init(TAL_LOG_LEVEL_DEBUG, 4096, (TAL_LOG_OUTPUT_CB)tkl_log_output);
    PR_NOTICE("ThermoSign %s (%s)", PROJECT_VERSION, PLATFORM_BOARD);

    tal_kv_init(&(tal_kv_cfg_t){
        .seed = "thermosign7mu3kq",
        .key = "tsk9vb2lw4xq8rze",
    });

    /* Also turns on the board power-enable pin (needed on battery) and registers audio/display. */
    board_register_hardware();

    ui_init();
    clock_init();  // RTC (on the touch I2C bus, needs the LVGL lock -> after ui_init)
    ui_blank(true);  // stays dark until the first reading, then plays the wake-up sequence
    tal_system_sleep(100);
    ui_set_brightness(SCREEN_BRIGHTNESS);  // once, while nothing animates (see __screen_off)

    __button_init();
    TUYA_CALL_ERR_LOG(buzzer_init());
    buzzer_selftest();  // power-on sound: speaker check
    TUYA_CALL_ERR_LOG(settings_init());
    TUYA_CALL_ERR_LOG(sdlog_init());
    TUYA_CALL_ERR_LOG(thermo_log_init());
    TUYA_CALL_ERR_LOG(tstats_init());
    TUYA_CALL_ERR_LOG(net_report_init());

    THREAD_CFG_T thrd_param = {0};
    thrd_param.stackDepth = 1024 * 16;  // icons are drawn on a canvas from this thread (LVGL software renderer)
    thrd_param.priority = THREAD_PRIO_2;
    thrd_param.thrdname = "thermosign";
    TUYA_CALL_ERR_LOG(tal_thread_create_and_start(&sg_main_thrd, NULL, NULL, __main_task, NULL, &thrd_param));
}

#if OPERATING_SYSTEM == SYSTEM_LINUX
void main(int argc, char *argv[])
{
    user_main();

    while (1) {
        tal_system_sleep(500);
    }
}
#else

static THREAD_HANDLE ty_app_thread = NULL;

static void tuya_app_thread(void *arg)
{
    (void)arg;

    user_main();

    tal_thread_delete(ty_app_thread);
    ty_app_thread = NULL;
}

void tuya_app_main(void)
{
    THREAD_CFG_T thrd_param = {0};
    thrd_param.stackDepth = 1024 * 4;
    thrd_param.priority = THREAD_PRIO_1;
    thrd_param.thrdname = "tuya_app_main";
    tal_thread_create_and_start(&ty_app_thread, NULL, NULL, tuya_app_thread, NULL, &thrd_param);
}
#endif
