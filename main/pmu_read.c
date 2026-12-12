#include "pmu_read.h"

#include <string.h>
#include "sdkconfig.h"

#define AXP2101_ADDR 0x34
#define AXP2101_REG_STATUS1 0x00 /* 0x00 and 0x01 are read together */
#define AXP2101_REG_ADC_ENABLE 0x30
#define AXP2101_REG_VBAT_H 0x34 /* 0x34 and 0x35 are read together */
#define I2C_TIMEOUT_MS 50

static i2c_master_dev_handle_t s_dev;

esp_err_t pmu_read_init(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP2101_ADDR,
        .scl_speed_hz = CONFIG_BSP_I2C_CLK_SPEED_HZ,
    };
    return i2c_master_bus_add_device(bus, &cfg, &s_dev);
}

static bool read_regs(uint8_t start, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &start, 1, buf, len, I2C_TIMEOUT_MS) == ESP_OK;
}

bool pmu_read_status(watch_pmu_t *out)
{
    uint8_t status[2];
    uint8_t adc_en;
    uint8_t vbat[2];

    memset(out, 0, sizeof(*out));
    if (s_dev == NULL ||
        !read_regs(AXP2101_REG_STATUS1, status, sizeof(status)) ||
        !read_regs(AXP2101_REG_ADC_ENABLE, &adc_en, 1) ||
        !read_regs(AXP2101_REG_VBAT_H, vbat, sizeof(vbat))) {
        return false;
    }
    watch_pmu_decode(status[0], status[1], adc_en, vbat[0], vbat[1], out);
    return true;
}

int pmu_reg_read(void *ctx, uint8_t reg, uint8_t *val)
{
    (void)ctx;
    return (s_dev != NULL && read_regs(reg, val, 1)) ? 0 : -1;
}

int pmu_reg_write(void *ctx, uint8_t reg, uint8_t val)
{
    const uint8_t frame[2] = {reg, val};

    (void)ctx;
    return (s_dev != NULL && i2c_master_transmit(s_dev, frame, sizeof(frame), I2C_TIMEOUT_MS) == ESP_OK) ? 0 : -1;
}
