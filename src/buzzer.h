/**
 * @file buzzer.h
 * @brief Alarm beeps on the board speaker (generated tone, no audio files).
 */
#ifndef __BUZZER_H__
#define __BUZZER_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Open the audio codec (registered by board_register_hardware()). */
OPERATE_RET buzzer_init(void);

/** Start/stop the repeating alarm pattern (3 short beeps every ~2 s). */
void buzzer_alarm(bool on);

/** A soft two-tone "ding-dong" (new visitor). Skipped while the alarm sounds. */
void buzzer_chime(void);

/** Speaker check at power-up: the chime with the amplifier pin high, then low. */
void buzzer_selftest(void);

/** A short quiet "tick" (screen touched). */
void buzzer_tap(void);

#ifdef __cplusplus
}
#endif

#endif /* __BUZZER_H__ */
