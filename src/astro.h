/**
 * @file astro.h
 * @brief Moon phase and sunrise/sunset, computed on the device (no network needed).
 */
#ifndef __ASTRO_H__
#define __ASTRO_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int16_t phase;  // 0..1000: 0 new, 250 first quarter, 500 full, 750 last quarter
    int16_t illum;  // % lit
    const char *name;
    int16_t days_to_full;
} ASTRO_MOON_T;

/** Moon at @epoch (UTC). Good to a few hours (mean synodic month). */
void astro_moon(uint32_t epoch, ASTRO_MOON_T *m);

/**
 * Sunrise and sunset in local minutes after midnight for the local day containing @epoch.
 * @zone_s: local offset from UTC on that day (incl. summer time). Returns false for polar
 * day/night.
 */
bool astro_sun(uint32_t epoch, int32_t zone_s, float lat, float lon, int16_t *rise_min, int16_t *set_min);

#ifdef __cplusplus
}
#endif

#endif /* __ASTRO_H__ */
