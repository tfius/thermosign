/**
 * @file i18n.h
 * @brief UI languages: English, Slovenian, Chinese (simplified).
 *
 * Every text the device writes on the screen comes from here. Strings with % are printf
 * formats with the same arguments in every language. tools/make_font.py collects the Chinese
 * characters of this file into the CJK fallback fonts, so a new translation only needs the
 * fonts regenerated (see README).
 */
#ifndef __I18N_H__
#define __I18N_H__

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LANG_EN = 0,
    LANG_SL,
    LANG_ZH,
    LANG_COUNT
} LANG_E;

typedef enum {
    /* settings menu rows */
    S_M_THERMOSTAT, S_M_ALARM_BELOW, S_M_ALARM_ABOVE, S_M_LOG_SERVER, S_M_MSG_SERVER, S_M_THERMO_SERVER,
    S_M_TIME, S_M_TIME_ZONE, S_M_SUMMER_TIME, S_M_VISITORS, S_M_VISITOR_SOUND, S_M_HEAT_CHIP, S_M_HUMIDITY,
    S_M_LOCATION, S_M_WIFI, S_M_LANGUAGE, S_M_PIN, S_M_CLOSE,
    /* settings values and titles */
    S_SHOWN, S_HIDDEN, S_ON, S_OFF, S_EU_AUTO, S_SET_ON_SERVER, S_SETTINGS,
    S_ENTER_PIN, S_WRONG_PIN, S_NEW_PIN, S_REPEAT_PIN, S_PIN_MISMATCH, S_INVALID_IP,
    S_LOG_SERVER_IP, S_MSG_SERVER_IP, S_THERMO_SERVER_IP, S_HOUR, S_MINUTE, S_BELOW_LT_ABOVE,
    S_PASSWORD_FOR, S_WIFI_NETWORK, S_SCANNING, S_NO_NETWORKS, S_BACK,
    /* status line */
    S_WIFI_CONNECTING, S_WIFI_IP, S_SENDING, S_SENT_OK, S_SEND_FAILED,
    /* main screen */
    S_NO_SENSOR, S_SET, S_HEAT, S_TOO_HOT, S_TOO_COLD,
    S_1H, S_24H, S_NO_DATA_YET, S_TREND, S_TREND_24H, S_IN_30_MIN, S_NOT_ENOUGH_DATA,
    S_COMFORTABLE, S_COOL, S_WARM, S_BIT_DRY, S_HUMID,
    S_LOW_AT, S_HIGH_AT, S_NO_READINGS_TODAY, S_TODAY_HEATING, S_TODAY_NO_HEATING,
    S_VISITOR_TODAY, S_VISITORS_TODAY, S_WEEK_MONTH, S_VISITORS_YESTERDAY,
    S_WIND, S_INSIDE, S_OUTSIDE,
    S_SUNSET_IN, S_SUNRISE_IN, S_SUN_DAYLIGHT, S_NO_SUNRISE, S_SUN,
    S_MOON_NEW, S_MOON_WAX_CRESCENT, S_MOON_FIRST_Q, S_MOON_WAX_GIBBOUS, S_MOON_FULL, S_MOON_WAN_GIBBOUS,
    S_MOON_LAST_Q, S_MOON_WAN_CRESCENT,
    S_LIT, S_FULL_MOON_TONIGHT, S_MOON,
    S_TIME_NOT_SET,
    S_DEFAULT_MESSAGE,
    S_COUNT
} STR_E;

void i18n_set(LANG_E lang);
LANG_E i18n_get(void);

/** The text in the current language. */
const char *T(STR_E id);

/** A language's own name ("English", "Slovenščina", "中文"). */
const char *i18n_lang_name(LANG_E lang);

/** "full moon in 5 days" with the right plural for the language. */
void i18n_full_moon_in(char *buf, size_t len, int days);

/** Date line under the clock: "Thursday, 17 Dec" / "četrtek, 17. dec" / "12月17日 星期四". */
void i18n_date(char *buf, size_t len, int wday, int day, int month);

/** Short language code for the server ("en", "sl", "zh"); LANG_COUNT for an unknown code. */
const char *i18n_code(LANG_E lang);
LANG_E i18n_from_code(const char *code);

/** Weather text for a WMO weather code (Open-Meteo). */
const char *i18n_wmo(int code);

/** Moon phase name for a phase 0..1 (0 new, 0.5 full). */
const char *i18n_moon(float phase);

#ifdef __cplusplus
}
#endif

#endif /* __I18N_H__ */
