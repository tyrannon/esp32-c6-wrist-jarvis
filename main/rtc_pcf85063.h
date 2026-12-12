#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "watch_decode.h"

/* PCF85063 RTC. It holds LOCAL time; only rtc_pcf85063_set (the Mac's WATCH1 TIME) writes it. */
esp_err_t rtc_pcf85063_init(i2c_master_bus_handle_t bus);

/* Fills *out; returns out->valid (false on I2C failure, OS bit set, or nonsense fields). */
bool rtc_pcf85063_read(watch_time_t *out);

/* Sets the clock (24-hour mode, OS flag cleared) and reads it back. false = not set for sure. */
bool rtc_pcf85063_set(const watch_time_t *t);
