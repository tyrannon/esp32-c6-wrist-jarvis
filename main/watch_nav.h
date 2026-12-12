#pragma once

/* Pure code for 0.6.0's navigation: what a touch is (a tap, a hold or a swipe), the row of round buttons that slides
 * up on home, the panel that grows out of a button, BOOT's "back", Settings and the latched capture.
 * No ESP-IDF or LVGL headers: this file also builds on the host (tests/test_nav.c). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 0.6.7 (design decision 12-10: no animation, no extra faces or cards, the basics working first):
 * parks home's animation, the extra faces (SUN/GLANCE/CREW/DAY), and deck cards from home; keeps protocol handlers,
 * BOOT capture, storage, Wi-Fi sync, and Settings intact. */
#define WATCH_BASICS 1

/* ---- a touch ---- */
#define WN_MOVE_PX 25      /* a finger that goes further than this before WN_HOLD_MS is swiping: never a capture */
#define WN_HOLD_MS 300u    /* a finger that stayed within WN_MOVE_PX this long is a hold (hold-to-talk on home) */
#define WN_SWIPE_PX 60     /* a swipe travels at least this far, mostly along one axis, */
#define WN_SWIPE_MS 600u   /* within this long */
#define WN_SWIPE_FROM 40   /* a swipe up starts in the lower 60% of the screen (below this % of its height) */

typedef enum { WN_G_NONE = 0, WN_G_TAP, WN_G_HOLD, WN_G_UP, WN_G_DOWN, WN_G_LEFT, WN_G_RIGHT } wn_gesture_t;

typedef struct {
    int x0, y0;         /* where the finger landed */
    int x, y;           /* where it is now */
    uint32_t t0;
    bool moved;         /* it went further than WN_MOVE_PX before WN_HOLD_MS: a swipe, never a capture */
    bool held;          /* it stayed within WN_MOVE_PX until WN_HOLD_MS: a hold (moving later changes nothing) */
    bool far;           /* it was further than WN_MOVE_PX away at some moment (a button's tap never is) */
    wn_gesture_t swipe; /* the swipe it became (WN_G_UP..WN_G_RIGHT), once */
} wn_touch_t;

void wn_touch_begin(wn_touch_t *t, int x, int y, uint32_t now);
/* The finger is at (x, y) at "now" (w x h = the picture as it is turned). Returns the swipe at the moment it is
 * recognised, once per touch; WN_G_NONE every other time. */
wn_gesture_t wn_touch_move(wn_touch_t *t, int x, int y, uint32_t now, int w, int h);
/* May this touch still become (or stay) a hold-to-talk? false from the moment it is a swipe. */
bool wn_touch_may_hold(const wn_touch_t *t);
/* The finger lifted: WN_G_TAP (still, shorter than WN_HOLD_MS), WN_G_HOLD (still until WN_HOLD_MS), the swipe it
 * became, or WN_G_NONE (it wandered without becoming anything). */
wn_gesture_t wn_touch_end(const wn_touch_t *t, uint32_t now);
/* On a button, a card or Settings a touch is a tap whatever its length: lifted without ever going far. */
bool wn_touch_is_press(const wn_touch_t *t);

/* ---- the screens, and BOOT's one short press = back ---- */
typedef enum {
    WN_SCR_HOME = 0, WN_SCR_SUN, WN_SCR_GLANCE, WN_SCR_CREW, WN_SCR_DAY, WN_SCR_CARDS, WN_SCR_SETTINGS, WN_SCR_TURN,
    WN_SCR_ABOUT, WN_SCR_COUNT
} wn_screen_t;

#define WN_BOOT_SHORT_MS 600u /* a BOOT press shorter than a clip can be */

typedef enum { WN_BOOT_NONE = 0, WN_BOOT_WAKE, WN_BOOT_BACK } wn_boot_t;
/* BOOT was let go after held_ms. A press that began on a dark screen only wakes it; one that stopped a latched
 * capture did its work already; a long one was a recording. */
wn_boot_t wn_boot_release(uint32_t held_ms, bool was_dark, bool stopped_latch);

/* BOOT is down and this press may still turn out to be "back": the Listening picture waits (the recording itself
 * began at once), so a back press never flashes it. A press from a dark screen is a capture from its first moment. */
bool wn_boot_may_be_back(bool down, uint32_t held_ms, bool was_dark, bool stopped_latch);

typedef enum { WN_BACK_NONE = 0, WN_BACK_ROW, WN_BACK_HOME } wn_back_t;
/* Back: the row up -> the row hides; an opened screen -> home; home -> nothing. */
wn_back_t wn_back(wn_screen_t scr, bool row_up);
/* Swipes that step back one level on Settings, About and the Turn chooser: right or down only. */
bool wn_back_swipe(wn_gesture_t g);

/* 0.6.3: a screen touch never records (BOOT is the record button); always false. */
bool wn_hold_records(wn_screen_t scr, bool on_row, bool on_cards_button);

/* ---- the row: two pages of three round buttons over the bottom third of home ---- */
#define WN_ROW_PAGES 2
#define WN_ROW_BTNS 3
#define WN_BTN_SIZE 84
#define WN_ROW_IDLE_MS 6000u /* the row hides after this long with no touch */
#define WN_ROW_SLIDE_MS 180u

typedef enum {
    WN_ITEM_DAY = 0, WN_ITEM_CARDS, WN_ITEM_GLANCE, /* page 1 */
    WN_ITEM_SUN, WN_ITEM_CREW, WN_ITEM_SETTINGS,    /* page 2 */
    WN_ITEM_COUNT
} wn_item_t;

typedef struct {
    int x, y, w, h, r;
} wn_rect_t;

wn_item_t wn_row_item(int page, int index);
/* 0.6.7: with WATCH_BASICS only Settings is shown, pinned to its page (no dead buttons, no page swipes).
 * 0.7.0: the Calm glance (static lines, no animation) comes back beside it (the 12-04 Glance design). */
bool wn_item_shown(bool basics, wn_item_t item);
/* The item on a row button: wn_row_item(page, index), except with basics, where the one row is
 * [Glance, empty, Settings] whatever the page (Settings keeps its place on the right). */
wn_item_t wn_row_slot(bool basics, int page, int index);
/* The reverse: the button index that holds item (on its page), or -1 for none (WN_ITEM_COUNT, a parked item). */
int wn_row_slot_of(bool basics, wn_item_t item);
int wn_row_start_page(bool basics);
/* The screen a button opens. */
wn_screen_t wn_item_screen(wn_item_t item);

typedef enum { WN_ROW_KEEP = 0, WN_ROW_SHOW, WN_ROW_HIDE, WN_ROW_PAGE } wn_row_act_t;
/* What a gesture on home does to the row. on_row = the touch landed on the row's part of the screen. */
wn_row_act_t wn_row_gesture(bool row_up, bool on_row, wn_gesture_t g);
/* The other page: a swipe left goes on, a swipe right goes back, round and round. */
int wn_row_page_after(int page, wn_gesture_t g);
bool wn_row_idle_hides(uint32_t idle_ms, bool touching);

int wn_row_top(bool landscape);                 /* the row's part of the screen starts here, down to the bottom */
bool wn_row_zone(bool landscape, int x, int y, int w, int h);
void wn_row_button(bool landscape, int index, wn_rect_t *out); /* the round button itself */
int wn_row_hit(bool landscape, int x, int y, int w, int h);    /* the button under a tap (generous), or -1 */
void wn_row_dot(bool landscape, int page, int *cx, int *cy);   /* the page dots under the row */
/* How far below its place the row is drawn, permille = 0 (hidden, off the screen) .. 1000 (up). */
int wn_row_slide_dy(bool landscape, int h, int permille);
/* How far home's core, time and date move up while the row is up (n1, n5), by the same permille. */
void wn_home_shift(bool landscape, int permille, int *core_dy, int *time_dy, int *date_dy);

/* ---- the grow: a plain dark panel from the button's place to the whole screen ---- */
#define WN_GROW_MS 200u
#define WN_FADE_MS 120u
#define WN_SHRINK_MS 150u
#define WN_GROW_R 60 /* its corners while it is on the way */
/* permille 0 = the button's own rect, 1000 = the whole screen (w x h, square corners). Every edge moves one way. */
void wn_grow_rect(const wn_rect_t *from, int w, int h, int permille, wn_rect_t *out);
/* Frames in ms -> frames a second (0 when ms is 0). */
unsigned wn_fps(unsigned frames, uint32_t ms);

/* ---- Settings ---- */
/* 0.6.8: "Voice replies" is the third pill (so it is on screen without a scroll upright); the list is now six long
 * and scrolls a little upright (the finger drags it, as it always could). */
enum { WN_SET_TURN = 0, WN_SET_BRIGHT, WN_SET_VOICE, WN_SET_WIFI, WN_SET_NIGHT, WN_SET_ABOUT, WN_SET_COUNT };

typedef struct {
    int title_cy;
    int close_cx;                              /* the close mark's x centre, on the title row */
    int pill_x, pill_w, pill_h, pill_y, pitch; /* the first pill's top, and from one top to the next */
    int icon_dx, text_dx;                      /* from a pill's left edge: the icon's centre, the word's left */
    int chevron_cy;
    int content_h;                             /* all of it, for the scroll */
} wn_settings_geo_t;

const wn_settings_geo_t *wn_settings_geo(bool landscape);
const char *wn_settings_name(int row);
int wn_settings_max_scroll(bool landscape, int h);
int wn_settings_scroll(bool landscape, int h, int scroll); /* kept within 0..max */
/* The pill under a tap at (x, y) with the list scrolled up by scroll px, or -1. */
int wn_settings_hit(bool landscape, int x, int y, int scroll);
/* True when a tap at (x, y), scrolled up by scroll px, lands on the title row's close mark (never on pill 0). */
bool wn_settings_close_hit(bool landscape, int x, int y, int scroll);

#define WN_NVS_BRIGHT "bright" /* NVS (namespace "watch"): the brightness in percent, u8 */
#define WN_NVS_NIGHTF "nightf" /* NVS: the night face, u8 0 = off, anything else (or never saved) = on */
#define WN_NVS_VOICE "voice"   /* 0.6.8 NVS: "Voice replies", u8 1 = On; 0, anything else or never saved = Off */
#define WN_BRIGHT_DEFAULT 60   /* 0.5.2's level */
int wn_bright_from_saved(bool found, int saved); /* 40, 60, 80 or 100; anything else is the default */
int wn_bright_next(int percent);                 /* 40 -> 60 -> 80 -> 100 -> 40 */
bool wn_nightf_from_saved(bool found, int saved);
bool wn_voice_from_saved(bool found, int saved); /* 0.6.8: Off unless it was saved as exactly 1 */
/* Night and brightness only. Keep the raw RTC result for timestamps and power policy. */
typedef struct {
    bool valid, night;
    unsigned misses;
} wn_clock_t;
void wn_clock_step(wn_clock_t *clock, bool valid, bool night);

/* The night face is shown: it is night by the clock, she has not just touched the watch, and the setting is on. */
bool wn_night_face(bool is_night, bool peeking, bool nightf_on);

/* 0.6.7: dark boot ramp — target brightness at boot using the same night rule as set_backlight
 * (wn_night_face(is_night, false, nightf_on) => night_bright; invalid clock => saved_bright capped at 60%;
 * otherwise saved_bright) and step i of n from 0 to target (step 0 = 0, step n = target, monotonic). */
#define WN_BOOT_BRIGHT_INVALID_MAX 60
#define WN_BOOT_RAMP_STEPS 10
#define WN_BOOT_RAMP_STEP_MS 30u
int wn_boot_bright_target(bool rtc_valid, bool is_night, bool nightf_on, int saved_bright, int night_bright);
int wn_ramp_step(int i, int n, int target);
/* 0.6.7: panel brightness percent to apply now (off -> 0, night -> night_bright, dim -> dim_bright,
 * on -> saved_bright capped at WN_BOOT_BRIGHT_INVALID_MAX while rtc_valid is false). */
int wn_backlight_percent(bool off, bool dim, bool rtc_valid, bool night, int saved_bright, int dim_bright,
                         int night_bright);
/* 0.6.7: a hold is a test (discarded on watch) ONLY when a simulated press was injecting at hold start AND
 * the physical BOOT GPIO was never seen pressed (if in doubt, keep the audio). */
bool wn_phys_seen(bool down, bool latched, bool boot_down);
bool wn_hold_is_test(bool sim_injecting_at_start, bool phys_pressed_seen);

#define WN_TEXT_MAX 40
/* "Not paired" / "Paired" / "Paired <bullet> synced 12 min ago" (a sync seen since boot, age_s ago). */
void wn_wifi_text(bool paired, bool synced, uint32_t age_s, char *buf, size_t len);
void wn_storage_text(unsigned long free_bytes, char *buf, size_t len); /* "812 KB free" / "1.4 MB free" */
/* The board has no fuel gauge: this is the cell's voltage read against a plain Li-ion curve, 0..100 in tens, and it
 * says "about". While current flows in, the voltage says nothing about the level: no number then. */
int wn_battery_percent(int vbat_mv);
/* 0.6.7 (design decision 12-06: show the battery voltage, not a percent): two decimals.
 * "3.82 V" / "Charging 4.12 V" / "Battery present" / "No battery". */
void wn_battery_text(bool present, bool adc_on, bool charging, int vbat_mv, char *buf, size_t len);

/* ---- the latched capture (the row's Capture button): a tap starts it; a tap anywhere or BOOT stops and saves ---- */
#define WN_LATCH_MAX_MS 30000u /* never longer than one clip */
typedef struct {
    bool on;
    uint32_t since;
    uint32_t note_seq; /* the capture's refusal counter when it began */
} wn_latch_t;

void wn_latch_start(wn_latch_t *l, uint32_t now, uint32_t note_seq);
bool wn_latch_stop(wn_latch_t *l); /* true = it was on */
/* Every tick: off by itself after WN_LATCH_MAX_MS, or when the capture refused (no storage, no mic). Returns on. */
bool wn_latch_tick(wn_latch_t *l, uint32_t now, uint32_t note_seq);
/* The one "record" the capture is given: BOOT held, a still hold of the screen, or the latch. */
bool wn_capture_want(bool boot, bool touch_hold, bool latched);

/* ---- 0.6.4: the record button (BOOT), read every 20 ms ----
 * Down after WN_BTN_PRESS_READS equal reads (as before: 20..40 ms). Up only after WN_BTN_RELEASE_READS reads in a
 * row say "released": a contact that opens for a moment mid-hold never ends the recording, and every such read is
 * counted in `blips` (it goes to the Mac's log with the hold).
 * >>> TEST HUNK (JARVIS 12-05, "a false RELEASE of the record button"): WN_BTN_RELEASE_READS 4 = about 80 ms. It is
 * NOT a proven cause; set it back to 2 for exactly the 0.6.3 release. Cost: a recording runs ~40 ms past the release. */
#define WN_BTN_PRESS_READS 2
#define WN_BTN_RELEASE_READS 4

typedef struct {
    bool armed;    /* it has been seen released since boot (a button held through boot never records) */
    bool held;     /* the debounced state */
    uint8_t run;   /* reads in a row that disagree with `held` */
    uint8_t blips; /* this hold: "released" reads that were bridged (stays until the next press) */
} wn_btn_t;

/* One read (true = the pin says pressed). Returns the debounced "held". */
bool wn_btn_step(wn_btn_t *b, bool raw_pressed);

/* ---- the PWR side button (AXP2101 POWERON short press = Back) ---- */
#define WN_PWR_SHORT 0x08u  /* bit 3 of 0x41 (enable) and 0x49 (status): POWERON short press */
#define WN_PWR_IRQ_EN1 0x41 /* AXP2101 IRQ enable 1 */
#define WN_PWR_IRQ_ST1 0x49 /* AXP2101 IRQ status 1 (write-1-to-clear) */
#define WN_PWR_POLL_MS 100u

typedef struct {
    bool primed;
    uint32_t taps;
} wn_pwr_t;

/* Called with each read of AXP2101 0x49. Returns true = count this tap (increments p->taps).
 * The first call only primes: a stale latch from powering on is never counted.
 * Caller contract: whenever (irq_status1 & WN_PWR_SHORT) is set, write WN_PWR_SHORT back to 0x49 to clear the
 * latch, including on the priming call. */
bool wn_pwr_status(wn_pwr_t *p, uint8_t irq_status1);
