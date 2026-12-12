#include <stdio.h>
#include <string.h>

#include "watch_decode.h"

static int s_checks;
static int s_failures;

#define CHECK(cond)                                                    \
    do {                                                               \
        s_checks++;                                                    \
        if (!(cond)) {                                                 \
            s_failures++;                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                              \
    } while (0)

#define CHECK_STR(got, want)                                                          \
    do {                                                                              \
        s_checks++;                                                                   \
        if (strcmp((got), (want)) != 0) {                                             \
            s_failures++;                                                             \
            printf("FAIL %s:%d: got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), (want)); \
        }                                                                             \
    } while (0)

/* Fri 2026-12-04 10:09:37, 24-hour mode. Weekday register deliberately wrong (3): it must be ignored. */
static const uint8_t GOOD[WATCH_RTC_TIME_REGS] = {0x37, 0x09, 0x10, 0x04, 0x03, 0x12, 0x26};

static bool decode_with(int index, uint8_t value, uint8_t control1, watch_time_t *t)
{
    uint8_t regs[WATCH_RTC_TIME_REGS];
    memcpy(regs, GOOD, sizeof(regs));
    if (index >= 0) {
        regs[index] = value;
    }
    return watch_rtc_decode(control1, regs, t);
}

static void test_rtc_valid(void)
{
    watch_time_t t;
    char buf[32];

    CHECK(decode_with(-1, 0, 0x00, &t));
    CHECK(t.valid);
    CHECK(t.year == 2026 && t.month == 12 && t.day == 4);
    CHECK(t.hour == 10 && t.min == 9 && t.sec == 37);
    CHECK(t.wday == 5);
    watch_time_text(&t, buf, sizeof(buf));
    CHECK_STR(buf, "10:09");
    watch_date_text(&t, buf, sizeof(buf));
    CHECK_STR(buf, "FRI  \xE2\x80\xA2  DEC 04");

    /* Unused high bits in minutes/hours/days/months are ignored. */
    CHECK(decode_with(1, 0x89, 0x00, &t) && t.min == 9);
    CHECK(decode_with(2, 0xD0, 0x00, &t) && t.hour == 10);
    CHECK(decode_with(3, 0xC4, 0x00, &t) && t.day == 4);
    CHECK(decode_with(5, 0xF2, 0x00, &t) && t.month == 12);

    /* Edges */
    CHECK(decode_with(2, 0x23, 0x00, &t) && t.hour == 23);
    CHECK(decode_with(2, 0x00, 0x00, &t) && t.hour == 0);
    CHECK(decode_with(0, 0x59, 0x00, &t) && t.sec == 59);
}

static void test_rtc_weekday_and_leap(void)
{
    /* Sat 2000-01-01, Thu 2024-02-29, Thu 2099-12-31 */
    const uint8_t y2k[WATCH_RTC_TIME_REGS] = {0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00};
    const uint8_t leap[WATCH_RTC_TIME_REGS] = {0x00, 0x00, 0x00, 0x29, 0x00, 0x02, 0x24};
    const uint8_t last[WATCH_RTC_TIME_REGS] = {0x59, 0x59, 0x23, 0x31, 0x00, 0x12, 0x99};
    const uint8_t noleap[WATCH_RTC_TIME_REGS] = {0x00, 0x00, 0x00, 0x29, 0x00, 0x02, 0x26};
    const uint8_t apr31[WATCH_RTC_TIME_REGS] = {0x00, 0x00, 0x00, 0x31, 0x00, 0x04, 0x26};
    watch_time_t t;

    CHECK(watch_rtc_decode(0, y2k, &t) && t.wday == 6 && t.year == 2000);
    CHECK(watch_rtc_decode(0, leap, &t) && t.wday == 4 && t.day == 29);
    CHECK(watch_rtc_decode(0, last, &t) && t.wday == 4 && t.year == 2099);
    CHECK(!watch_rtc_decode(0, noleap, &t) && !t.valid);
    CHECK(!watch_rtc_decode(0, apr31, &t) && !t.valid);
}

static void test_rtc_12h_mode(void)
{
    watch_time_t t;

    CHECK(decode_with(2, 0x12, 0x02, &t) && t.hour == 0);  /* 12 AM */
    CHECK(decode_with(2, 0x01, 0x02, &t) && t.hour == 1);  /* 1 AM */
    CHECK(decode_with(2, 0x32, 0x02, &t) && t.hour == 12); /* 12 PM */
    CHECK(decode_with(2, 0x31, 0x02, &t) && t.hour == 23); /* 11 PM */
    CHECK(!decode_with(2, 0x00, 0x02, &t));                /* hour 0 does not exist in 12-hour mode */
    CHECK(!decode_with(2, 0x13, 0x02, &t));
}

static void test_rtc_os_bit(void)
{
    watch_time_t t;
    char buf[32];

    CHECK(!decode_with(0, 0x37 | 0x80, 0x00, &t));
    CHECK(!t.valid);
    watch_time_text(&t, buf, sizeof(buf));
    CHECK_STR(buf, "--:--");
    watch_date_text(&t, buf, sizeof(buf));
    CHECK_STR(buf, "");
}

static void test_rtc_out_of_range(void)
{
    watch_time_t t;

    CHECK(!decode_with(0, 0x60, 0x00, &t)); /* 60 s */
    CHECK(!decode_with(0, 0x3A, 0x00, &t)); /* bad BCD nibble */
    CHECK(!decode_with(1, 0x60, 0x00, &t)); /* 60 min */
    CHECK(!decode_with(1, 0x0F, 0x00, &t));
    CHECK(!decode_with(2, 0x24, 0x00, &t)); /* 24 h */
    CHECK(!decode_with(2, 0x1B, 0x00, &t));
    CHECK(!decode_with(3, 0x00, 0x00, &t)); /* day 0 */
    CHECK(!decode_with(3, 0x32, 0x00, &t)); /* day 32 */
    CHECK(!decode_with(5, 0x00, 0x00, &t)); /* month 0 */
    CHECK(!decode_with(5, 0x13, 0x00, &t)); /* month 13 */
    CHECK(!decode_with(6, 0xA0, 0x00, &t)); /* bad BCD year */
    CHECK(!t.valid && t.hour == 0 && t.year == 0);

    /* A blank chip reading 0xFF everywhere must not look like a time. */
    const uint8_t ff[WATCH_RTC_TIME_REGS] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(!watch_rtc_decode(0xFF, ff, &t));
    /* All zeros: OS clear but day 0 / month 0. */
    const uint8_t zero[WATCH_RTC_TIME_REGS] = {0};
    CHECK(!watch_rtc_decode(0x00, zero, &t));
}

static void test_pmu_present_and_charge(void)
{
    watch_pmu_t p;

    watch_pmu_decode(0x08, 0x00, 0x01, 0x00, 0x00, &p);
    CHECK(p.present);
    watch_pmu_decode(0xF7, 0x00, 0x01, 0x00, 0x00, &p); /* every bit but bit 3 */
    CHECK(!p.present);
    watch_pmu_decode(0x00, 0xFF, 0x01, 0x00, 0x00, &p);
    CHECK(!p.present);

    for (unsigned chg = 0; chg < 4; chg++) {
        watch_pmu_decode(0x08, (uint8_t)(chg << 5), 0x01, 0x00, 0x00, &p);
        CHECK(p.chg == chg);
        /* The other bits of 0x01 must not leak in. */
        watch_pmu_decode(0x08, (uint8_t)((chg << 5) | 0x9F), 0x01, 0x00, 0x00, &p);
        CHECK(p.chg == chg);
    }
}

static void test_battery_none(void)
{
    watch_pmu_t p;
    char buf[32];

    /* No battery: whatever the VBAT registers hold is not reported. */
    watch_pmu_decode(0x20, 0x00, 0x01, 0x0F, 0x48, &p);
    CHECK(!p.present);
    watch_battery_log_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "none");
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: none");

    /* None wins over ADC-off too. */
    watch_pmu_decode(0x00, 0x00, 0x00, 0x0F, 0x48, &p);
    watch_battery_log_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "none");
}

static void test_battery_present_value(void)
{
    watch_pmu_t p;
    char buf[32];

    watch_pmu_decode(0x08, 0x20, 0x01, 0x0F, 0x48, &p); /* 0x0F48 = 3912 mV */
    CHECK(p.present && p.adc_on && p.vbat_mv == 3912);
    watch_battery_log_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "present vbat=3912");
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: 3.91 V");

    watch_pmu_decode(0x08, 0x20, 0x01, 0x0F, 0x6E, &p); /* 3950 -> 3.95 V */
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: 3.95 V");
    watch_pmu_decode(0x08, 0x20, 0x01, 0x0F, 0x73, &p); /* 3955 rounds up -> 3.96 V */
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: 3.96 V");
    watch_pmu_decode(0x08, 0x20, 0x01, 0x0F, 0x6D, &p); /* 3949 rounds up -> 3.95 V */
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: 3.95 V");
    watch_pmu_decode(0x08, 0x20, 0x01, 0x10, 0x68, &p); /* 4200 */
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: 4.20 V");
    watch_pmu_decode(0x08, 0x20, 0x01, 0x00, 0x00, &p); /* present, reads 0 */
    watch_battery_log_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "present vbat=0");
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: 0.00 V");

    /* Only bit 0 of 0x30 is the VBAT ADC. */
    watch_pmu_decode(0x08, 0x20, 0xFF, 0x0F, 0x48, &p);
    CHECK(p.adc_on);
}

static void test_battery_present_adc_off(void)
{
    watch_pmu_t p;
    char buf[32];

    watch_pmu_decode(0x08, 0x20, 0xFE, 0x0F, 0x48, &p);
    CHECK(p.present && !p.adc_on);
    watch_battery_log_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "present vbat=adc-off");
    watch_battery_screen_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "battery: present");
}

static void test_vbat_top_bits_ignored(void)
{
    watch_pmu_t p;
    char buf[32];

    watch_pmu_decode(0x08, 0x20, 0x01, 0xCF, 0x48, &p); /* bits 7:6 of 0x34 set */
    CHECK(p.vbat_mv == 3912);
    watch_battery_log_text(&p, buf, sizeof(buf));
    CHECK_STR(buf, "present vbat=3912");
    watch_pmu_decode(0x08, 0x20, 0x01, 0xFF, 0xFF, &p);
    CHECK(p.vbat_mv == 0x3FFF);
}

static void test_small_buffers(void)
{
    watch_pmu_t p;
    watch_time_t t;
    char tiny[4];

    watch_pmu_decode(0x08, 0x20, 0x01, 0x0F, 0x48, &p);
    watch_battery_log_text(&p, tiny, sizeof(tiny));
    CHECK(strlen(tiny) == 3);
    watch_battery_screen_text(&p, tiny, sizeof(tiny));
    CHECK(strlen(tiny) == 3);
    CHECK(watch_rtc_decode(0, GOOD, &t));
    watch_time_text(&t, tiny, sizeof(tiny));
    CHECK_STR(tiny, "10:");
    watch_date_text(&t, tiny, sizeof(tiny));
    CHECK_STR(tiny, "FRI");
}

int main(void)
{
    test_rtc_valid();
    test_rtc_weekday_and_leap();
    test_rtc_12h_mode();
    test_rtc_os_bit();
    test_rtc_out_of_range();
    test_pmu_present_and_charge();
    test_battery_none();
    test_battery_present_value();
    test_battery_present_adc_off();
    test_vbat_top_bits_ignored();
    test_small_buffers();

    printf("%s: %d checks, %d failures\n", s_failures ? "FAIL" : "PASS", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
