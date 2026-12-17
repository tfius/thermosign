/**
 * @file dht11.h
 * @brief Minimal bit-banged DHT11 driver for TuyaOpen.
 */
#ifndef __DHT11_H__
#define __DHT11_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int16_t temp_x10;     // temperature in 0.1 °C
    uint16_t humi_x10;    // relative humidity in 0.1 %
} DHT11_DATA_T;

/**
 * @brief Prepare the data pin (open drain with pull-up, line idle high). Call once.
 */
OPERATE_RET dht11_init(TUYA_GPIO_NUM_E pin);

/**
 * @brief Do one measurement. Blocks ~25 ms. Call no more often than once per second.
 *
 * @return OPRT_OK, OPRT_TIMEOUT (no/garbled response) or OPRT_CRC32_FAILED (checksum mismatch)
 */
OPERATE_RET dht11_read(TUYA_GPIO_NUM_E pin, DHT11_DATA_T *out);

#ifdef __cplusplus
}
#endif

#endif /* __DHT11_H__ */
