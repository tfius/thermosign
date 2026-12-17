/**
 * @file clock.h
 * @brief Wall clock: server time, kept in the on-board PCF85063 RTC, local time with an
 *        offset from UTC and optional EU summer time.
 */
#ifndef __CLOCK_H__
#define __CLOCK_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int year, month, day;   // 2026, 1..12, 1..31
    int hour, min, sec;
    int wday;               // 0 = Sunday
} CLOCK_TM_T;

/** Read the RTC (call after board_register_hardware(): the RTC is on the touch I2C bus). */
OPERATE_RET clock_init(void);

/** Unix time (UTC), 0 while unknown. */
uint32_t clock_now(void);

/** Set from the server (UTC). Writes the RTC when it drifted by more than 2 s. */
void clock_sync(uint32_t epoch);

/** Set the local time by hand (keeps the date if known, else 2026-01-01). */
void clock_set_local(int hour, int min);

/** Local time zone: minutes from UTC, plus EU summer time (+1 h) if @dst. */
void clock_set_zone(int16_t offset_min, bool dst);

/** Local offset from UTC at @epoch in seconds (zone + summer time). */
int32_t clock_zone_s(uint32_t epoch);

/** Local broken-down time; false while the clock is unknown. */
bool clock_local(CLOCK_TM_T *tm);

/** Unix time -> local time with the current zone. */
void clock_to_local(uint32_t epoch, CLOCK_TM_T *tm);

#ifdef __cplusplus
}
#endif

#endif /* __CLOCK_H__ */
