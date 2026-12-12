#include "watch_decode.h"

#include <stdio.h>
#include <string.h>

#define RTC_OS_BIT 0x80
#define RTC_12H_BIT 0x02
#define RTC_PM_BIT 0x20

static bool bcd_to_bin(uint8_t bcd, uint8_t *out)
{
    uint8_t hi = bcd >> 4;
    uint8_t lo = bcd & 0x0F;
    if (hi > 9 || lo > 9) {
        return false;
    }
    *out = (uint8_t)(hi * 10 + lo);
    return true;
}

static uint8_t days_in_month(uint16_t year, uint8_t month)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return (month == 2 && leap) ? 29 : days[month - 1];
}

/* Sakamoto's method; 0 = Sunday. */
static uint8_t weekday_of(uint16_t year, uint8_t month, uint8_t day)
{
    static const uint8_t t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    int y = year - (month < 3 ? 1 : 0);
    return (uint8_t)((y + y / 4 - y / 100 + y / 400 + t[month - 1] + day) % 7);
}

static bool decode_hour(uint8_t control1, uint8_t reg, uint8_t *hour)
{
    if (!(control1 & RTC_12H_BIT)) {
        return bcd_to_bin(reg & 0x3F, hour) && *hour <= 23;
    }
    uint8_t h12;
    if (!bcd_to_bin(reg & 0x1F, &h12) || h12 < 1 || h12 > 12) {
        return false;
    }
    *hour = (uint8_t)((h12 % 12) + ((reg & RTC_PM_BIT) ? 12 : 0));
    return true;
}

bool watch_rtc_decode(uint8_t control1, const uint8_t regs[WATCH_RTC_TIME_REGS], watch_time_t *out)
{
    watch_time_t t = {0};
    uint8_t yy = 0;

    memset(out, 0, sizeof(*out));
    if (regs[0] & RTC_OS_BIT) {
        return false; /* oscillator stopped at some point: time is not trustworthy */
    }
    if (!bcd_to_bin(regs[0] & 0x7F, &t.sec) || t.sec > 59) {
        return false;
    }
    if (!bcd_to_bin(regs[1] & 0x7F, &t.min) || t.min > 59) {
        return false;
    }
    if (!decode_hour(control1, regs[2], &t.hour)) {
        return false;
    }
    if (!bcd_to_bin(regs[5] & 0x1F, &t.month) || t.month < 1 || t.month > 12) {
        return false;
    }
    if (!bcd_to_bin(regs[6], &yy)) {
        return false;
    }
    t.year = (uint16_t)(2000 + yy);
    if (!bcd_to_bin(regs[3] & 0x3F, &t.day) || t.day < 1 || t.day > days_in_month(t.year, t.month)) {
        return false;
    }
    t.wday = weekday_of(t.year, t.month, t.day);
    t.valid = true;
    *out = t;
    return true;
}

void watch_pmu_decode(uint8_t reg00, uint8_t reg01, uint8_t reg30, uint8_t reg34, uint8_t reg35, watch_pmu_t *out)
{
    out->present = (reg00 & 0x08) != 0;
    out->vbus = (reg00 & 0x20) != 0;
    out->chg = (uint8_t)((reg01 >> 5) & 0x03);
    out->adc_on = (reg30 & 0x01) != 0;
    out->vbat_mv = (uint16_t)(((reg34 & 0x3F) << 8) | reg35);
}

void watch_battery_log_text(const watch_pmu_t *pmu, char *buf, size_t len)
{
    if (!pmu->present) {
        snprintf(buf, len, "none");
    } else if (!pmu->adc_on) {
        snprintf(buf, len, "present vbat=adc-off");
    } else {
        snprintf(buf, len, "present vbat=%u", (unsigned)pmu->vbat_mv);
    }
}

void watch_battery_screen_text(const watch_pmu_t *pmu, char *buf, size_t len)
{
    if (!pmu->present) {
        snprintf(buf, len, "battery: none");
    } else if (!pmu->adc_on) {
        snprintf(buf, len, "battery: present");
    } else {
        /* 0.6.7 (design decision 12-06: show the battery voltage, not a percent): two decimals. */
        unsigned hundredths = ((unsigned)pmu->vbat_mv + 5) / 10;
        snprintf(buf, len, "battery: %u.%02u V", hundredths / 100, hundredths % 100);
    }
}

void watch_time_text(const watch_time_t *t, char *buf, size_t len)
{
    if (!t->valid) {
        snprintf(buf, len, "--:--");
    } else {
        snprintf(buf, len, "%02u:%02u", (unsigned)t->hour, (unsigned)t->min);
    }
}

void watch_date_text(const watch_time_t *t, char *buf, size_t len)
{
    static const char *const wdays[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    static const char *const months[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                           "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
    if (!t->valid || t->wday > 6 || t->month < 1 || t->month > 12) {
        snprintf(buf, len, "%s", "");
        return;
    }
    /* \xE2\x80\xA2 = U+2022 bullet, which the built-in Montserrat fonts include */
    snprintf(buf, len, "%s  \xE2\x80\xA2  %s %02u", wdays[t->wday], months[t->month - 1], (unsigned)t->day);
}

/* Howard Hinnant's days_from_civil / civil_from_days. */
static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

#define EPOCH_2000 946684800LL  /* 2000-01-01 00:00:00 */
#define EPOCH_2100 4102444800LL /* 2100-01-01 00:00:00 */

bool watch_time_from_epoch(int64_t local_epoch, watch_time_t *out)
{
    memset(out, 0, sizeof(*out));
    if (local_epoch < EPOCH_2000 || local_epoch >= EPOCH_2100) {
        return false;
    }
    int64_t days = local_epoch / 86400;
    int secs = (int)(local_epoch % 86400);
    int64_t z = days + 719468;
    int64_t era = z / 146097;
    int doe = (int)(z - era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    int day = doy - (153 * mp + 2) / 5 + 1;
    int month = mp < 10 ? mp + 3 : mp - 9;
    int year = (int)(yoe + era * 400) + (month <= 2 ? 1 : 0);

    out->year = (uint16_t)year;
    out->month = (uint8_t)month;
    out->day = (uint8_t)day;
    out->hour = (uint8_t)(secs / 3600);
    out->min = (uint8_t)((secs % 3600) / 60);
    out->sec = (uint8_t)(secs % 60);
    out->wday = weekday_of(out->year, out->month, out->day);
    out->valid = true;
    return true;
}

int64_t watch_time_to_epoch(const watch_time_t *t)
{
    if (!t->valid) {
        return -1;
    }
    return days_from_civil(t->year, t->month, t->day) * 86400 + (int64_t)t->hour * 3600 + t->min * 60 + t->sec;
}

static uint8_t bin_to_bcd(unsigned v)
{
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

void watch_rtc_encode(const watch_time_t *t, uint8_t regs[WATCH_RTC_TIME_REGS])
{
    regs[0] = bin_to_bcd(t->sec) & 0x7F; /* bit 7 = OS, cleared */
    regs[1] = bin_to_bcd(t->min);
    regs[2] = bin_to_bcd(t->hour);
    regs[3] = bin_to_bcd(t->day);
    regs[4] = t->wday;
    regs[5] = bin_to_bcd(t->month);
    regs[6] = bin_to_bcd((unsigned)(t->year % 100));
}

int watch_time_local_min(const watch_time_t *t)
{
    return t->valid ? t->hour * 60 + t->min : 0;
}
