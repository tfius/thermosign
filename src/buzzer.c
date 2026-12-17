/**
 * @file buzzer.c
 * @brief Alarm beeps on the board speaker.
 *
 * The codec runs at 16 kHz mono 16-bit (board config). A 2 kHz sine is exactly 8 samples
 * per period, so one precomputed frame can be replayed for the whole beep. The chime is
 * synthesised frame by frame: a sine from a table with a soft attack and a decaying envelope.
 */
#include <string.h>

#include "tal_api.h"
#include "tkl_memory.h"
#include "tdl_audio_manage.h"
#include "tkl_gpio.h"

#include "buzzer.h"

#define BEEP_ON_MS      150
#define BEEP_OFF_MS     100
#define BEEPS_PER_BURST 3
#define BURST_PAUSE_MS  2000
#define BUZZER_VOLUME   100
#define SPK_PA_PIN      TUYA_GPIO_NUM_28  // speaker amplifier enable (board)

static TDL_AUDIO_HANDLE_T sg_audio = NULL;
static TDL_AUDIO_INFO_T sg_info = {0};
static uint8_t *sg_tone = NULL;
static uint8_t *sg_silence = NULL;
static THREAD_HANDLE sg_thrd = NULL;
static volatile bool sg_on = false;
static volatile bool sg_chime = false;
static volatile bool sg_selftest = false;
static volatile bool sg_tap = false;
static uint8_t *sg_frame = NULL;  // chime synthesis buffer

static const int16_t sg_sine64[64] = {0, 1568, 3121, 4645, 6123, 7542, 8889, 10150, 11314, 12368, 13304, 14111, 14782, 15311, 15693, 15923, 16000, 15923, 15693, 15311, 14782, 14111, 13304, 12368, 11314, 10150, 8889, 7542, 6123, 4645, 3121, 1568, 0, -1568, -3121, -4645, -6123, -7542, -8889, -10150, -11314, -12368, -13304, -14111, -14782, -15311, -15693, -15923, -16000, -15923, -15693, -15311, -14782, -14111, -13304, -12368, -11314, -10150, -8889, -7542, -6123, -4645, -3121, -1568};

/* One note: @hz for @ms, soft attack, quadratic decay. */
static void __note(uint32_t hz, uint32_t ms)
{
    uint32_t rate = sg_info.sample_rate ? sg_info.sample_rate : 16000;
    uint32_t total = rate * ms / 1000, n = sg_info.frame_size / 2, done = 0, i;
    uint32_t phase = 0, inc = (uint32_t)(((uint64_t)hz << 32) / rate);
    int16_t *s = (int16_t *)sg_frame;
    OPERATE_RET rt;

    while (done < total) {
        for (i = 0; i < n; i++, done++) {
            int32_t env = 0;
            if (done < total) {
                uint32_t a = rate / 200;  // 5 ms attack
                int32_t rest = (int32_t)(total - done);
                env = (done < a) ? (int32_t)(done * 256 / a) : 256;
                env = env * rest / (int32_t)total * rest / (int32_t)total;  // decay
            }
            s[i] = (int16_t)(sg_sine64[phase >> 26] * env / 256);
            phase += inc;
        }
        rt = tdl_audio_play(sg_audio, sg_frame, sg_info.frame_size);
        if (OPRT_OK != rt) {
            PR_ERR("audio play failed: %d", rt);
            return;
        }
    }
}

/* "Tick": 20 ms of 2.7 kHz with a fast exponential-like decay, quiet. */
static void __tick(void)
{
    uint32_t rate = sg_info.sample_rate ? sg_info.sample_rate : 16000;
    uint32_t n = sg_info.frame_size / 2, i, phase = 0, inc = (uint32_t)(((uint64_t)2700 << 32) / rate);
    int16_t *s = (int16_t *)sg_frame;
    int32_t env = 256;

    for (i = 0; i < n; i++) {
        s[i] = (int16_t)(sg_sine64[phase >> 26] * env / 256 * 2 / 5);  // ~40 % of the chime's level
        phase += inc;
        env = env * 248 / 256;  // dies away in ~10 ms
    }
    tdl_audio_play(sg_audio, sg_frame, sg_info.frame_size);
}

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
            if (sg_selftest) {  // which amplifier-enable level makes sound on this board?
                sg_selftest = false;
                PR_NOTICE("speaker test 1: amplifier pin HIGH");
                tkl_gpio_write(SPK_PA_PIN, TUYA_GPIO_LEVEL_HIGH);
                __note(1319, 220);
                __note(1047, 420);
                __play(sg_silence, 1500);
                PR_NOTICE("speaker test 2: amplifier pin LOW");
                tkl_gpio_write(SPK_PA_PIN, TUYA_GPIO_LEVEL_LOW);
                __note(1319, 220);
                __note(1047, 420);
                __play(sg_silence, 200);
                tkl_gpio_write(SPK_PA_PIN, TUYA_GPIO_LEVEL_HIGH);  // back to the driver's setting
            }
            if (sg_tap) {
                sg_tap = false;
                __tick();
            }
            if (sg_chime) {
                sg_chime = false;
                PR_NOTICE("chime");
                __note(1319, 220);  // E6 ...
                __note(1047, 420);  // ... C6
                __play(sg_silence, 60);
            }
            tal_system_sleep(10);  // quick enough for the touch tick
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
    sg_frame = tkl_system_psram_malloc(sg_info.frame_size);
    if (NULL == sg_tone || NULL == sg_silence || NULL == sg_frame) {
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

void buzzer_chime(void)
{
    if (!sg_on && sg_frame) {
        sg_chime = true;
    }
}

void buzzer_tap(void)
{
    if (!sg_on && sg_frame) {
        sg_tap = true;
    }
}

void buzzer_selftest(void)
{
    if (sg_frame) {
        sg_selftest = true;
    }
}

void buzzer_alarm(bool on)
{
    if (on != sg_on) {
        PR_NOTICE("buzzer %s", on ? "on" : "off");
    }
    sg_on = on;
}
