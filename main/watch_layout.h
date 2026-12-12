#pragma once

/* Pure code for 0.5.1's orientation: the saved setting, how a point turns with the screen, the "Turn screen"
 * chooser, and where everything sits on each screen, upright (410 x 502) and sideways (502 x 410, from Astra's
 * mockups l1..l5 and g1). No ESP-IDF or LVGL headers: this file also builds on the host (tests/test_glance.c). */

#include <stdbool.h>
#include <stdint.h>

#include "watch_cards.h"

#define WL_PHYS_W 410 /* the panel itself */
#define WL_PHYS_H 502

/* The same numbers as LVGL's lv_display_rotation_t (main.c checks that at build time) and as the value in NVS.
 * Named for where the TOP of the picture points on the watch as she wears it today. */
typedef enum {
    WL_ROT_UP = 0,    /* as today */
    WL_ROT_LEFT = 1,  /* LV_DISPLAY_ROTATION_90: the top of the picture at the panel's left edge */
    WL_ROT_DOWN = 2,  /* 180 */
    WL_ROT_RIGHT = 3, /* 270: the top of the picture at the panel's right edge */
    WL_ROT_COUNT
} wl_rot_t;

/* The value kept in NVS -> the orientation. Anything that is not 0..3 (also "never saved") is WL_ROT_UP. */
wl_rot_t wl_rot_from_saved(int saved);
bool wl_landscape(wl_rot_t rot);
void wl_screen_size(wl_rot_t rot, int *w, int *h);
const char *wl_rot_name(wl_rot_t rot); /* "Up", "Left", "Down", "Right" */

/* A touch: the panel's own point -> the point on the turned picture. LVGL 9.5's lv_display_rotate_point, to the
 * letter (lv_indev.c calls it for every pointer read, so touch follows the rotation by itself). */
void wl_to_logical(wl_rot_t rot, int px, int py, int *x, int *y);
/* Drawing: a point of the turned picture -> the panel pixel esp_lvgl_port's flush puts it on (lv_draw_sw_rotate +
 * lvgl_port_rotate_area). The two are each other's inverse: she touches what she sees. */
void wl_to_phys(wl_rot_t rot, int x, int y, int *px, int *py);

/* ---- "Turn screen": four big buttons that stay where they are on the watch itself, whatever the picture's
 * orientation: the top third is Up, the bottom third is Down, the middle is Left | Right. A tap on one makes that
 * edge the top. ---- */
wl_rot_t wl_turn_pick_phys(int px, int py);
/* A tap at (x, y) on the picture as it is turned now. false = off the screen. */
bool wl_turn_pick(wl_rot_t now, int x, int y, wl_rot_t *pick);
/* The middle of a button on the picture as it is turned now (for its label). */
void wl_turn_label_pos(wl_rot_t now, wl_rot_t button, int *cx, int *cy);

/* ---- where things sit. "cx" = the centre, "x" = the left edge, "y" = the top. ---- */
typedef struct {
    int brand_cx, brand_y;
    int core_cx, core_cy;              /* the small sun (150 px), its arc and the listening rings */
    int text_cx;                       /* the time, the date, the battery and the waiting line */
    int time_y, date_y, battery_y, wait_y;
    int cap_cx, cap_title_y, cap_sub_y; /* Listening / Saved / a notice / Done for today */
    int band_top;                      /* the bottom band (Capture | Cards) starts at its rule */
    int band_rule_w;
    int band_split_y, band_split_h;    /* the short upright rule between the two */
    int band_label_y, capture_cx, cards_cx;
} wl_home_t;

typedef struct {
    int sun_cx, sun_cy, sun_scale;     /* the small core at the top (of 256) */
    int word_cy;
    int flip_y;                        /* "Tap to flip" */
    int back_top, back_bottom;         /* the reading and the meaning are centred between these */
    int button_y, again_x, good_x;     /* the two buttons (150 x 68) */
    bool pills;                        /* upright: soft pill buttons. Sideways: the band's rule and two words */
} wl_card_t;

typedef struct {
    int cx, cy;                        /* the big sun's centre */
    int time_y;
} wl_sun_t;

enum { WL_LINE_NEXT = 0, WL_LINE_WX, WL_LINE_ROOM, WL_LINE_NEEDS, WL_LINE_NOTE, WL_LINE_COUNT };

typedef struct {
    int icon_x, text_x, y, text_w, rows;
} wl_line_t;

typedef struct {
    int sun_cx, sun_cy, sun_scale;
    bool text_left;                    /* the time and the date: from text_x (sideways) or centred on it */
    int text_x, time_y, date_y;
    int rule1_x, rule1_y, rule1_w;
    int rule2_x, rule2_y, rule2_w;
    int split_x, split_y, split_h;     /* the upright rule between the columns (h = 0: none) */
    int stale_x, stale_y;              /* the small dot */
    wl_line_t line[WL_LINE_COUNT];
} wl_glance_t;

const wl_home_t *wl_home(bool landscape);
const wl_card_t *wl_card(bool landscape);
const wl_sun_t *wl_sun(bool landscape);
const wl_glance_t *wl_glance(bool landscape);

/* ---- the touch zones of every screen, both ways (w x h = the picture as it is turned) ---- */
#define WL_CORE_SIZE 150
/* Home: the core's whole square (a tap opens the big sun). */
bool wl_home_core_zone(bool landscape, int x, int y, int w, int h);
/* 0.6.3: no longer a touch target (Cards open from the row only); kept for its tests and its geometry.
 * Home: the Cards button, the right half of the bottom band. */
bool wl_home_cards_zone(bool landscape, int x, int y, int w, int h);
/* 0.6.0: no longer a touch target ("Turn screen" lives in Settings); kept for its tests and its geometry.
 * Home: the battery arc's corner (0.5.1: a tap opened "Turn screen"). Upright: right of the core, from the top down to the
 * core's foot. Sideways: the left half above the core. Never over the core, the time or the band. */
bool wl_home_turn_zone(bool landscape, int x, int y, int w, int h);
/* A card. Upright: exactly watch_cards.c's zones (top 15% home; the back's bottom 30% Again | Good). Sideways: the
 * top 25% goes home; the front flips anywhere else; the back's bottom 30% is Again (left half) | Good (right). */
wc_tap_t wl_tap_card(bool landscape, bool back, int x, int y, int w, int h);
