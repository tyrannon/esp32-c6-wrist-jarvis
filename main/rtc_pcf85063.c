#include "rtc_pcf85063.h"

#include <string.h>
#include "sdkconfig.h"

#define PCF85063_ADDR 0x51
#define PCF85063_REG_CONTROL1 0x00
#define PCF85063_REG_SECONDS 0x04
#define PCF85063_READ_LEN (PCF85063_REG_SECONDS + WATCH_RTC_TIME_REGS)
#define I2C_TIMEOUT_MS 50

static i2c_master_dev_handle_t s_dev;

esp_err_t rtc_pcf85063_init(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PCF85063_ADDR,
        .scl_speed_hz = CONFIG_BSP_I2C_CLK_SPEED_HZ,
    };
    return i2c_master_bus_add_device(bus, &cfg, &s_dev);
}

bool rtc_pcf85063_read(watch_time_t *out)
{
    /* Sets the chip's register pointer, then reads 0x00..0x0A in one go (no register is written). */
    const uint8_t start = PCF85063_REG_CONTROL1;
    uint8_t regs[PCF85063_READ_LEN];

    memset(out, 0, sizeof(*out));
    if (s_dev == NULL ||
        i2c_master_transmit_receive(s_dev, &start, 1, regs, sizeof(regs), I2C_TIMEOUT_MS) != ESP_OK) {
        return false;
    }
    return watch_rtc_decode(regs[PCF85063_REG_CONTROL1], &regs[PCF85063_REG_SECONDS], out);
}

#define PCF85063_C1_12H 0x02
#define PCF85063_C1_STOP 0x20

bool rtc_pcf85063_set(const watch_time_t *t)
{
    const uint8_t start = PCF85063_REG_CONTROL1;
    uint8_t control1;
    uint8_t frame[1 + WATCH_RTC_TIME_REGS];
    watch_time_t back;

    if (s_dev == NULL || !t->valid ||
        i2c_master_transmit_receive(s_dev, &start, 1, &control1, 1, I2C_TIMEOUT_MS) != ESP_OK) {
        return false;
    }
    /* 24-hour mode and a running clock; the other control bits (load capacitance) stay as they are. */
    if (control1 & (PCF85063_C1_12H | PCF85063_C1_STOP)) {
        const uint8_t fix[2] = {PCF85063_REG_CONTROL1, (uint8_t)(control1 & ~(PCF85063_C1_12H | PCF85063_C1_STOP))};
        if (i2c_master_transmit(s_dev, fix, sizeof(fix), I2C_TIMEOUT_MS) != ESP_OK) {
            return false;
        }
    }
    frame[0] = PCF85063_REG_SECONDS;
    watch_rtc_encode(t, &frame[1]); /* seconds bit 7 clear = the OS (oscillator stopped) flag cleared */
    if (i2c_master_transmit(s_dev, frame, sizeof(frame), I2C_TIMEOUT_MS) != ESP_OK) {
        return false;
    }
    if (!rtc_pcf85063_read(&back)) {
        return false;
    }
    int64_t drift = watch_time_to_epoch(&back) - watch_time_to_epoch(t);
    return drift >= 0 && drift <= 2;
}
