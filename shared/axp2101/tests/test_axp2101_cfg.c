/* Host tests for axp2101_cfg (ULTRON 11-30). Build + run: sh shared/axp2101/tests/run.sh */
#include "axp2101_cfg.h"

#include <stdio.h>
#include <string.h>

static int g_fail, g_checks;
#define CHECK(c, msg) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)

/* A fake chip: 256 registers, a writable mask per register (datasheet RO bits stay put), failure injection. */
typedef struct {
    uint8_t reg[256], rw[256];
    int writes, wlog_n;
    uint8_t wlog[64][2];
    int fail_wr_reg, fail_rd_reg, stuck_reg; /* -1 = none; stuck = writes are ignored (read-back mismatch) */
    int en_decay_on, en_decay; /* the enable reads back once, then drops (the chip changed its mind) */
} chip_t;

static int c_rd(void *ctx, uint8_t r, uint8_t *v)
{
    chip_t *c = ctx;
    if (c->fail_rd_reg == r) return -1;
    if (r == 0x18 && c->en_decay > 0 && --c->en_decay == 0) c->reg[0x18] = (uint8_t)(c->reg[0x18] & ~0x02u);
    *v = c->reg[r];
    return 0;
}

static int c_wr(void *ctx, uint8_t r, uint8_t v)
{
    chip_t *c = ctx;
    c->writes++;
    if (c->wlog_n < 64) { c->wlog[c->wlog_n][0] = r; c->wlog[c->wlog_n][1] = v; c->wlog_n++; }
    if (c->fail_wr_reg == r) return -1;
    if (c->stuck_reg == r) return 0;
    c->reg[r] = (uint8_t)((c->reg[r] & (uint8_t)~c->rw[r]) | (v & c->rw[r]));
    if (r == 0x18 && (v & 0x02u) && c->en_decay_on) c->en_decay = 2;
    return 0;
}

/* Mochi as read live 11-30: s1 0x20, s2 0x15, 30H 0x03, 18H 0x0a (and MOCHI later: 0x00), VBAT 0; POR defaults elsewhere */
static void chip_init(chip_t *c, uint8_t r18)
{
    memset(c, 0, sizeof *c);
    c->fail_wr_reg = c->fail_rd_reg = c->stuck_reg = -1;
    c->reg[0x00] = 0x20; c->reg[0x01] = 0x15; c->reg[0x18] = r18; c->reg[0x30] = 0x03;
    c->reg[0x61] = 0x05; c->reg[0x62] = 0x09; c->reg[0x63] = 0x15; c->reg[0x64] = 0x03; c->reg[0x67] = 0xA6;
    c->reg[0x68] = 0x00; c->reg[0x50] = 0x16;
    c->rw[0x18] = 0x0F; c->rw[0x30] = 0x3F; c->rw[0x61] = 0x0F; c->rw[0x62] = 0x1F; c->rw[0x63] = 0x1F;
    c->rw[0x64] = 0x07; c->rw[0x67] = 0xF7; c->rw[0x68] = 0x01; c->rw[0x50] = 0x1F;
}

static axp_io_t io_of(chip_t *c) { axp_io_t io = {c_rd, c_wr, c}; return io; }

static int first_write_index(const chip_t *c, uint8_t reg)
{
    for (int i = 0; i < c->wlog_n; i++) if (c->wlog[i][0] == reg) return i;
    return -1;
}

static int last_write_index(const chip_t *c, uint8_t reg)
{
    for (int i = c->wlog_n - 1; i >= 0; i--) if (c->wlog[i][0] == reg) return i;
    return -1;
}

static void test_datasheet_steps(void)
{
    CHECK(axp_icc_code_ma(0) == 0 && axp_icc_code_ma(1) == 25 && axp_icc_code_ma(4) == 100 && axp_icc_code_ma(8) == 200,
          "62H: 25 mA x N up to 200 mA");
    CHECK(axp_icc_code_ma(9) == 300 && axp_icc_code_ma(0x15) == 1500 && axp_icc_code_ma(0x16) == -1, "62H: 100 mA steps above, reserved after 1500");
    CHECK(axp_icc_code_at_most(100) == 4, "100 mA limit -> code 4");
    CHECK(axp_icc_code_at_most(250) == 8, "250 mA limit -> 200 mA (300 would round UP)");
    CHECK(axp_icc_code_at_most(299) == 8 && axp_icc_code_at_most(300) == 9, "never rounds up");
    CHECK(axp_icc_code_at_most(24) == 0, "below one step = 0 mA, never 25");
    for (int lim = 0; lim <= 1600; lim++) {
        const int ma = axp_icc_code_ma(axp_icc_code_at_most(lim));
        if (ma > lim) { CHECK(0, "a step above the limit"); break; }
    }
}

static void test_known_cells_never_above_half_c(void)
{
    const axp_cell_t cells[] = {AXP_CELL_EHAO_302530_200, AXP_CELL_XW_702530_500};
    for (size_t i = 0; i < 2; i++) {
        const axp_cell_cfg_t *c = axp_cell_cfg(cells[i]);
        CHECK(c != NULL, "known cell");
        CHECK(axp_icc_code_ma(c->icc_code) * 2 <= c->capacity_mah, "ICC <= 0.5C");
        CHECK(c->iprechg_code * 25 * 2 <= c->capacity_mah && c->iprechg_code <= 8, "precharge <= 0.5C, valid code");
        CHECK(c->iterm_code >= 1 && c->iterm_code * 25 <= 25, "termination 25 mA, enabled");
    }
    CHECK(axp_icc_code_ma(axp_cell_cfg(AXP_CELL_EHAO_302530_200)->icc_code) == 100, "Mochi 100 mA");
    CHECK(axp_icc_code_ma(axp_cell_cfg(AXP_CELL_XW_702530_500)->icc_code) == 200, "orb 200 mA");
    CHECK(axp_cell_cfg((axp_cell_t)0) == NULL && axp_cell_cfg((axp_cell_t)3) == NULL, "unknown cells refused");
}

static void test_window(void)
{
    CHECK(!axp_charge_allowed(AXP_CHG_AUTO, true, 6 * 60 + 59), "06:59 no");
    CHECK(axp_charge_allowed(AXP_CHG_AUTO, true, 7 * 60), "07:00 yes");
    CHECK(axp_charge_allowed(AXP_CHG_AUTO, true, 20 * 60 + 59), "20:59 yes");
    CHECK(!axp_charge_allowed(AXP_CHG_AUTO, true, 21 * 60), "21:00 no");
    CHECK(!axp_charge_allowed(AXP_CHG_AUTO, true, 23 * 60), "night no");
    CHECK(!axp_charge_allowed(AXP_CHG_AUTO, false, 12 * 60), "unknown clock = no charge");
    CHECK(!axp_charge_allowed(AXP_CHG_AUTO, true, -1) && !axp_charge_allowed(AXP_CHG_AUTO, true, 5000), "garbage minute no");
    CHECK(axp_charge_allowed(AXP_CHG_ON, false, 0), "ON = allowed now, any clock");
    CHECK(!axp_charge_allowed(AXP_CHG_OFF, true, 12 * 60), "OFF = never");
    CHECK(!axp_charge_allowed((axp_chg_mode_t)7, true, 12 * 60), "a bad mode = no charge");
}

static void test_apply_allowed_from_mochi_state(void)
{
    chip_t c; chip_init(&c, 0x00); /* MOCHI: 18H reads 0x00 (gauge and charge both off) */
    axp_io_t io = io_of(&c);
    axp_report_t r;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_EHAO_302530_200, true, &r) == AXP_OK, "apply ok");
    CHECK(c.reg[0x68] == 0x01, "battery detection on");
    CHECK((c.reg[0x30] & 0x01) == 0x01, "VBAT ADC on");
    CHECK((c.reg[0x18] & 0x08) == 0x08, "gauge on (MOCHI point 2)");
    CHECK((c.reg[0x18] & 0x02) == 0x02, "charger on");
    CHECK(c.reg[0x62] == 0x04 && c.reg[0x61] == 0x01 && c.reg[0x63] == 0x11 && c.reg[0x64] == 0x03, "Mochi limits");
    CHECK((c.reg[0x67] & 0x44) == 0x44, "safety timers on");
    CHECK(c.reg[0x50] == 0x12, "50H = Ultron's proven 0x12 (TS does not gate the charger)");
    const int en = last_write_index(&c, 0x18);
    CHECK(en == c.wlog_n - 1 && (c.wlog[en][1] & 0x02), "the enable is the LAST write");
    CHECK(r.charger_en && r.allowed && r.err == 0 && r.icc_ma == 100, "report");
}

static void test_idempotent_zero_writes(void)
{
    chip_t c; chip_init(&c, 0x00);
    axp_io_t io = io_of(&c);
    axp_report_t r;
    (void)axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r);
    c.writes = 0; c.wlog_n = 0;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r) == AXP_OK && c.writes == 0, "matching chip: zero writes (allowed)");
    CHECK(r.writes == 0, "report counts zero writes");
    (void)axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, false, &r);
    c.writes = 0;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, false, &r) == AXP_OK && c.writes == 0, "matching chip: zero writes (off)");
    /* charge done keeps 18H[1] = 1 (6.7.3.3): still nothing to write */
    (void)axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r);
    c.reg[0x01] = 0x04; c.writes = 0;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r) == AXP_OK && c.writes == 0, "charge done: no restart");
}

static void test_disallow_clears_enable_first(void)
{
    chip_t c; chip_init(&c, 0x0A); /* charging on with POR limits (300 mA, too much for both cells) */
    axp_io_t io = io_of(&c);
    axp_report_t r;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_EHAO_302530_200, false, &r) == AXP_OK, "apply off ok");
    CHECK(first_write_index(&c, 0x18) == 0 && (c.wlog[0][1] & 0x02) == 0, "the enable is cleared FIRST");
    CHECK((c.reg[0x18] & 0x0A) == 0x08, "charger off, gauge stays on");
    CHECK(c.reg[0x62] == 0x04, "limits still set right while off");
    CHECK(!r.charger_en && !r.allowed, "report says off");
}

static void test_limits_change_under_running_charger(void)
{
    chip_t c; chip_init(&c, 0x0A); /* charging at 300 mA */
    axp_io_t io = io_of(&c);
    axp_report_t r;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_EHAO_302530_200, true, &r) == AXP_OK, "apply ok");
    CHECK(first_write_index(&c, 0x18) == 0 && (c.wlog[0][1] & 0x02) == 0, "off before the current changes");
    CHECK(first_write_index(&c, 0x62) > 0, "ICC after the off");
    CHECK(last_write_index(&c, 0x18) == c.wlog_n - 1 && (c.reg[0x18] & 0x02), "back on last");
    CHECK(c.reg[0x62] == 0x04, "100 mA");
}

static void test_failures_leave_charger_off(void)
{
    axp_report_t r;
    chip_t c; chip_init(&c, 0x0A);
    axp_io_t io = io_of(&c);
    c.stuck_reg = 0x62; /* ICC read-back never changes */
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_EHAO_302530_200, true, &r) == AXP_E_VERIFY, "stuck ICC = verify error");
    CHECK((c.reg[0x18] & 0x02) == 0, "charger off after a verify error");
    CHECK(r.err == AXP_E_VERIFY && !r.charger_en, "report");

    chip_init(&c, 0x0A);
    c.fail_wr_reg = 0x63;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r) == AXP_E_IO, "write failure = I/O error");
    CHECK((c.reg[0x18] & 0x02) == 0, "charger off after a write failure");

    chip_init(&c, 0x08);
    c.stuck_reg = 0x18; /* the enable never sticks */
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r) == AXP_E_VERIFY, "enable not read back = error");

    chip_init(&c, 0x0A);
    c.fail_rd_reg = 0x64;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r) == AXP_E_IO, "read failure = I/O error");
    CHECK((c.reg[0x18] & 0x02) == 0, "charger off after a read failure");

    chip_init(&c, 0x0A);
    CHECK(axp2101_cfg_apply(&io, (axp_cell_t)9, true, &r) == AXP_E_CELL, "unknown cell refused");
    CHECK((c.reg[0x18] & 0x02) == 0 && c.reg[0x62] == 0x09, "unknown cell: charger off, limits untouched");
    CHECK(!r.allowed && r.icc_ma == 0, "unknown cell report");

    chip_init(&c, 0x08);
    c.en_decay_on = 1;
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, &r) == AXP_E_VERIFY, "final cross-check: the enable dropped after its read-back");
    CHECK((c.reg[0x18] & 0x02) == 0 && !r.charger_en, "cross-check failure leaves it off");

    chip_init(&c, 0x08);
    CHECK(axp2101_cfg_apply(NULL, AXP_CELL_XW_702530_500, true, &r) == AXP_E_ARG, "null io");
    CHECK(axp2101_cfg_apply(&io, AXP_CELL_XW_702530_500, true, NULL) == AXP_OK, "out may be NULL");
}

static void test_read_and_line(void)
{
    chip_t c; chip_init(&c, 0x0A);
    c.reg[0x00] = 0x28; c.reg[0x01] = 0x22; c.reg[0x34] = 0xCF; c.reg[0x35] = 0x48; c.reg[0x48] = 0x08; c.reg[0xA4] = 57;
    axp_io_t io = io_of(&c);
    axp_report_t r;
    CHECK(axp2101_cfg_read(&io, &r) == AXP_OK, "read ok");
    CHECK(r.vbat_mv == 0x0F48, "vbat 14-bit, debug bits 7:6 masked (3912 mV)");
    CHECK(r.present && r.vbus_good && r.charger_en, "status bits");
    CHECK(r.chg_state == 2 && r.direction == 1, "cc, charging");
    CHECK(r.ts_fault, "TS over-temperature in charge is flagged");
    char line[400];
    const int n = axp2101_cfg_line(&r, line, sizeof line);
    CHECK(n > 0 && strstr(line, "vbat=3912") && strstr(line, "st=cc") && strstr(line, "ts_flt=1") && strstr(line, "r68=00"), "line");
    char small[10];
    CHECK(axp2101_cfg_line(&r, small, sizeof small) == 9 && strlen(small) == 9, "truncates safely");
    CHECK(strcmp(axp_chg_state_name(4), "done") == 0 && strcmp(axp_chg_state_name(7), "?") == 0, "state names");
}

int main(void)
{
    test_datasheet_steps();
    test_known_cells_never_above_half_c();
    test_window();
    test_apply_allowed_from_mochi_state();
    test_idempotent_zero_writes();
    test_disallow_clears_enable_first();
    test_limits_change_under_running_charger();
    test_failures_leave_charger_off();
    test_read_and_line();
    printf("axp2101_cfg: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
