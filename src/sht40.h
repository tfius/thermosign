/**
 * @file sht40.h
 * @brief Minimal SHT40/SHT41/SHT45 (SHT4x) driver for TuyaOpen, hardware I2C.
 */
#ifndef __SHT40_H__
#define __SHT40_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Set up the I2C port on the given pins (100 kHz). Does not require the sensor to be present.
 */
OPERATE_RET sht40_init(TUYA_I2C_NUM_E port, TUYA_GPIO_NUM_E scl, TUYA_GPIO_NUM_E sda);

/**
 * @brief One high-precision measurement. Blocks ~10 ms.
 *
 * @param[out] temp_x10 temperature in 0.1 °C
 * @param[out] humi_x10 relative humidity in 0.1 %
 *
 * @return OPRT_OK, an I2C error if no sensor answers, or OPRT_CRC32_FAILED
 */
OPERATE_RET sht40_read(TUYA_I2C_NUM_E port, int16_t *temp_x10, uint16_t *humi_x10);

#ifdef __cplusplus
}
#endif

#endif /* __SHT40_H__ */
