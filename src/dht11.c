/**
 * @file dht11.c
 * @brief Minimal bit-banged DHT11 driver for TuyaOpen.
 *
 * TuyaOpen has no microsecond timer API, so bits are decoded by comparing
 * loop counts instead of absolute times: every bit starts with a ~50 us low
 * pulse, followed by a high pulse of ~26 us ("0") or ~70 us ("1"). A bit is
 * "1" when its high pulse is longer than its own low pulse. This works at
 * any CPU speed and GPIO read overhead.
 *
 * Interrupts are off while the sensor answers (~4 ms). The per-pulse timeout is calibrated
 * to ~200 us at init, so a missing sensor costs well under 1 ms with interrupts off; an
 * unbounded wait there drops touch input and disturbs Wi-Fi.
 */
#include "tal_api.h"
#include "tkl_gpio.h"
#include "tkl_system.h"

#include "dht11.h"

#define DHT11_PULSE_MAX_US 200  // longest real pulse is ~80 us

static uint32_t sg_max_loops = 2000;  // replaced by the calibration in dht11_init()

static uint32_t __wait_while(TUYA_GPIO_NUM_E pin, TUYA_GPIO_LEVEL_E level)
{
    TUYA_GPIO_LEVEL_E cur = level;
    uint32_t cnt = 0;

    while (cnt < sg_max_loops) {
        tkl_gpio_read(pin, &cur);
        if (cur != level) {
            return cnt;
        }
        cnt++;
    }
    return sg_max_loops;
}

/* How many __wait_while() iterations fit in DHT11_PULSE_MAX_US. The counting loop also reads
 * the millisecond clock, so it is slower per iteration than __wait_while(): the result errs
 * on the long side, which is the safe side. */
static void __calibrate(TUYA_GPIO_NUM_E pin)
{
    TUYA_GPIO_LEVEL_E l;
    SYS_TIME_T t0;
    uint32_t n = 0;

    t0 = tal_system_get_millisecond();
    while (tal_system_get_millisecond() == t0) {
    }
    t0 = tal_system_get_millisecond();
    while (tal_system_get_millisecond() - t0 < 4) {
        tkl_gpio_read(pin, &l);
        n++;
    }
    sg_max_loops = (n / 4) * DHT11_PULSE_MAX_US / 1000;
    if (sg_max_loops < 50) {
        sg_max_loops = 50;
    }
    PR_DEBUG("dht11: %u loops per pulse timeout", (unsigned)sg_max_loops);
}

OPERATE_RET dht11_init(TUYA_GPIO_NUM_E pin)
{
    /* Open drain with pull-up, configured once: LOW drives the line, HIGH releases it, and the
     * input stays readable in both states. Re-running tkl_gpio_init() between the start pulse
     * and the response is too slow on T5 (it re-inits the GPIO driver) and misses the answer. */
    OPERATE_RET rt = OPRT_OK;
    TUYA_GPIO_BASE_CFG_T cfg = {
        .mode = TUYA_GPIO_OPENDRAIN_PULLUP, .direct = TUYA_GPIO_OUTPUT, .level = TUYA_GPIO_LEVEL_HIGH};

    TUYA_CALL_ERR_RETURN(tkl_gpio_init(pin, &cfg));
    __calibrate(pin);
    return rt;
}

OPERATE_RET dht11_read(TUYA_GPIO_NUM_E pin, DHT11_DATA_T *out)
{
    OPERATE_RET rt = OPRT_OK;
    uint8_t data[5] = {0};
    uint32_t low, high;
    uint32_t irq_mask;
    TUYA_GPIO_LEVEL_E idle = TUYA_GPIO_LEVEL_LOW;
    int stage = 0, i = 0;

    if (NULL == out) {
        return OPRT_INVALID_PARM;
    }

    /* Idle line must be high (pull-up). Low here means wiring/power problem. */
    tkl_gpio_read(pin, &idle);

    /* Start signal: hold the line low for >= 18 ms. */
    tkl_gpio_write(pin, TUYA_GPIO_LEVEL_LOW);
    tal_system_sleep(20);

    /* Timing-critical part (~4 ms): keep interrupts away. */
    irq_mask = tkl_system_enter_critical();
    tkl_gpio_write(pin, TUYA_GPIO_LEVEL_HIGH);

    /* Sensor answers 20-40 us after release with 80 us low + 80 us high. */
    stage = 1;
    if (__wait_while(pin, TUYA_GPIO_LEVEL_HIGH) >= sg_max_loops) {
        rt = OPRT_TIMEOUT;
        goto __exit;
    }
    stage = 2;
    if (__wait_while(pin, TUYA_GPIO_LEVEL_LOW) >= sg_max_loops) {
        rt = OPRT_TIMEOUT;
        goto __exit;
    }
    stage = 3;
    if (__wait_while(pin, TUYA_GPIO_LEVEL_HIGH) >= sg_max_loops) {
        rt = OPRT_TIMEOUT;
        goto __exit;
    }

    stage = 4;
    for (i = 0; i < 40; i++) {
        low = __wait_while(pin, TUYA_GPIO_LEVEL_LOW);
        high = __wait_while(pin, TUYA_GPIO_LEVEL_HIGH);
        if (low >= sg_max_loops || high >= sg_max_loops) {
            rt = OPRT_TIMEOUT;
            goto __exit;
        }
        data[i / 8] <<= 1;
        if (high > low) {
            data[i / 8] |= 1;
        }
    }

__exit:
    tkl_system_exit_critical(irq_mask);

    if (OPRT_OK != rt) {
        /* stage 1: no answer at all, 2/3: answer cut off, 4: lost sync at bit i */
        PR_DEBUG("dht11 timeout: idle=%d stage=%d bit=%d", idle, stage, i);
        return rt;
    }

    if ((uint8_t)(data[0] + data[1] + data[2] + data[3]) != data[4]) {
        PR_DEBUG("dht11 checksum: %02x %02x %02x %02x %02x", data[0], data[1], data[2], data[3], data[4]);
        return OPRT_CRC32_FAILED;
    }

    /* Byte layout: humidity int, humidity dec, temp int, temp dec (bit7 = negative), checksum. */
    out->humi_x10 = data[0] * 10 + (data[1] % 10);
    out->temp_x10 = data[2] * 10 + ((data[3] & 0x7F) % 10);
    if (data[3] & 0x80) {
        out->temp_x10 = -out->temp_x10;
    }

    return OPRT_OK;
}
