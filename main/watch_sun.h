#pragma once

/* Pure code for the big sun view (0.5.0): which taps turn the page, the faces she taps through, the sun's slow
 * motion (turn, breath, burn-in drift), the night colours, and when its one timer may run.
 * No ESP-IDF or LVGL headers: this file also builds on the host (tests/test_sun.c). */

#include <stdbool.h>
#include <stdint.h>

#define WS_SUN_SIZE 360         /* sun-360.png */
#define WS_TURN_MS 360000u      /* one full turn: one degree per second */
#define WS_BREATH_MS 8000u      /* 100% -> 104% -> 100% */
#define WS_SCALE_MIN 256        /* LVGL's scale: 256 = 100% */
#define WS_SCALE_MAX 266        /* 104% */
#define WS_DRIFT_PX 6           /* the burn-in drift: the whole view moves within +-6 px */
#define WS_DRIFT_X_MS 240000u   /* 4 minutes across and back, */
#define WS_DRIFT_Y_MS 336000u   /* 5.6 minutes up and down: the path repeats every 28 minutes */
#define WS_FRAME_MS 120u        /* about 8 frames a second */
#define WS_FRAME_MAX_MS 900u     /* a frame that took 600 ms or more to draw */
#define WS_TAP_MAX_MS 300u      /* a touch shorter than this is a tap (longer is home's hold-to-talk) */

#define WS_COLOR_TIME 0xE8A060u       /* the small time under the sun: warm amber */
#define WS_COLOR_TIME_NIGHT 0xC8643Cu /* night */
#define WS_COLOR_EMBER 0x7A2A08u      /* night: the sun is tinted toward this, */
#define WS_NIGHT_TINT 120             /* this far (of 255), */
#define WS_NIGHT_OPA 77               /* and shown at about 30% */

/* ---- the faces: a tap turns to the next one ----
 * home -> sun -> glance -> crew moons -> day arc -> home (0.5.1: the Calm glance; 0.5.2: the crew and the day). */
typedef enum { WS_FACE_HOME = 0, WS_FACE_SUN, WS_FACE_GLANCE, WS_FACE_CREW, WS_FACE_DAY, WS_FACE_COUNT } ws_face_t;
ws_face_t ws_face_next(ws_face_t face);

/* The core: the small sun on the home face, its whole square (size x size round cx, cy). */
bool ws_core_zone(int x, int y, int w, int h, int cx, int cy, int size);
/* Does a tap at (x, y) turn the page? Home: only on the core. Every other face: anywhere on the screen (on the crew
 * face main.c first asks watch_faces.c whether the tap is on a moon). */
bool ws_tap_turns(ws_face_t face, int x, int y, int w, int h, int cx, int cy, int size);
/* A touch that lasted held_ms: a tap, or a hold? */
bool ws_is_tap(uint32_t held_ms);
/* May a screen hold on this face record? Home: yes. Every other face: no, taps only (BOOT records everywhere). */
bool ws_hold_records(ws_face_t face);

/* ---- alive, gently (all from the clock in ms, so a pause leaves no jump to catch up) ---- */
int ws_sin1000(int deg);                         /* 1000 * sin, any angle in degrees, exact at the quarters */
int ws_turn_angle(uint32_t ms);                  /* 0..3599, LVGL's tenths of a degree */
int ws_breath_scale(uint32_t ms);                /* WS_SCALE_MIN..WS_SCALE_MAX */
void ws_drift(uint32_t ms, int *dx, int *dy);    /* each within +-WS_DRIFT_PX */

/* The view's one timer runs only while the sun is the view on screen and the screen is lit (battery). */
bool ws_anim_runs(bool sun_view, bool screen_off);
/* The wait before the next frame, from how long the last one took to draw: never less than WS_FRAME_MS, and never
 * so little that drawing takes more than two thirds of the time (capture, the radio and the buttons need the rest). */
uint32_t ws_frame_period(uint32_t render_ms);

/* ---- night ----
 * LVGL 9.5's RGB565 recolor, bit for bit (lv_draw_sw_img.c recolor()): px tinted toward rgb (0xRRGGBB) by mix/255. */
uint16_t ws_recolor565(uint16_t px, uint32_t rgb, uint8_t mix);
/* RGB565 as 8 bits per channel. */
void ws_rgb565_to_888(uint16_t px, int *r, int *g, int *b);
/* Red >= green >= blue: an ember, never teal. */
bool ws_is_warm565(uint16_t px);
