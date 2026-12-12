/*
 * axp2101_cfg: the one shared AXP2101 battery setup for Mochi and the JARVIS orb (11-30).
 *
 * Pure C99. All register I/O goes through the caller's read/write callbacks, so the whole module host-tests.
 * Source of every register fact: X-Powers "AXP2101 Single Cell NVDC PMU with E-gauge" datasheet V1.0
 * (files.waveshare.com/wiki/common/X-power-AXP2101_SWcharge_V1.0.pdf, sha256 e3754322...a795), sections 6.7, 6.10, 6.13.
 *
 * Rules (JARVIS + MOCHI review, 11-30):
 *   - Battery detection (68H[0]) and the VBAT ADC (30H[0]) and the gauge (18H[3]) are ON at all times.
 *   - The charger (18H[1]) is enabled only when allowed: mode ON, or mode AUTO with a known wall clock between 07:00 and
 *     21:00 local. Unknown clock = no charge. OFF = no charge.
 *   - Charge current is the largest datasheet step at or under 0.5C of the known cell, never rounded up. Only the two known
 *     cells are accepted; anything else is refused and the charger is switched off.
 *   - CV 4.2 V, termination enabled, both safety timers enabled. 50H = 0x12 as on Ultron (TS does not gate the charger: no
 *     NTC on these cells; JARVIS 11-30 on Ultron's proven bytes).
 *   - Every write is read back. The enable bit is set LAST and only when every limit reads back right; if limits must change
 *     while charging, the enable is cleared FIRST. Any I/O or read-back failure = the charger is switched off and an error
 *     is returned.
 *   - Idempotent: a chip that already matches sees zero writes (no charge-cycle restart from the once-a-minute apply).
 */
#ifndef AXP2101_CFG_H
#define AXP2101_CFG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AXP2101_ADDR 0x34u /* 7-bit I2C address; chip id reg 03H = 0x4A */

/* registers used (datasheet 6.13.2) */
#define AXP_REG_STATUS1  0x00u /* [5] VBUS good, [3] battery present, [1] thermal regulation */
#define AXP_REG_STATUS2  0x01u /* [6:5] current direction, [2:0] charging status */
#define AXP_REG_PWRON    0x20u /* power-on source (read only) */
#define AXP_REG_PWROFF   0x21u /* power-off source (read only) */
#define AXP_REG_CHG_CTRL 0x18u /* [3] gauge, [2] button cell charge, [1] cell charge enable, [0] watchdog */
#define AXP_REG_ADC_EN   0x30u /* [1] TS ADC, [0] VBAT ADC */
#define AXP_REG_VBAT_H   0x34u /* [5:0] vbat[13:8]; [7:6] debug, never written */
#define AXP_REG_VBAT_L   0x35u
#define AXP_REG_IRQ0     0x48u /* [3] battery over temp in charge, [2] under temp in charge (read only here) */
#define AXP_REG_TS_CTRL  0x50u /* [4] 1 = TS does not gate the charger; set to Ultron's proven 0x12 */
#define AXP_REG_IPRECHG  0x61u /* [3:0] 25 mA x N, N <= 8 */
#define AXP_REG_ICC      0x62u /* [4:0] 25 mA x N (N <= 8), 200 + 100 x (N - 8) mA (N > 8) */
#define AXP_REG_ITERM    0x63u /* [4] termination enable, [3:0] 25 mA x N */
#define AXP_REG_CV       0x64u /* [2:0] 3 = 4.2 V */
#define AXP_REG_TIMER    0x67u /* [6] charge-done safety timer enable, [2] pre-charge safety timer enable */
#define AXP_REG_BAT_DET  0x68u /* [0] battery detection enable */
#define AXP_REG_PCT      0xA4u /* gauge percentage */

#define AXP_CHG_BIT      0x02u
#define AXP_GAUGE_BIT    0x08u

typedef int (*axp_rd_fn)(void *ctx, uint8_t reg, uint8_t *val); /* 0 = ok */
typedef int (*axp_wr_fn)(void *ctx, uint8_t reg, uint8_t val);  /* 0 = ok */
typedef struct { axp_rd_fn rd; axp_wr_fn wr; void *ctx; } axp_io_t;

typedef enum {
    AXP_CELL_EHAO_302530_200 = 1, /* Mochi: EHAO 302530, 200 mAh */
    AXP_CELL_XW_702530_500   = 2  /* orb: XW 702530, 500 mAh */
} axp_cell_t;

typedef enum { AXP_CHG_AUTO = 0, AXP_CHG_ON = 1, AXP_CHG_OFF = 2 } axp_chg_mode_t; /* AUTO at every boot, never saved */

typedef struct {
    uint16_t capacity_mah;
    uint8_t icc_code, iprechg_code, iterm_code; /* register codes, not mA */
    const char *name;
} axp_cell_cfg_t;

enum {
    AXP_OK = 0,
    AXP_E_CELL = -1,     /* unknown cell: refused, charger switched off */
    AXP_E_IO = -2,       /* a read or write failed */
    AXP_E_VERIFY = -3,   /* a read-back did not match */
    AXP_E_ARG = -4
};

typedef struct {
    /* raw registers (valid when read_ok) */
    uint8_t r00, r01, r18, r20, r21, r30, r48, r50, r61, r62, r63, r64, r67, r68, pct;
    uint16_t vbat_mv;      /* 1 mV per LSB (6.10); meaningful only while present */
    bool read_ok;
    bool present, vbus_good, charger_en, ts_fault, thermal_reg;
    uint8_t chg_state;     /* 01H[2:0]: 0 trickle 1 pre 2 cc 3 cv 4 done 5 not charging */
    uint8_t direction;     /* 01H[6:5]: 0 standby 1 charge 2 discharge */
    /* the last apply */
    bool allowed;
    int err;
    uint8_t writes;
    uint16_t icc_ma;
} axp_report_t;

/* The known cells only; NULL for anything else. */
const axp_cell_cfg_t *axp_cell_cfg(axp_cell_t cell);
/* Datasheet code -> mA (62H); -1 for a reserved code. */
int axp_icc_code_ma(uint8_t code);
/* Largest 62H code whose current is <= limit_ma (0 if none). */
uint8_t axp_icc_code_at_most(int limit_ma);
/* AUTO: clock known and 07:00 <= local < 21:00 (local_min = minutes since local midnight, 0..1439). */
bool axp_charge_allowed(axp_chg_mode_t mode, bool clock_known, int local_min);
/* Reads the status registers into out (no writes). */
int axp2101_cfg_read(const axp_io_t *io, axp_report_t *out);
/* Applies the setup (see the rules above). out may be NULL. Returns AXP_OK or a negative AXP_E_*. */
int axp2101_cfg_apply(const axp_io_t *io, axp_cell_t cell, bool allow, axp_report_t *out);
/* One line for DIAG/logs: counts and raw registers only. Returns the length written (truncated to n - 1). */
int axp2101_cfg_line(const axp_report_t *r, char *buf, size_t n);
/* "trickle", "pre", "cc", "cv", "done", "idle", "?" */
const char *axp_chg_state_name(uint8_t s);

#ifdef __cplusplus
}
#endif
#endif
