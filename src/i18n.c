/**
 * @file i18n.c
 * @brief UI texts in English, Slovenian and Chinese (simplified). UTF-8.
 */
#include <stdio.h>
#include <string.h>

#include "i18n.h"

static LANG_E sg_lang = LANG_EN;

/* { English, Slovenščina, 中文 } */
static const char *const sg_str[S_COUNT][LANG_COUNT] = {
    [S_M_THERMOSTAT] = {"Thermostat", "Termostat", "恒温器"},
    [S_M_ALARM_BELOW] = {"Alarm below", "Alarm pod", "低温报警"},
    [S_M_ALARM_ABOVE] = {"Alarm above", "Alarm nad", "高温报警"},
    [S_M_LOG_SERVER] = {"Log server", "Strežnik dnevnika", "日志服务器"},
    [S_M_MSG_SERVER] = {"Message server", "Strežnik sporočil", "消息服务器"},
    [S_M_THERMO_SERVER] = {"Thermostat server", "Strežnik termostata", "恒温服务器"},
    [S_M_TIME] = {"Time", "Ura", "时间"},
    [S_M_TIME_ZONE] = {"Time zone", "Časovni pas", "时区"},
    [S_M_SUMMER_TIME] = {"Summer time", "Poletni čas", "夏令时"},
    [S_M_VISITORS] = {"Visitors", "Obiskovalci", "访客"},
    [S_M_VISITOR_SOUND] = {"Visitor sound", "Zvok obiska", "访客提示音"},
    [S_M_HEAT_CHIP] = {"Heat chip", "Oznaka gretja", "加热标签"},
    [S_M_HUMIDITY] = {"Humidity", "Vlaga", "湿度"},
    [S_M_LOCATION] = {"Location", "Lokacija", "位置"},
    [S_M_WIFI] = {"Wi-Fi", "Wi-Fi", "无线网络"},
    [S_M_LANGUAGE] = {"Language", "Jezik", "语言"},
    [S_M_PIN] = {"PIN", "PIN", "密码"},
    [S_M_CLOSE] = {"Close", "Zapri", "关闭"},

    [S_SHOWN] = {"shown", "prikazano", "显示"},
    [S_HIDDEN] = {"hidden", "skrito", "隐藏"},
    [S_ON] = {"on", "vklop", "开"},
    [S_OFF] = {"off", "izklop", "关"},
    [S_EU_AUTO] = {"EU auto", "EU samodejno", "欧盟自动"},
    [S_SET_ON_SERVER] = {"set on server", "na strežniku", "在服务器设置"},
    [S_SETTINGS] = {"SETTINGS", "NASTAVITVE", "设置"},
    [S_ENTER_PIN] = {"Enter PIN", "Vnesi PIN", "输入密码"},
    [S_WRONG_PIN] = {"Wrong PIN, try again", "Napačen PIN, poskusi znova", "密码错误，请重试"},
    [S_NEW_PIN] = {"New PIN", "Nov PIN", "新密码"},
    [S_REPEAT_PIN] = {"Repeat new PIN", "Ponovi nov PIN", "再次输入新密码"},
    [S_PIN_MISMATCH] = {"No match. New PIN", "Se ne ujema. Nov PIN", "不一致，请输入新密码"},
    [S_INVALID_IP] = {"Invalid IP, e.g. 172.20.10.4", "Neveljaven IP, npr. 172.20.10.4", "无效的IP，例如 172.20.10.4"},
    [S_LOG_SERVER_IP] = {"Log server IP", "IP strežnika dnevnika", "日志服务器IP"},
    [S_MSG_SERVER_IP] = {"Message server IP", "IP strežnika sporočil", "消息服务器IP"},
    [S_THERMO_SERVER_IP] = {"Thermostat server IP", "IP strežnika termostata", "恒温服务器IP"},
    [S_HOUR] = {"Hour", "Ura", "小时"},
    [S_MINUTE] = {"Minute", "Minuta", "分钟"},
    [S_BELOW_LT_ABOVE] = {"Below must be < above", "Spodnja meja < zgornja", "下限必须低于上限"},
    [S_PASSWORD_FOR] = {"Password: %s", "Geslo: %s", "密码：%s"},
    [S_WIFI_NETWORK] = {"WI-FI NETWORK", "OMREŽJE WI-FI", "无线网络"},
    [S_SCANNING] = {"Scanning...", "Iskanje ...", "正在扫描…"},
    [S_NO_NETWORKS] = {"no networks found", "ni omrežij", "未找到网络"},
    [S_BACK] = {"Back", "Nazaj", "返回"},

    [S_WIFI_CONNECTING] = {"WiFi connecting...", "Povezovanje WiFi ...", "正在连接WiFi…"},
    [S_WIFI_IP] = {"WiFi %s", "WiFi %s", "WiFi %s"},
    [S_SENDING] = {"sending...", "pošiljanje ...", "发送中…"},
    [S_SENT_OK] = {"sent OK", "poslano", "已发送"},
    [S_SEND_FAILED] = {"send failed", "pošiljanje ni uspelo", "发送失败"},

    [S_NO_SENSOR] = {"no sensor", "ni senzorja", "无传感器"},
    [S_SET] = {"SET", "CILJ", "设定"},
    [S_HEAT] = {"HEAT", "GRETJE", "加热"},
    [S_TOO_HOT] = {"TOO HOT", "PREVROČE", "过热"},
    [S_TOO_COLD] = {"TOO COLD", "PREHLADNO", "过冷"},
    [S_1H] = {"1 h", "1 h", "1小时"},
    [S_24H] = {"24 h", "24 h", "24小时"},
    [S_NO_DATA_YET] = {"no data yet", "še ni podatkov", "暂无数据"},
    [S_TREND] = {"trend", "trend", "趋势"},
    [S_TREND_24H] = {"trend   24 h %s - %s °C", "trend   24 h %s - %s °C", "趋势   24小时 %s - %s °C"},
    [S_IN_30_MIN] = {"in 30 min ~%s °C", "čez 30 min ~%s °C", "30分钟后约 %s °C"},
    [S_NOT_ENOUGH_DATA] = {"not enough data yet", "premalo podatkov", "数据不足"},
    [S_COMFORTABLE] = {"Comfortable", "Prijetno", "舒适"},
    [S_COOL] = {"Cool", "Hladno", "偏凉"},
    [S_WARM] = {"Warm", "Toplo", "偏暖"},
    [S_BIT_DRY] = {"A bit dry", "Malo suho", "略干燥"},
    [S_HUMID] = {"Humid", "Vlažno", "潮湿"},
    [S_LOW_AT] = {"low %s° at %02u:%02u", "najnižje %s° ob %02u:%02u", "最低 %s° %02u:%02u"},
    [S_HIGH_AT] = {"high %s° at %02u:%02u", "najvišje %s° ob %02u:%02u", "最高 %s° %02u:%02u"},
    [S_NO_READINGS_TODAY] = {"no readings yet today", "danes še ni meritev", "今天暂无读数"},
    [S_TODAY_HEATING] = {"today   heating %u h %02u min", "danes   gretje %u h %02u min", "今天   加热 %u 小时 %02u 分"},
    [S_TODAY_NO_HEATING] = {"today   no heating", "danes   brez gretja", "今天   未加热"},
    [S_VISITOR_TODAY] = {"visitor today", "obisk danes", "今日访客"},
    [S_VISITORS_TODAY] = {"visitors today", "obiskov danes", "今日访客"},
    [S_WEEK_MONTH] = {"week %u   |   month %u", "teden %u   |   mesec %u", "本周 %u   |   本月 %u"},
    [S_VISITORS_YESTERDAY] = {"visitors   yesterday %u", "obiski   včeraj %u", "访客   昨天 %u"},
    [S_WIND] = {"wind %d km/h %s", "veter %d km/h %s", "风 %d km/h %s"},
    [S_INSIDE] = {"inside %s °C", "notri %s °C", "室内 %s °C"},
    [S_OUTSIDE] = {"outside   %s", "zunaj   %s", "室外   %s"},
    [S_SUNSET_IN] = {"sunset in %d h %02d min", "zahod čez %d h %02d min", "%d 小时 %02d 分后日落"},
    [S_SUNRISE_IN] = {"sunrise in %d h %02d min", "vzhod čez %d h %02d min", "%d 小时 %02d 分后日出"},
    [S_SUN_DAYLIGHT] = {"sun   %d h %02d min daylight", "sonce   %d h %02d min dneva", "太阳   白昼 %d 小时 %02d 分"},
    [S_NO_SUNRISE] = {"no sunrise today", "danes ni vzhoda", "今天没有日出"},
    [S_SUN] = {"sun", "sonce", "太阳"},
    [S_MOON_NEW] = {"New moon", "Mlaj", "新月"},
    [S_MOON_WAX_CRESCENT] = {"Waxing crescent", "Rastoči srp", "蛾眉月"},
    [S_MOON_FIRST_Q] = {"First quarter", "Prvi krajec", "上弦月"},
    [S_MOON_WAX_GIBBOUS] = {"Waxing gibbous", "Rastoča luna", "盈凸月"},
    [S_MOON_FULL] = {"Full moon", "Ščip", "满月"},
    [S_MOON_WAN_GIBBOUS] = {"Waning gibbous", "Pojemajoča luna", "亏凸月"},
    [S_MOON_LAST_Q] = {"Last quarter", "Zadnji krajec", "下弦月"},
    [S_MOON_WAN_CRESCENT] = {"Waning crescent", "Pojemajoči srp", "残月"},
    [S_LIT] = {"%d %% lit", "osvetljeno %d %%", "照亮 %d %%"},
    [S_FULL_MOON_TONIGHT] = {"full moon tonight", "nocoj ščip", "今晚满月"},
    [S_MOON] = {"moon   %s", "luna   %s", "月亮   %s"},
    [S_TIME_NOT_SET] = {"time not set yet", "ura še ni nastavljena", "时间未设置"},
    [S_DEFAULT_MESSAGE] = {"Welcome To Mu", "Dobrodošli v Mu", "欢迎光临"},
};

static const char *const sg_names[LANG_COUNT] = {"English", "Slovenščina", "中文"};
static const char *const sg_codes[LANG_COUNT] = {"en", "sl", "zh"};

static const char *const sg_days[LANG_COUNT][7] = {
    {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"},
    {"nedelja", "ponedeljek", "torek", "sreda", "četrtek", "petek", "sobota"},
    {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"},
};
static const char *const sg_months[LANG_COUNT][12] = {
    {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"},
    {"jan", "feb", "mar", "apr", "maj", "jun", "jul", "avg", "sep", "okt", "nov", "dec"},
    {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"},
};

void i18n_set(LANG_E lang)
{
    sg_lang = (lang < LANG_COUNT) ? lang : LANG_EN;
}

LANG_E i18n_get(void)
{
    return sg_lang;
}

const char *T(STR_E id)
{
    const char *s = (id < S_COUNT) ? sg_str[id][sg_lang] : NULL;
    return s ? s : ((id < S_COUNT && sg_str[id][LANG_EN]) ? sg_str[id][LANG_EN] : "?");
}

const char *i18n_lang_name(LANG_E lang)
{
    return (lang < LANG_COUNT) ? sg_names[lang] : sg_names[LANG_EN];
}

const char *i18n_code(LANG_E lang)
{
    return (lang < LANG_COUNT) ? sg_codes[lang] : sg_codes[LANG_EN];
}

LANG_E i18n_from_code(const char *code)
{
    int i;

    for (i = 0; code && i < LANG_COUNT; i++) {
        if (0 == strcmp(code, sg_codes[i])) {
            return (LANG_E)i;
        }
    }
    return LANG_COUNT;
}

const char *i18n_wmo(int code)
{
    static const struct {
        int16_t max;  // codes up to this one
        const char *t[LANG_COUNT];
    } wx[] = {
        {0, {"Clear", "Jasno", "晴"}},
        {1, {"Mostly clear", "Pretežno jasno", "大部晴朗"}},
        {2, {"Partly cloudy", "Delno oblačno", "多云"}},
        {3, {"Overcast", "Oblačno", "阴"}},
        {48, {"Fog", "Megla", "雾"}},
        {57, {"Drizzle", "Rosenje", "毛毛雨"}},
        {65, {"Rain", "Dež", "雨"}},
        {67, {"Freezing rain", "Žled", "冻雨"}},
        {77, {"Snow", "Sneg", "雪"}},
        {82, {"Rain showers", "Plohe", "阵雨"}},
        {86, {"Snow showers", "Snežne plohe", "阵雪"}},
        {99, {"Thunderstorm", "Nevihta", "雷暴"}},
    };
    size_t i;

    for (i = 0; i < sizeof(wx) / sizeof(wx[0]); i++) {
        if (code <= wx[i].max) {
            return wx[i].t[sg_lang];
        }
    }
    return wx[3].t[sg_lang];
}

const char *i18n_moon(float phase)
{
    static const STR_E names[8] = {S_MOON_NEW,  S_MOON_WAX_CRESCENT, S_MOON_FIRST_Q, S_MOON_WAX_GIBBOUS,
                                   S_MOON_FULL, S_MOON_WAN_GIBBOUS,  S_MOON_LAST_Q,  S_MOON_WAN_CRESCENT};
    return T(names[(int)(phase * 8.0f + 0.5f) % 8]);  // as astro.c names it
}

void i18n_full_moon_in(char *buf, size_t len, int days)
{
    switch (sg_lang) {
    case LANG_SL: {  // 1 dan, 2 dneva, 3-4 dnevi, 5+ dni (and 101 dan, 102 dneva, ...)
        int m = days % 100;
        const char *w = (1 == m) ? "dan" : (2 == m) ? "dneva" : (3 == m || 4 == m) ? "dnevi" : "dni";
        snprintf(buf, len, "ščip čez %d %s", days, w);
        break;
    }
    case LANG_ZH:
        snprintf(buf, len, "%d 天后满月", days);
        break;
    default:
        snprintf(buf, len, "full moon in %d day%s", days, 1 == days ? "" : "s");
        break;
    }
}

void i18n_date(char *buf, size_t len, int wday, int day, int month)
{
    const char *d = sg_days[sg_lang][((wday % 7) + 7) % 7];
    const char *m = sg_months[sg_lang][((month - 1) % 12 + 12) % 12];

    switch (sg_lang) {
    case LANG_SL:
        snprintf(buf, len, "%s, %d. %s", d, day, m);
        break;
    case LANG_ZH:
        snprintf(buf, len, "%s月%d日 %s", m, day, d);
        break;
    default:
        snprintf(buf, len, "%s, %d %s", d, day, m);
        break;
    }
}
