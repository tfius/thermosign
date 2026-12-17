/**
 * @file thermo_log.h
 * @brief Local log of hourly readings, persisted in flash (KV). Entries not yet delivered
 *        to the server are kept until sent, so reports survive Wi-Fi outages and reboots.
 */
#ifndef __THERMO_LOG_H__
#define __THERMO_LOG_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TEMP_NONE      INT16_MIN
#define THERMO_LOG_LEN 48  // hours

typedef struct {
    uint32_t seq;    // unique, increasing
    uint32_t epoch;  // measurement time (unix s), 0 if the clock was not known yet
    int16_t temp_x10;
    uint16_t humi_x10;
    uint8_t valid;
    uint8_t sent;
} THERMO_LOG_ENTRY_T;

/** Load the log from flash. Call once, after tal_kv_init(). */
OPERATE_RET thermo_log_init(void);

/** Append one hourly reading and persist it. */
void thermo_log_add(uint32_t epoch, bool valid, int16_t temp_x10, uint16_t humi_x10);

/** Oldest entry not yet delivered. Returns false if everything is sent. */
bool thermo_log_next_unsent(THERMO_LOG_ENTRY_T *out);

/** Mark an entry delivered (by seq) and persist. */
void thermo_log_mark_sent(uint32_t seq);

/** Last @max temperatures, oldest first (TEMP_NONE for invalid). Returns the count. */
uint32_t thermo_log_recent(int16_t *temps, uint32_t max);

#ifdef __cplusplus
}
#endif

#endif /* __THERMO_LOG_H__ */
