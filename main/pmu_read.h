#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "watch_decode.h"

/* AXP2101 PMU. Status reads here; the only writes are the shared axp2101_cfg's, through pmu_reg_write. */
esp_err_t pmu_read_init(i2c_master_bus_handle_t bus);

/* Returns false (and zeroes *out) when the PMU did not answer. */
bool pmu_read_status(watch_pmu_t *out);

/* Single-register I/O in the shape axp2101_cfg wants (axp_rd_fn / axp_wr_fn; ctx unused). 0 = ok. */
int pmu_reg_read(void *ctx, uint8_t reg, uint8_t *val);
int pmu_reg_write(void *ctx, uint8_t reg, uint8_t val);
