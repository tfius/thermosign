/**
 * @file thermo_log.c
 * @brief Local log of hourly readings, persisted in flash (KV).
 *
 * The whole ring (48 entries, ~700 bytes) is stored under one KV key and rewritten on
 * every change: about two writes per hour, well within flash endurance.
 */
#include <string.h>

#include "tal_api.h"
#include "tal_kv.h"

#include "thermo_log.h"

#define LOG_KV_KEY "ts_log"
#define LOG_MAGIC  0x54534C31  // "TSL1"

typedef struct {
    uint32_t magic;
    uint32_t next_seq;
    uint8_t head;   // index of the oldest entry
    uint8_t count;
    uint8_t resv[2];
    THERMO_LOG_ENTRY_T e[THERMO_LOG_LEN];
} THERMO_LOG_STORE_T;

static THERMO_LOG_STORE_T sg_log;
static MUTEX_HANDLE sg_mutex = NULL;

static void __save(void)
{
    if (OPRT_OK != tal_kv_set(LOG_KV_KEY, (const uint8_t *)&sg_log, sizeof(sg_log))) {
        PR_ERR("log save failed");
    }
}

static THERMO_LOG_ENTRY_T *__at(uint32_t i)  // i-th oldest
{
    return &sg_log.e[(sg_log.head + i) % THERMO_LOG_LEN];
}

OPERATE_RET thermo_log_init(void)
{
    OPERATE_RET rt = OPRT_OK;
    uint8_t *buf = NULL;
    size_t len = 0;

    TUYA_CALL_ERR_RETURN(tal_mutex_create_init(&sg_mutex));

    memset(&sg_log, 0, sizeof(sg_log));
    if (OPRT_OK == tal_kv_get(LOG_KV_KEY, &buf, &len) && buf && len == sizeof(sg_log) &&
        ((THERMO_LOG_STORE_T *)buf)->magic == LOG_MAGIC) {
        memcpy(&sg_log, buf, sizeof(sg_log));
        PR_NOTICE("local log: %u entries restored", sg_log.count);
    } else {
        sg_log.magic = LOG_MAGIC;
        sg_log.next_seq = 1;
        PR_NOTICE("local log: empty");
    }
    if (buf) {
        tal_kv_free(buf);
    }
    return rt;
}

void thermo_log_add(uint32_t epoch, bool valid, int16_t temp_x10, uint16_t humi_x10)
{
    THERMO_LOG_ENTRY_T *e;

    tal_mutex_lock(sg_mutex);
    if (sg_log.count < THERMO_LOG_LEN) {
        sg_log.count++;
    } else {
        sg_log.head = (sg_log.head + 1) % THERMO_LOG_LEN;  // drop the oldest
    }
    e = __at(sg_log.count - 1);
    e->seq = sg_log.next_seq++;
    e->epoch = epoch;
    e->temp_x10 = temp_x10;
    e->humi_x10 = humi_x10;
    e->valid = valid ? 1 : 0;
    e->sent = 0;
    __save();
    tal_mutex_unlock(sg_mutex);
}

bool thermo_log_next_unsent(THERMO_LOG_ENTRY_T *out)
{
    bool found = false;
    uint32_t i;

    tal_mutex_lock(sg_mutex);
    for (i = 0; i < sg_log.count; i++) {
        if (!__at(i)->sent) {
            *out = *__at(i);
            found = true;
            break;
        }
    }
    tal_mutex_unlock(sg_mutex);
    return found;
}

void thermo_log_mark_sent(uint32_t seq)
{
    uint32_t i;

    tal_mutex_lock(sg_mutex);
    for (i = 0; i < sg_log.count; i++) {
        if (__at(i)->seq == seq) {
            __at(i)->sent = 1;
            __save();
            break;
        }
    }
    tal_mutex_unlock(sg_mutex);
}

uint32_t thermo_log_recent(int16_t *temps, uint32_t max)
{
    uint32_t n, start, i;

    tal_mutex_lock(sg_mutex);
    n = (sg_log.count < max) ? sg_log.count : max;
    start = sg_log.count - n;
    for (i = 0; i < n; i++) {
        temps[i] = __at(start + i)->valid ? __at(start + i)->temp_x10 : TEMP_NONE;
    }
    tal_mutex_unlock(sg_mutex);
    return n;
}
