/**
 * @file stats.c
 * @brief Visitor counter and today's summary, persisted in flash (at most once a minute).
 *
 * A visit is the start of a motion after at least VISIT_GAP_MS without motion, so one person
 * standing in front of the sign counts once. Periods follow local time; until the clock is
 * known, counts go to the current periods and roll over once a date is available.
 */
#include <string.h>

#include "tal_api.h"
#include "tal_kv.h"

#include "clock.h"
#include "stats.h"

#define STATS_KV_KEY   "ts_stats"
#define STATS_MAGIC    0x54535431  // "TST1"
#define VISIT_GAP_MS   (20 * 1000)
#define SAVE_EVERY_MS  (60 * 1000)
#define KEEP_DAYS      7
#define KEEP_WEEKS     8
#define KEEP_MONTHS    12

typedef struct {
    uint32_t key;
    uint32_t count;
    uint8_t sent;
    uint8_t resv[3];
} FINAL_T;

typedef struct {
    uint32_t magic;
    uint32_t day_key, week_key, month_key;  // 0 = date not known yet
    uint32_t day, week, month, total;
    uint8_t minmax_valid;
    uint8_t tmin_h, tmin_m, tmax_h, tmax_m;
    uint8_t resv[3];
    int16_t tmin, tmax;
    uint32_t heat_ms;
    FINAL_T days[KEEP_DAYS], weeks[KEEP_WEEKS], months[KEEP_MONTHS];  // oldest first
} STORE_T;

static STORE_T sg_st;
static MUTEX_HANDLE sg_mutex = NULL;
static bool sg_dirty = false;
static uint32_t sg_last_save = 0;
static bool sg_motion_prev = false;
static uint32_t sg_motion_end = 0;  // ms when the last motion ended

static void __save(void)
{
    tal_kv_set(STATS_KV_KEY, (const uint8_t *)&sg_st, sizeof(sg_st));
    sg_dirty = false;
}

OPERATE_RET tstats_init(void)
{
    OPERATE_RET rt = OPRT_OK;
    uint8_t *buf = NULL;
    size_t len = 0;

    TUYA_CALL_ERR_RETURN(tal_mutex_create_init(&sg_mutex));
    memset(&sg_st, 0, sizeof(sg_st));
    if (OPRT_OK == tal_kv_get(STATS_KV_KEY, &buf, &len) && buf && len == sizeof(sg_st) &&
        ((STORE_T *)buf)->magic == STATS_MAGIC) {
        memcpy(&sg_st, buf, sizeof(sg_st));
        PR_NOTICE("stats restored: today %u, week %u, month %u visitors", (unsigned)sg_st.day,
                  (unsigned)sg_st.week, (unsigned)sg_st.month);
    } else {
        sg_st.magic = STATS_MAGIC;
    }
    if (buf) {
        tal_kv_free(buf);
    }
    sg_motion_end = 0;
    return rt;
}

bool tstats_motion(bool motion, uint32_t now_ms)
{
    bool visit = false;

    tal_mutex_lock(sg_mutex);
    if (motion && !sg_motion_prev) {
        if (0 == sg_motion_end || now_ms - sg_motion_end >= VISIT_GAP_MS) {
            sg_st.day++;
            sg_st.week++;
            sg_st.month++;
            sg_st.total++;
            sg_dirty = true;
            visit = true;
            PR_NOTICE("visitor: today %u", (unsigned)sg_st.day);
        }
    } else if (!motion && sg_motion_prev) {
        sg_motion_end = now_ms ? now_ms : 1;
    }
    sg_motion_prev = motion;
    tal_mutex_unlock(sg_mutex);
    return visit;
}

void tstats_sample(bool valid, int16_t temp_x10, bool heating, uint32_t elapsed_ms)
{
    CLOCK_TM_T tm;
    bool have_time = clock_local(&tm);

    tal_mutex_lock(sg_mutex);
    if (heating) {
        sg_st.heat_ms += elapsed_ms;
    }
    if (valid) {
        if (!sg_st.minmax_valid || temp_x10 < sg_st.tmin) {
            sg_st.tmin = temp_x10;
            sg_st.tmin_h = have_time ? (uint8_t)tm.hour : 0;
            sg_st.tmin_m = have_time ? (uint8_t)tm.min : 0;
            sg_dirty = true;
        }
        if (!sg_st.minmax_valid || temp_x10 > sg_st.tmax) {
            sg_st.tmax = temp_x10;
            sg_st.tmax_h = have_time ? (uint8_t)tm.hour : 0;
            sg_st.tmax_m = have_time ? (uint8_t)tm.min : 0;
            sg_dirty = true;
        }
        sg_st.minmax_valid = 1;
    }
    tal_mutex_unlock(sg_mutex);
}

static void __push(FINAL_T *arr, int n, uint32_t key, uint32_t count)
{
    memmove(&arr[0], &arr[1], (n - 1) * sizeof(arr[0]));
    arr[n - 1].key = key;
    arr[n - 1].count = count;
    arr[n - 1].sent = 0;
}

void tstats_tick(uint32_t now_ms)
{
    CLOCK_TM_T tm, mon;
    uint32_t dkey, wkey, mkey;

    tal_mutex_lock(sg_mutex);
    if (clock_local(&tm)) {
        dkey = (uint32_t)(tm.year * 10000 + tm.month * 100 + tm.day);
        mkey = (uint32_t)(tm.year * 100 + tm.month);
        /* the Monday of this week */
        clock_to_local(clock_now() - (uint32_t)(((tm.wday + 6) % 7) * 86400), &mon);
        wkey = (uint32_t)(mon.year * 10000 + mon.month * 100 + mon.day);

        if (dkey != sg_st.day_key) {
            if (sg_st.day_key) {
                __push(sg_st.days, KEEP_DAYS, sg_st.day_key, sg_st.day);
                PR_NOTICE("day %u done: %u visitors", (unsigned)sg_st.day_key, (unsigned)sg_st.day);
                sg_st.day = 0;
                sg_st.minmax_valid = 0;
                sg_st.heat_ms = 0;
            }
            sg_st.day_key = dkey;
            sg_dirty = true;
        }
        if (wkey != sg_st.week_key) {
            if (sg_st.week_key) {
                __push(sg_st.weeks, KEEP_WEEKS, sg_st.week_key, sg_st.week);
                sg_st.week = 0;
            }
            sg_st.week_key = wkey;
            sg_dirty = true;
        }
        if (mkey != sg_st.month_key) {
            if (sg_st.month_key) {
                __push(sg_st.months, KEEP_MONTHS, sg_st.month_key, sg_st.month);
                sg_st.month = 0;
            }
            sg_st.month_key = mkey;
            sg_dirty = true;
        }
    }
    if (sg_dirty && now_ms - sg_last_save >= SAVE_EVERY_MS) {
        sg_last_save = now_ms;
        __save();
    }
    tal_mutex_unlock(sg_mutex);
}

void tstats_get(STATS_T *out)
{
    tal_mutex_lock(sg_mutex);
    out->day = sg_st.day;
    out->week = sg_st.week;
    out->month = sg_st.month;
    out->total = sg_st.total;
    out->yesterday = sg_st.days[KEEP_DAYS - 1].key ? sg_st.days[KEEP_DAYS - 1].count : 0;
    out->minmax_valid = sg_st.minmax_valid;
    out->tmin_x10 = sg_st.tmin;
    out->tmax_x10 = sg_st.tmax;
    out->tmin_h = sg_st.tmin_h;
    out->tmin_m = sg_st.tmin_m;
    out->tmax_h = sg_st.tmax_h;
    out->tmax_m = sg_st.tmax_m;
    out->heat_s = sg_st.heat_ms / 1000;
    tal_mutex_unlock(sg_mutex);
}

static FINAL_T *__find_unsent(FINAL_T *arr, int n)
{
    for (int i = 0; i < n; i++) {
        if (arr[i].key && !arr[i].sent) {
            return &arr[i];
        }
    }
    return NULL;
}

bool tstats_next_final(STATS_FINAL_T *out)
{
    FINAL_T *f;
    bool found = true;

    tal_mutex_lock(sg_mutex);
    if ((f = __find_unsent(sg_st.days, KEEP_DAYS))) {
        out->period = STATS_DAY;
    } else if ((f = __find_unsent(sg_st.weeks, KEEP_WEEKS))) {
        out->period = STATS_WEEK;
    } else if ((f = __find_unsent(sg_st.months, KEEP_MONTHS))) {
        out->period = STATS_MONTH;
    } else {
        found = false;
    }
    if (found) {
        out->key = f->key;
        out->count = f->count;
    }
    tal_mutex_unlock(sg_mutex);
    return found;
}

void tstats_mark_sent(const STATS_FINAL_T *f)
{
    FINAL_T *arr = (STATS_DAY == f->period) ? sg_st.days : (STATS_WEEK == f->period) ? sg_st.weeks : sg_st.months;
    int n = (STATS_DAY == f->period) ? KEEP_DAYS : (STATS_WEEK == f->period) ? KEEP_WEEKS : KEEP_MONTHS;

    tal_mutex_lock(sg_mutex);
    for (int i = 0; i < n; i++) {
        if (arr[i].key == f->key) {
            arr[i].sent = 1;
            __save();
            break;
        }
    }
    tal_mutex_unlock(sg_mutex);
}
