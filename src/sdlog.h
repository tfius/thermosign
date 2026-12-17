/**
 * @file sdlog.h
 * @brief Readings log on the microSD card: one CSV file per day in /sdcard/thermosign/.
 */
#ifndef __SDLOG_H__
#define __SDLOG_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t epoch;     // unix time (UTC), 0 if not known yet
    uint32_t uptime_s;
    bool valid;
    int16_t temp_x10;
    uint16_t humi_x10;
    const char *sensor;  // string literal
    int16_t setpoint_x10;
    bool heating;
    const char *alarm;   // string literal
    bool motion;
} SDLOG_REC_T;

/** Start the writer thread (mounts the card, retries if it's missing). Non-blocking. */
OPERATE_RET sdlog_init(void);

/** Queue one record (dropped if the queue is full). Non-blocking. */
void sdlog_add(const SDLOG_REC_T *rec);

/** True while the card is mounted and the last write worked. */
bool sdlog_ok(void);

#ifdef __cplusplus
}
#endif

#endif /* __SDLOG_H__ */
