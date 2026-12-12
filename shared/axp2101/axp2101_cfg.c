/* axp2101_cfg.c: see axp2101_cfg.h for the rules and the datasheet source. Pure C99, no platform calls. */
#include "axp2101_cfg.h"

#include <stdio.h>
#include <string.h>

#define AXP_CV_4V2       0x03u
#define AXP_ITERM_EN     0x10u
#define AXP_TIMERS_EN    0x44u /* 67H[6] charge-done timer, 67H[2] pre-charge timer */
#define AXP_VBAT_ADC     0x01u
#define AXP_DET_EN       0x01u
#define AXP_TS_ULTRON    0x12u /* 50H as read on Ultron (11-07 and 11-30, charging fine): [4]=1 TS ignored by the charger, [3:2]=00, [1:0]=10 */

/* Codes, not mA: ICC is derived from capacity / 2 by axp_icc_code_at_most (never rounded up), pinned by the tests. */
static const axp_cell_cfg_t k_cells[] = {
    {200u, 0u, 1u, 1u, "ehao302530"}, /* Mochi: <= 100 mA -> 100 mA; pre 25 mA; term 25 mA */
    {500u, 0u, 2u, 1u, "xw702530"},   /* orb: <= 250 mA -> 200 mA; pre 50 mA; term 25 mA */
};

int axp_icc_code_ma(uint8_t code)
{
    if (code <= 8u) return 25 * (int)code;
    if (code <= 0x15u) return 200 + 100 * ((int)code - 8);
    return -1;
}

uint8_t axp_icc_code_at_most(int limit_ma)
{
    uint8_t best = 0u;
    for (uint8_t c = 0u; c <= 0x15u; c++) {
        const int ma = axp_icc_code_ma(c);
        if (ma >= 0 && ma <= limit_ma) best = c;
    }
    return best;
}

const axp_cell_cfg_t *axp_cell_cfg(axp_cell_t cell)
{
    static axp_cell_cfg_t resolved[2];
    size_t i;
    if (cell == AXP_CELL_EHAO_302530_200) i = 0u;
    else if (cell == AXP_CELL_XW_702530_500) i = 1u;
    else return NULL;
    resolved[i] = k_cells[i];
    resolved[i].icc_code = axp_icc_code_at_most((int)(k_cells[i].capacity_mah / 2u));
    return &resolved[i];
}

bool axp_charge_allowed(axp_chg_mode_t mode, bool clock_known, int local_min)
{
    if (mode == AXP_CHG_ON) return true;
    if (mode != AXP_CHG_AUTO) return false;
    return clock_known && local_min >= 7 * 60 && local_min < 21 * 60;
}

const char *axp_chg_state_name(uint8_t s)
{
    static const char *const n[] = {"trickle", "pre", "cc", "cv", "done", "idle"};
    return s < 6u ? n[s] : "?";
}

static int rd(const axp_io_t *io, uint8_t reg, uint8_t *v) { return io->rd(io->ctx, reg, v) == 0 ? AXP_OK : AXP_E_IO; }

/* write, then read back the bits we own (mask); counts writes */
static int wr_verify(const axp_io_t *io, uint8_t reg, uint8_t val, uint8_t mask, uint8_t *writes)
{
    uint8_t back = 0u;
    (*writes)++;
    if (io->wr(io->ctx, reg, val) != 0) return AXP_E_IO;
    if (io->rd(io->ctx, reg, &back) != 0) return AXP_E_IO;
    return ((back ^ val) & mask) == 0u ? AXP_OK : AXP_E_VERIFY;
}

int axp2101_cfg_read(const axp_io_t *io, axp_report_t *out)
{
    if (io == NULL || io->rd == NULL || out == NULL) return AXP_E_ARG;
    const uint8_t regs[] = {AXP_REG_STATUS1, AXP_REG_STATUS2, AXP_REG_CHG_CTRL, AXP_REG_PWRON, AXP_REG_PWROFF,
                            AXP_REG_ADC_EN, AXP_REG_IRQ0, AXP_REG_TS_CTRL, AXP_REG_IPRECHG, AXP_REG_ICC, AXP_REG_ITERM,
                            AXP_REG_CV, AXP_REG_TIMER, AXP_REG_BAT_DET, AXP_REG_PCT};
    uint8_t *dst[] = {&out->r00, &out->r01, &out->r18, &out->r20, &out->r21, &out->r30, &out->r48, &out->r50,
                      &out->r61, &out->r62, &out->r63, &out->r64, &out->r67, &out->r68, &out->pct};
    memset(out, 0, sizeof *out); /* a plain read reports no apply: allowed 0, err 0, w 0 */
    for (size_t i = 0u; i < sizeof regs; i++)
        if (rd(io, regs[i], dst[i]) != AXP_OK) return AXP_E_IO;
    uint8_t h = 0u, l = 0u; /* high 6 bits first, then low (6.10) */
    if (rd(io, AXP_REG_VBAT_H, &h) != AXP_OK || rd(io, AXP_REG_VBAT_L, &l) != AXP_OK) return AXP_E_IO;
    out->vbat_mv = (uint16_t)(((uint16_t)(h & 0x3Fu) << 8) | l);
    out->present = (out->r00 & 0x08u) != 0u;
    out->vbus_good = (out->r00 & 0x20u) != 0u;
    out->thermal_reg = (out->r00 & 0x02u) != 0u;
    out->charger_en = (out->r18 & AXP_CHG_BIT) != 0u;
    out->ts_fault = (out->r48 & 0x0Cu) != 0u;
    out->chg_state = (uint8_t)(out->r01 & 0x07u);
    out->direction = (uint8_t)((out->r01 >> 5) & 0x03u);
    out->read_ok = true;
    return AXP_OK;
}

/* best effort: the charger off. Returns AXP_OK only when 18H[1] reads back clear. */
static int charger_off(const axp_io_t *io, uint8_t *writes)
{
    uint8_t v = 0u;
    if (rd(io, AXP_REG_CHG_CTRL, &v) != AXP_OK) {
        (*writes)++;
        (void)io->wr(io->ctx, AXP_REG_CHG_CTRL, AXP_GAUGE_BIT); /* blind: gauge on, charger off */
        return AXP_E_IO;
    }
    if ((v & AXP_CHG_BIT) == 0u) return AXP_OK;
    return wr_verify(io, AXP_REG_CHG_CTRL, (uint8_t)(v & (uint8_t)~AXP_CHG_BIT), AXP_CHG_BIT, writes);
}

typedef struct { uint8_t reg, mask, want; } axp_field_t;

int axp2101_cfg_apply(const axp_io_t *io, axp_cell_t cell, bool allow, axp_report_t *out)
{
    axp_report_t tmp;
    axp_report_t *r = out != NULL ? out : &tmp;
    memset(r, 0, sizeof *r);
    if (io == NULL || io->rd == NULL || io->wr == NULL) { r->err = AXP_E_ARG; return AXP_E_ARG; }
    uint8_t writes = 0u;
    int err = AXP_OK;
    const axp_cell_cfg_t *c = axp_cell_cfg(cell);
    if (c == NULL) { /* unknown cell: refuse, and make sure nothing charges it */
        (void)charger_off(io, &writes);
        err = AXP_E_CELL;
        goto done;
    }

    /* the fields we own: always-on readout first, then the charge limits */
    const axp_field_t f[] = {
        {AXP_REG_BAT_DET, AXP_DET_EN, AXP_DET_EN},
        {AXP_REG_ADC_EN, AXP_VBAT_ADC, AXP_VBAT_ADC},
        {AXP_REG_CHG_CTRL, AXP_GAUGE_BIT, AXP_GAUGE_BIT},
        {AXP_REG_IPRECHG, 0x0Fu, c->iprechg_code},
        {AXP_REG_ICC, 0x1Fu, c->icc_code},
        {AXP_REG_ITERM, 0x1Fu, (uint8_t)(AXP_ITERM_EN | c->iterm_code)},
        {AXP_REG_CV, 0x07u, AXP_CV_4V2},
        {AXP_REG_TIMER, AXP_TIMERS_EN, AXP_TIMERS_EN},
        /* 11-30: Ultron's proven, charging config reads 50H = 0x12 (TS is a
         * fixed input that does not gate the charger, TS current source off, 50 uA). No NTC on these cells; the remaining
         * protection is the PMU's die thermal regulation, both safety timers, <= 0.5C and the daytime-only window. */
        {AXP_REG_TS_CTRL, 0x1Fu, AXP_TS_ULTRON},
    };
    const size_t n = sizeof f / sizeof f[0];
    uint8_t cur[sizeof f / sizeof f[0]];
    bool limits_ok = true;
    for (size_t i = 0u; i < n; i++) {
        if ((err = rd(io, f[i].reg, &cur[i])) != AXP_OK) goto fail;
        if (i >= 3u && ((cur[i] ^ f[i].want) & f[i].mask) != 0u) limits_ok = false;
    }
    uint8_t ctrl = 0u;
    if ((err = rd(io, AXP_REG_CHG_CTRL, &ctrl)) != AXP_OK) goto fail;

    /* the enable is cleared FIRST when charging must stop, or when limits must change under a running charger */
    if ((ctrl & AXP_CHG_BIT) != 0u && (!allow || !limits_ok)) {
        if ((err = charger_off(io, &writes)) != AXP_OK) goto fail;
        ctrl = (uint8_t)(ctrl & (uint8_t)~AXP_CHG_BIT);
    }
    for (size_t i = 0u; i < n; i++) {
        uint8_t now = cur[i];
        if (f[i].reg == AXP_REG_CHG_CTRL) now = ctrl; /* 18H may just have changed */
        if (((now ^ f[i].want) & f[i].mask) == 0u) continue;
        const uint8_t v = (uint8_t)((now & (uint8_t)~f[i].mask) | f[i].want);
        if ((err = wr_verify(io, f[i].reg, v, f[i].mask, &writes)) != AXP_OK) goto fail;
        if (f[i].reg == AXP_REG_CHG_CTRL) ctrl = v;
    }
    /* the enable LAST, only when every limit reads back right (each write above was verified) */
    if (allow && (ctrl & AXP_CHG_BIT) == 0u) {
        if ((err = wr_verify(io, AXP_REG_CHG_CTRL, (uint8_t)(ctrl | AXP_CHG_BIT), AXP_CHG_BIT | AXP_GAUGE_BIT, &writes)) != AXP_OK)
            goto fail;
    }
    goto done;

fail: /* falls through: done switches the charger off for every I/O or verify error */
done:
    if (axp2101_cfg_read(io, r) != AXP_OK && err == AXP_OK) err = AXP_E_IO;
    /* a final cross-check: what the chip says now must match what was asked */
    if (err == AXP_OK && r->read_ok && r->charger_en != allow) err = AXP_E_VERIFY;
    if (err == AXP_E_VERIFY || err == AXP_E_IO) (void)charger_off(io, &writes);
    r->allowed = allow && c != NULL;
    r->err = err;
    r->writes = writes;
    r->icc_ma = c != NULL ? (uint16_t)axp_icc_code_ma(c->icc_code) : 0u;
    return err;
}

int axp2101_cfg_line(const axp_report_t *r, char *buf, size_t n)
{
    if (r == NULL || buf == NULL || n == 0u) return 0;
    const int k = snprintf(buf, n,
        "AXP err=%d w=%u allow=%d en=%d bat=%d vbus=%d vbat=%u st=%s dir=%u pct=%u icc=%u ts_flt=%d therm=%d "
        "r00=%02x r01=%02x r18=%02x r20=%02x r21=%02x r30=%02x r48=%02x r50=%02x r61=%02x r62=%02x r63=%02x "
        "r64=%02x r67=%02x r68=%02x",
        r->err, (unsigned)r->writes, (int)r->allowed, (int)r->charger_en, (int)r->present, (int)r->vbus_good,
        (unsigned)r->vbat_mv, axp_chg_state_name(r->chg_state), (unsigned)r->direction, (unsigned)r->pct,
        (unsigned)r->icc_ma, (int)r->ts_fault, (int)r->thermal_reg, r->r00, r->r01, r->r18, r->r20, r->r21, r->r30,
        r->r48, r->r50, r->r61, r->r62, r->r63, r->r64, r->r67, r->r68);
    if (k < 0) { buf[0] = '\0'; return 0; }
    return k >= (int)n ? (int)n - 1 : k;
}
