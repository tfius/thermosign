/**
 * @file buzzer.c
 * @brief Alarm beeps on the board speaker.
 *
 * The codec runs at 16 kHz mono 16-bit (board config). A 2 kHz sine is exactly 8 samples
 * per period, so one precomputed frame can be replayed for the whole beep.
 */
#include <string.h>

#include "tal_api.h"
#include "tkl_memory.h"
#include "tdl_audio_manage.h"

#include "buzzer.h"

#define BEEP_ON_MS      150
#define BEEP_OFF_MS     100
#define BEEPS_PER_BURST 3
#define BURST_PAUSE_MS  2000
#define BUZZER_VOLUME   80

static TDL_AUDIO_HANDLE_T sg_audio = NULL;
static TDL_AUDIO_INFO_T sg_info = {0};
static uint8_t *sg_tone = NULL;
static uint8_t *sg_silence = NULL;
static THREAD_HANDLE sg_thrd = NULL;
static volatile bool sg_on = false;

static void __mic_cb(TDL_AUDIO_FRAME_FORMAT_E type, TDL_AUDIO_STATUS_E status, uint8_t *data, uint32_t len)
{
    (void)type;
    (void)status;
    (void)data;
    (void)len;  // microphone not used
}

static void __play(uint8_t *frame, uint32_t ms)
{
    uint32_t n = (ms + sg_info.sample_tm_ms - 1) / sg_info.sample_tm_ms;

    while (n--) {
        tdl_audio_play(sg_audio, frame, sg_info.frame_size);
    }
}

static void __buzzer_task(void *arg)
{
    uint32_t i, waited;

    (void)arg;

    for (;;) {
        if (!sg_on) {
            tal_system_sleep(100);
            continue;
        }
        for (i = 0; i < BEEPS_PER_BURST && sg_on; i++) {
            __play(sg_tone, BEEP_ON_MS);
            __play(sg_silence, BEEP_OFF_MS);
        }
        for (waited = 0; waited < BURST_PAUSE_MS && sg_on; waited += 100) {
            tal_system_sleep(100);
        }
    }
}

OPERATE_RET buzzer_init(void)
{
    static const int16_t sine8[8] = {0, 9899, 14000, 9899, 0, -9899, -14000, -9899};
    OPERATE_RET rt = OPRT_OK;
    int16_t *s;
    uint32_t i;

    TUYA_CALL_ERR_RETURN(tdl_audio_find(AUDIO_CODEC_NAME, &sg_audio));
    TUYA_CALL_ERR_RETURN(tdl_audio_open(sg_audio, __mic_cb));
    TUYA_CALL_ERR_RETURN(tdl_audio_get_info(sg_audio, &sg_info));
    if (0 == sg_info.frame_size || 0 == sg_info.sample_tm_ms) {
        PR_ERR("audio info invalid");
        return OPRT_COM_ERROR;
    }
    PR_NOTICE("audio: %u Hz, %u bit, frame %u B / %u ms", sg_info.sample_rate, sg_info.sample_bits,
              sg_info.frame_size, sg_info.sample_tm_ms);
    tdl_audio_volume_set(sg_audio, BUZZER_VOLUME);

    sg_tone = tkl_system_psram_malloc(sg_info.frame_size);
    sg_silence = tkl_system_psram_malloc(sg_info.frame_size);
    if (NULL == sg_tone || NULL == sg_silence) {
        return OPRT_MALLOC_FAILED;
    }
    memset(sg_silence, 0, sg_info.frame_size);
    s = (int16_t *)sg_tone;
    for (i = 0; i < sg_info.frame_size / 2; i++) {
        s[i] = sine8[i & 7];
    }

    THREAD_CFG_T cfg = {0};
    cfg.stackDepth = 1024 * 3;
    cfg.priority = THREAD_PRIO_2;
    cfg.thrdname = "buzzer";
    return tal_thread_create_and_start(&sg_thrd, NULL, NULL, __buzzer_task, NULL, &cfg);
}

void buzzer_alarm(bool on)
{
    if (on != sg_on) {
        PR_NOTICE("buzzer %s", on ? "on" : "off");
    }
    sg_on = on;
}
