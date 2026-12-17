/**
 * @file ui.h
 * @brief ThermoSign screen (LVGL). All functions are thread-safe (they take the LVGL lock).
 */
#ifndef __UI_H__
#define __UI_H__

#include "tuya_cloud_types.h"
#include "clock.h"
#include "icons.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_ALARM_NONE = 0,
    UI_ALARM_HIGH,
    UI_ALARM_LOW,
} UI_ALARM_E;

typedef enum {
    UI_MENU_THERMOSTAT = 0,
    UI_MENU_MIN,
    UI_MENU_MAX,
    UI_MENU_LOG_IP,
    UI_MENU_MSG_IP,
    UI_MENU_THERMO_IP,
    UI_MENU_TIME,
    UI_MENU_TZ,
    UI_MENU_DST,
    UI_MENU_VISITORS,  // shown / hidden on the sign
    UI_MENU_VISIT_SOUND,
    UI_MENU_SHOW_HEAT,
    UI_MENU_SHOW_HUMI,
    UI_MENU_LOCATION,  // read-only: set on the server
    UI_MENU_WIFI,
    UI_MENU_LANG,
    UI_MENU_PIN,
    UI_MENU_CLOSE,
    UI_MENU_COUNT
} UI_MENU_E;

typedef enum {
    UI_ENTRY_PIN = 0,  // 4 digits, shown as *, submits on the 4th digit
    UI_ENTRY_IP,       // digits and '.', submit with the check button
} UI_ENTRY_E;

typedef enum {
    UI_FMT_TEMP = 0,  // x10 -> "21.5 °C"
    UI_FMT_TZ,        // minutes -> "UTC+1" / "UTC+5:30"
    UI_FMT_INT2,      // -> "07"
} UI_FMT_E;

typedef enum {
    UI_RESULT_NONE = 0,
    UI_RESULT_OK,
    UI_RESULT_CANCEL,
} UI_RESULT_E;

void ui_init(void);

/* Main screen content */
void ui_set_values(bool valid, int16_t temp_x10, uint16_t humi_x10, const char *error_text);
typedef struct {
    const char *name;         // "1 h", "24 h"
    const int16_t *vals;      // today, n points, TEMP_NONE = gap
    const int16_t *ghost;     // yesterday (dim), n points or NULL
    const int16_t *forecast;  // dim continuation, n points or NULL
    uint32_t n;               // <= 32
    int16_t setpoint_x10;     // dashed line
    bool min_set, max_set;    // green band between the alarm limits
    int16_t min_x10, max_x10;
} UI_CHART_T;

/* Chart view; @animate: the curve draws itself left to right. */
void ui_show_chart(const UI_CHART_T *c, bool animate);
/* Clock view: big time (slides in), date, seconds line. ui_set_clock() keeps it and the
 * small clock at the top current; call it every loop (it only redraws what changed). */
void ui_show_clock(bool animate);
void ui_fmt_tz(char *buf, size_t len, int32_t minutes);  // "UTC+1", "UTC+5:30"
void ui_set_clock(bool valid, const CLOCK_TM_T *tm);

/* Info view (today / visitors / weather): an icon and a big value (48 px) side by side, then
 * up to three lines (24 px in @color, 20 px, 20 px). NULL/"" or ICON_NONE hides a part.
 * @tint colours the person/face icons. */
void ui_show_info(ICON_E icon, uint32_t tint, const char *big, const char *l1, uint32_t color, const char *l2,
                  const char *l3, const char *caption, bool animate);

/* Moon view: the moon drawn in its phase (0..1000, 0 new, 500 full), its name, how much is
 * lit, and a line like "full moon in 5 days". */
void ui_show_moon(int16_t moon_phase, const char *moon_name, int16_t illum, const char *line3,
                  const char *caption, bool animate);

/* Sun view: an arc over the horizon from sunrise (left) to sunset (right); the part of the
 * day already gone is orange with the sun at its end (@up false: night, no sun). */
void ui_show_sun(bool up, int32_t progress_permille, const char *rise, const char *set, const char *mid,
                 const char *caption, bool animate);

/* Trend view: rate in °C/h x10, forecast in 30 min, 24 h range for the caption. */
void ui_show_trend(bool valid, int16_t rate_x10, int16_t in30_x10, bool range_valid, int16_t lo_x10, int16_t hi_x10,
                   bool animate);
void ui_set_net_status(const char *text);
void ui_set_setpoint(int16_t sp_x10, bool heating);
void ui_set_row_visible(bool humidity, bool thermostat);  // the row under the temperature
void ui_set_alarm(UI_ALARM_E alarm, int16_t temp_x10, int16_t limit_x10, bool muted);

/* Wake-up sequence: big temperature with the time under it (@clock_text may be NULL) -> the
 * temperature shrinks to the top and the time moves under the message, which scrolls by ->
 * the time dims away -> chart */
void ui_play_intro(const char *message, const char *clock_text);
bool ui_intro_running(void);
void ui_skip_intro(void);

/* Fade-out: the temperature grows back to the middle (the rest dissolves), stays a moment and
 * dissolves too; ui_outro_ms() long. ui_restore_main() animates back from wherever it got to. */
void ui_play_outro(bool with_clock);  // the clock view appears under it and goes with it
uint32_t ui_outro_ms(void);
void ui_restore_main(void);

/* Ad: scroll a message once in the chart area, then the chart comes back */
void ui_play_ad(const char *message, const char *clock_text);  // the time under it, as on wake-up
bool ui_ad_running(void);
void ui_stop_ad(void);

/* Settings: gear icon -> PIN -> menu -> editors */
bool ui_take_gear(void);

void ui_menu_show(const char *values[UI_MENU_COUNT]);
int ui_take_menu(void);  // UI_MENU_E, or -1

void ui_entry_show(UI_ENTRY_E mode, const char *title, const char *initial);
void ui_entry_title(const char *title);  // feedback ("Wrong PIN"); also clears the input
UI_RESULT_E ui_take_entry(char *out, size_t len);

void ui_editor_show(const char *title, UI_FMT_E fmt, int16_t value, int16_t min, int16_t max, int16_t step,
                    bool allow_off, bool off);
void ui_editor_title(const char *title);
UI_RESULT_E ui_take_editor(int16_t *value_x10, bool *off);

/* Wi-Fi: list of networks (@n < 0: "Scanning..."), then a password keyboard */
void ui_wifi_list_show(const char *const *names, const int8_t *rssi, int n);
int ui_take_wifi_pick(void);  // index, -2 = back, -1 = nothing yet

void ui_text_show(const char *title, const char *initial, bool password);
UI_RESULT_E ui_take_text(char *out, size_t len);

void ui_close_overlays(void);

/* Screen power */
void ui_blank(bool blank);  // hide/show all content (black = AMOLED pixels off)
void ui_set_countdown(uint32_t permille);
void ui_set_shift(int32_t dx, int32_t dy);
/** The UI language changed (i18n_set): fixed texts are set again; the caller refreshes the rest. */
void ui_lang_changed(void);  // burn-in protection: move everything a few pixels  // edge arc: 1000 = full, 0 = about to fade
void ui_set_motion(uint32_t permille);  // motion eye: 0 = none (near black) .. 1000 = lots (orange)
void ui_set_brightness(uint8_t brightness);  // only when nothing animates: shares the QSPI bus with frames

/* Touch */
uint32_t ui_inactive_ms(void);  // ms since the last touch
bool ui_take_tap(void);         // tap on the main screen background

#ifdef __cplusplus
}
#endif

#endif /* __UI_H__ */
