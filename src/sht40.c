/**
 * @file sht40.c
 * @brief Minimal SHT40/SHT41/SHT45 (SHT4x) driver for TuyaOpen, hardware I2C.
 *
 * SHT4x is single-shot: every reading is "send 0xFD, wait <= 8.3 ms, read 6 bytes"
 * (temp MSB, LSB, CRC, humidity MSB, LSB, CRC). Datasheet conversion:
 *   T  = -45 + 175 * raw / 65535   [°C]
 *   RH =  -6 + 125 * raw / 65535   [%], clamped to 0..100
 */
#include "tal_api.h"
#include "tkl_i2c.h"
#include "tkl_pinmux.h"

#include "sht40.h"

#define SHT40_ADDR          0x44  // SHT40-A (most breakouts). SHT40-B is 0x45.
#define SHT40_CMD_MEAS_HIGH 0xFD  // high precision, max 8.3 ms
#define SHT40_MEAS_WAIT_MS  10

static uint8_t __crc8(const uint8_t *data, int len)
{
    uint8_t crc = 0xFF;
    int i, b;

    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

OPERATE_RET sht40_init(TUYA_I2C_NUM_E port, TUYA_GPIO_NUM_E scl, TUYA_GPIO_NUM_E sda)
{
    TUYA_IIC_BASE_CFG_T cfg = {
        .role = TUYA_IIC_MODE_MASTER,
        .speed = TUYA_IIC_BUS_SPEED_100K,
        .addr_width = TUYA_IIC_ADDRESS_7BIT,
    };

    if (TUYA_I2C_NUM_1 == port) {
        tkl_io_pinmux_config(scl, TUYA_IIC1_SCL);
        tkl_io_pinmux_config(sda, TUYA_IIC1_SDA);
    } else if (TUYA_I2C_NUM_0 == port) {
        tkl_io_pinmux_config(scl, TUYA_IIC0_SCL);
        tkl_io_pinmux_config(sda, TUYA_IIC0_SDA);
    } else {
        return OPRT_NOT_SUPPORTED;
    }
    return tkl_i2c_init(port, &cfg);
}

OPERATE_RET sht40_read(TUYA_I2C_NUM_E port, int16_t *temp_x10, uint16_t *humi_x10)
{
    OPERATE_RET rt = OPRT_OK;
    uint8_t cmd = SHT40_CMD_MEAS_HIGH;
    uint8_t buf[6] = {0};
    uint32_t raw_t, raw_h;
    int32_t rh;

    if (NULL == temp_x10 || NULL == humi_x10) {
        return OPRT_INVALID_PARM;
    }

    rt = tkl_i2c_master_send(port, SHT40_ADDR, &cmd, 1, FALSE);
    if (OPRT_OK != rt) {
        return rt;  // no sensor on the bus (NACK)
    }
    tal_system_sleep(SHT40_MEAS_WAIT_MS);

    rt = tkl_i2c_master_receive(port, SHT40_ADDR, buf, sizeof(buf), FALSE);
    if (OPRT_OK != rt) {
        return rt;
    }
    if (__crc8(&buf[0], 2) != buf[2] || __crc8(&buf[3], 2) != buf[5]) {
        return OPRT_CRC32_FAILED;
    }

    raw_t = ((uint32_t)buf[0] << 8) | buf[1];
    raw_h = ((uint32_t)buf[3] << 8) | buf[4];

    *temp_x10 = (int16_t)(-450 + (int32_t)((1750 * raw_t + 32767) / 65535));
    rh = -60 + (int32_t)((1250 * raw_h + 32767) / 65535);
    if (rh < 0) {
        rh = 0;
    } else if (rh > 1000) {
        rh = 1000;
    }
    *humi_x10 = (uint16_t)rh;

    return OPRT_OK;
}
