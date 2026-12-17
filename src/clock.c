/**
 * @file clock.c
 * @brief Wall clock: server time, kept in the on-board PCF85063 RTC, local time with an
 *        offset from UTC and optional EU summer time.
 *
 * Time base: epoch = base + uptime. It comes from the RTC at boot (if the RTC oscillator
 * kept running), and from the server on every config poll; a server time also corrects the
 * RTC. The RTC stores UTC.
 *
 * The PCF85063 shares I2C0 with the touch controller, which the LVGL thread polls; RTC
 * transfers therefore run with the LVGL lock held so the two never interleave.
 */
#include <string.h>

#include "tal_api.h"
#include "tkl_i2c.h"
#include "lv_vendor.h"

#include "clock.h"

#define RTC_I2C_PORT TUYA_I2C_NUM_0
#define RTC_ADDR     0x51
#define RTC_REG_SEC  0x04  // seconds .. years, 7 registers, BCD; seconds bit 7 = oscillator stopped

static volatile int64_t sg_base = 0;  // epoch - uptime_s, 0 = unknown
static int16_t sg_offset_min = 60;
static bool sg_dst = true;

static uint32_t __uptime_s(void)
{
    return (uint32_t)(tal_system_get_millisecond() / 1000);
}

/* ---- calendar (proleptic Gregorian, UTC) ---- */

static int64_t __days_from_civil(int y, int m, int d)
{
    int64_t era;
    unsigned yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void __civil_from_days(int64_t z, CLOCK_TM_T *tm)
{
    int64_t era, doe, yoe, doy, mp;

    tm->wday = (int)((z + 4) % 7 + 7) % 7;  // 1970-01-01 was a Thursday
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    tm->day = (int)(doy - (153 * mp + 2) / 5 + 1);
    tm->month = (int)(mp < 10 ? mp + 3 : mp - 9);
    tm->year = (int)(yoe + era * 400 + (tm->month <= 2));
}

static void __split(int64_t t, CLOCK_TM_T *tm)
{
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int32_t s = (int32_t)(t - days * 86400);

    __civil_from_days(days, tm);
    tm->hour = s / 3600;
    tm->min = s / 60 % 60;
    tm->sec = s % 60;
}

/* EU summer time: from the last Sunday of March 01:00 UTC to the last Sunday of October 01:00 UTC */
static bool __eu_summer(uint32_t epoch)
{
    CLOCK_TM_T tm;
    int64_t start, end, d;

    __split(epoch, &tm);
    d = __days_from_civil(tm.year, 3, 31);
    start = (d - ((d + 4) % 7 + 7) % 7) * 86400 + 3600;  // last Sunday of March, 01:00 UTC
    d = __days_from_civil(tm.year, 10, 31);
    end = (d - ((d + 4) % 7 + 7) % 7) * 86400 + 3600;
    return (int64_t)epoch >= start && (int64_t)epoch < end;
}

static int32_t __zone_s(uint32_t epoch)
{
    return sg_offset_min * 60 + ((sg_dst && __eu_summer(epoch)) ? 3600 : 0);
}

/* ---- PCF85063 ---- */

static uint8_t __bcd2bin(uint8_t v)
{
    return (uint8_t)((v >> 4) * 10 + (v & 0x0F));
}

static uint8_t __bin2bcd(int v)
{
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

static bool __rtc_read(uint32_t *epoch)
{
    uint8_t reg = RTC_REG_SEC, b[7];
    OPERATE_RET rt;

    lv_vendor_disp_lock();
    rt = tkl_i2c_master_send(RTC_I2C_PORT, RTC_ADDR, &reg, 1, TRUE);
    if (OPRT_OK == rt) {
        rt = tkl_i2c_master_receive(RTC_I2C_PORT, RTC_ADDR, b, sizeof(b), FALSE);
    }
    lv_vendor_disp_unlock();
    if (OPRT_OK != rt) {
        PR_ERR("rtc: read failed (%d)", rt);
        return false;
    }
    if (b[0] & 0x80) {  // oscillator stopped: the time is not valid
        PR_NOTICE("rtc: no valid time (power was lost)");
        return false;
    }
    *epoch = (uint32_t)(__days_from_civil(2000 + __bcd2bin(b[6]), __bcd2bin(b[5] & 0x1F), __bcd2bin(b[3] & 0x3F)) *
                            86400 +
                        __bcd2bin(b[2] & 0x3F) * 3600 + __bcd2bin(b[1] & 0x7F) * 60 + __bcd2bin(b[0] & 0x7F));
    return *epoch > 1700000000u;
}

static void __rtc_write(uint32_t epoch)
{
    CLOCK_TM_T tm;
    uint8_t b[8];

    __split(epoch, &tm);
    b[0] = RTC_REG_SEC;
    b[1] = __bin2bcd(tm.sec);  // also clears the oscillator-stopped flag
    b[2] = __bin2bcd(tm.min);
    b[3] = __bin2bcd(tm.hour);
    b[4] = __bin2bcd(tm.day);
    b[5] = (uint8_t)tm.wday;
    b[6] = __bin2bcd(tm.month);
    b[7] = __bin2bcd(tm.year - 2000);

    lv_vendor_disp_lock();
    if (OPRT_OK != tkl_i2c_master_send(RTC_I2C_PORT, RTC_ADDR, b, sizeof(b), FALSE)) {
        PR_ERR("rtc: write failed");
    }
    lv_vendor_disp_unlock();
}

/* ---- public ---- */

OPERATE_RET clock_init(void)
{
    uint32_t e;

    if (__rtc_read(&e)) {
        sg_base = (int64_t)e - __uptime_s();
        PR_NOTICE("clock: from RTC (%u)", (unsigned)e);
    }
    return OPRT_OK;
}

uint32_t clock_now(void)
{
    int64_t b = sg_base;
    return b ? (uint32_t)(b + __uptime_s()) : 0;
}

void clock_sync(uint32_t epoch)
{
    uint32_t now = clock_now();
    int32_t drift = (int32_t)(epoch - now);

    if (epoch < 1700000000u) {
        return;
    }
    sg_base = (int64_t)epoch - __uptime_s();
    if (0 == now || drift > 2 || drift < -2) {
        __rtc_write(epoch);
        PR_NOTICE("clock: synced from server (drift %d s), RTC updated", 0 == now ? 0 : (int)drift);
    }
}

void clock_set_local(int hour, int min)
{
    uint32_t now = clock_now();
    int64_t day_start;
    CLOCK_TM_T tm;
    uint32_t e;

    if (now) {
        clock_to_local(now, &tm);
    } else {
        memset(&tm, 0, sizeof(tm));
        tm.year = 2026;
        tm.month = 1;
        tm.day = 1;
    }
    day_start = __days_from_civil(tm.year, tm.month, tm.day) * 86400;
    e = (uint32_t)(day_start + hour * 3600 + min * 60);
    e -= __zone_s(e);  // local -> UTC
    sg_base = (int64_t)e - __uptime_s();
    __rtc_write(e);
    PR_NOTICE("clock: set by hand to %02d:%02d", hour, min);
}

void clock_set_zone(int16_t offset_min, bool dst)
{
    sg_offset_min = offset_min;
    sg_dst = dst;
}

int32_t clock_zone_s(uint32_t epoch)
{
    return __zone_s(epoch);
}

void clock_to_local(uint32_t epoch, CLOCK_TM_T *tm)
{
    __split((int64_t)epoch + __zone_s(epoch), tm);
}

bool clock_local(CLOCK_TM_T *tm)
{
    uint32_t now = clock_now();

    if (!now) {
        return false;
    }
    clock_to_local(now, tm);
    return true;
}
