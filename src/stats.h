/**
 * @file stats.h
 * @brief Visitor counter (from the motion sensor) per day / week / month, and today's summary
 *        (min/max temperature with times, heating time). Persisted in flash; finished
 *        periods are kept as final counts and delivered to the server.
 */
#ifndef __STATS_H__
#define __STATS_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    STATS_DAY = 0,
    STATS_WEEK,   // Monday..Sunday, key = date of the Monday
    STATS_MONTH,
} STATS_PERIOD_E;

typedef struct {
    uint32_t day, week, month, total;  // visitors so far in the current periods
    uint32_t yesterday;                // last finished day (0 if none)
    bool minmax_valid;
    int16_t tmin_x10, tmax_x10;
    uint8_t tmin_h, tmin_m, tmax_h, tmax_m;  // local time of today's min / max
    uint32_t heat_s;                   // simulated heating time today
} STATS_T;

typedef struct {
    STATS_PERIOD_E period;
    uint32_t key;    // yyyymmdd (day, week's Monday) or yyyymm (month)
    uint32_t count;
} STATS_FINAL_T;

OPERATE_RET tstats_init(void);

/** Call every main loop with the raw PIR level. Returns true when a new visit was counted. */
bool tstats_motion(bool motion, uint32_t now_ms);

/** Call after every sensor read. */
void tstats_sample(bool valid, int16_t temp_x10, bool heating, uint32_t elapsed_ms);

/** Period rollover (needs the clock) and saving; call about once a second. */
void tstats_tick(uint32_t now_ms);

void tstats_get(STATS_T *out);

/** Oldest finished period not yet delivered to the server. */
bool tstats_next_final(STATS_FINAL_T *out);
void tstats_mark_sent(const STATS_FINAL_T *f);

#ifdef __cplusplus
}
#endif

#endif /* __STATS_H__ */
