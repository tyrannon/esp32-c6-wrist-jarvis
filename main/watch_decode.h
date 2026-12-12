#pragma once

/* Pure register decoding for the watch. No ESP-IDF headers: this file also builds on the host (tests/). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WATCH_RTC_TIME_REGS 7 /* PCF85063 registers 0x04..0x0A */

typedef struct {
    bool valid;
    uint16_t year; /* 2000..2099 */
    uint8_t month; /* 1..12 */
    uint8_t day;   /* 1..31 */
    uint8_t wday;  /* 0 = Sunday, computed from the date (the chip's weekday register is not trusted) */
    uint8_t hour;  /* 0..23 */
    uint8_t min;
    uint8_t sec;
} watch_time_t;

/* control1 = register 0x00 (bit 1 = 12-hour mode); regs = 0x04..0x0A. Returns out->valid. */
bool watch_rtc_decode(uint8_t control1, const uint8_t regs[WATCH_RTC_TIME_REGS], watch_time_t *out);

typedef struct {
    bool present;     /* reg 0x00 bit 3 */
    bool vbus;        /* reg 0x00 bit 5 (VBUS good = on USB power) */
    uint8_t chg;      /* reg 0x01 bits 6:5, 0..3 */
    bool adc_on;      /* reg 0x30 bit 0 (VBAT ADC enabled) */
    uint16_t vbat_mv; /* 14-bit, 1 mV per LSB; only meaningful when present && adc_on */
} watch_pmu_t;

void watch_pmu_decode(uint8_t reg00, uint8_t reg01, uint8_t reg30, uint8_t reg34, uint8_t reg35, watch_pmu_t *out);

/* "none" | "present vbat=<mV>" | "present vbat=adc-off" */
void watch_battery_log_text(const watch_pmu_t *pmu, char *buf, size_t len);

/* 0.6.7: "battery: none" | "battery: 3.91 V" | "battery: present" (ADC off) */
void watch_battery_screen_text(const watch_pmu_t *pmu, char *buf, size_t len);

/* "10:09" or "--:--" when invalid */
void watch_time_text(const watch_time_t *t, char *buf, size_t len);

/* "FRI <bullet> DEC 04", or "" when invalid */
void watch_date_text(const watch_time_t *t, char *buf, size_t len);

/* ---- wall clock (0.2.0): the RTC holds LOCAL time; "local epoch" = seconds since 1970 read as if local were UTC ---- */

/* Fills *out from a local epoch (valid only for 2000..2099, the RTC's range). Returns out->valid. */
bool watch_time_from_epoch(int64_t local_epoch, watch_time_t *out);
/* The inverse; -1 when !t->valid. */
int64_t watch_time_to_epoch(const watch_time_t *t);
/* Registers 0x04..0x0A for the PCF85063 in 24-hour mode; the OS bit (seconds bit 7) is written clear. */
void watch_rtc_encode(const watch_time_t *t, uint8_t regs[WATCH_RTC_TIME_REGS]);
/* Minutes since local midnight, 0..1439 (0 when invalid). */
int watch_time_local_min(const watch_time_t *t);
