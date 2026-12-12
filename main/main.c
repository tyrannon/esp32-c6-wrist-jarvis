#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "lvgl.h"
#include "lvgl_private.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"

#include "ask.h"
#include "axp2101_cfg.h"
#include "capture.h"
#include "card_image.h"
#include "console.h"
#include "deck.h"
#include "link.h"
#include "nav_ui.h"
#include "pmu_read.h"
#include "rtc_pcf85063.h"
#include "store.h"
#include "watch_cards.h"
#include "watch_ask.h"
#include "watch_clip.h"
#include "watch_decode.h"
#include "watch_faces.h"
#include "watch_glance.h"
#include "watch_layout.h"
#include "watch_nav.h"
#include "watch_net.h"
#include "watch_proto.h"
#include "watch_sound.h"
#include "watch_sun.h"
#include "watch_version.h"
#include "wifi_setup.h"

LV_IMAGE_DECLARE(sun_img);
LV_IMAGE_DECLARE(bigsun_img); /* 0.5.0: 360 x 360, const, drawn straight from flash (main/bigsun_img.c) */

#define COLOR_TIME 0xFFE9CF
#define COLOR_DATE 0xB8A48C
#define COLOR_QUIET 0x8A7A68
#define COLOR_ARC 0xF5A742
#define COLOR_ARC_DIM 0x3A2A18
#define COLOR_RULE 0x2A2118
#define COLOR_CHECK_FG 0x2A1A08
#define COLOR_NIGHT 0xC8643C   /* night: the time and every word in a soft amber */
#define COLOR_EMBER 0x7A2A08   /* night: the core is tinted toward this and dimmed, like embers */
#define COLOR_WORD 0xF6E7D0    /* the card's word and reading */
#define COLOR_MEANING 0xE8D7C0 /* the card's meaning, softer */
#define COLOR_AGAIN_BG 0x1A130D
#define COLOR_AGAIN_EDGE 0x6A5038
#define COLOR_GOOD_BG 0xFFC98A

#define COLOR_STALE 0x5E5246       /* 0.5.1: the glance's lines when they are older than 3 h */
#define COLOR_NIGHT_STALE 0x6E3A22 /* and the same at night */
#define COLOR_MOON_NIGHT 0x9A4A2A     /* 0.5.2, night: a working moon is an ember, */
#define COLOR_MOON_DIM_NIGHT 0x3A2018 /* a resting one nearly out */

/* 0.5.1: where things sit comes from watch_layout.c (upright and sideways); these are sizes only. */
_Static_assert((int)LV_DISPLAY_ROTATION_90 == (int)WL_ROT_LEFT && (int)LV_DISPLAY_ROTATION_180 == (int)WL_ROT_DOWN &&
               (int)LV_DISPLAY_ROTATION_270 == (int)WL_ROT_RIGHT, "watch_layout.h's orientations are LVGL's");
_Static_assert(BSP_LCD_H_RES == WL_PHYS_W && BSP_LCD_V_RES == WL_PHYS_H, "watch_layout.h's panel is this panel");
#define SUN_SIZE WL_CORE_SIZE
#define ARC_SIZE 184
#define VIEW_PERIOD_MS 50
#define SUN_TURN_MS 40000
#define SUN_BREATH_MS 4000
#define SUN_BREATH_SCALE 8 /* of 256: about 97%..103% */
#define SUN_SAVED_GLOW_MS 1400
#define SUN_SAVED_GLOW_SCALE 84 /* of 256: the warm bloom, the core swells by a third when a clip is saved */
#define SUN_NIGHT_OPA 77        /* about 30% */
#define SUN_NIGHT_TINT 120      /* of 255: how far the core is tinted toward COLOR_EMBER at night */

/* Listening: the rings flow INTO the core, faster and brighter with her voice. */
#define RING_COUNT 4
#define RING_IN_R 80   /* a ring ends here (the core's radius is 75) */
#define RING_OUT_R 128 /* and is born here */
#define SUN_STEP_MS 200        /* 0.6.1: the home core's turn/breath steps (it was every 50 ms view tick) */
#define RING_CYCLE 1000        /* one trip, in phase units */
#define RING_STEP_QUIET 12     /* phase units per 50 ms in silence: a trip takes about 4 s */
#define RING_STEP_VOICE 38     /* more at full voice: about 1 s */

#define TICK_MS 20
#define STATUS_PERIOD_MS 1000
#define HEARTBEAT_MS 60000
#define POWER_CHECK_MS 60000
#define DIM_AFTER_MS 15000
#define OFF_AFTER_MS 30000
#define NOTICE_MS 2000
#define BRIGHTNESS_DIM_PERCENT 20
#define BRIGHTNESS_NIGHT_PERCENT 10
#define BOOT_BUTTON_GPIO GPIO_NUM_9
#define LISTEN_QUIET_MS 200 /* after a BOOT press that was "back": its few ms of microphone never show as Listening */

/* The cards. Every touch target is a half or a band of the screen (watch_cards.c and watch_layout.c have the zones). */
#define CARD_BACK_GAP 22
#define CARD_BUTTON_W 150
#define CARD_BUTTON_H 68
#define TAP_GUARD_MS 250     /* after a flip or a grade: a bouncing touch is not a second tap */
#define HEAP_LOG_AFTER_MS 400
#define NET_TICK_MS 100      /* the radio policy is looked at this often */
#define MAIN_USB_RELEASES_WIFI 0 /* 0.6.5 TEST HUNK (input_step): on a working cable the idle Wi-Fi driver is released */
#define CARDS_WAIT_MS 2000U  /* how long a Cards tap waits for a busy radio to stop before opening anyway */
#define WIFI_GLYPH_X 76      /* the Wi-Fi glyph: right of the battery arc's end, from the core's centre */
#define WIFI_GLYPH_Y (-97)   /* and above it */
#define ASK_CAP_GAP 8        /* 0.6.8: "hold to ask" sits this far under the core */
#define ANS_MARGIN 28        /* 0.6.8: the answer card's side margins, */
#define ANS_TOP 74           /* the top of its text (below the "JARVIS" mark) */
#define ANS_BOTTOM 36        /* and the room kept under it */

/* 0.5.0: the big sun. True black, the sun about 20 px above the middle, the time small at the bottom (wl_sun). */
#define BIGSUN_HEAP_LOG_AFTER_MS 1500 /* after its first frames: min= then includes what drawing it took */
#define GLANCE_ICON_DY 3              /* a 14 px icon beside a 20 px line */

/* 0.5.2: the crew's moons and the day's arc. Their own things are made when the face opens and deleted when it is
 * left (no heap while another view is up); the core, the time and the date are home's, moved. */
#define CREW_RING_OPA 70
#define CREW_PULSE_W 2    /* the soft ring round a moon that needs her, */
#define CREW_PULSE_PAD 3  /* this far from it */
#define DAY_DOT_SIZE 3
#define DAY_DOT_OPA 110
#define DAY_STAR_SIZE 8   /* the small drawn diamond before "3 wins today" (the font has no star) */
#define DAY_STAR_GAP 9
#define CREW_OBJ_MAX (2 * WF_CREW_MAX + 3) /* the ring, the moons, their names, the line, a tapped moon's line */
#define DAY_OBJ_MAX (WF_DOTS + 6)          /* the dots, the horizon, the two times, the star, the wins, "SUNSET IN" */

static const char *TAG = "watch";

typedef struct {
    watch_time_t time;
    wn_clock_t clock;
    watch_pmu_t pmu;
    bool pmu_ok;
} watch_status_t;

typedef enum {
    VIEW_HOME, VIEW_LISTEN, VIEW_SAVED, VIEW_NOTE, VIEW_CARD_FRONT, VIEW_CARD_BACK, VIEW_CARD_DONE, VIEW_SUN,
    VIEW_GLANCE, /* 0.5.1: the Calm glance (a face, after the sun) */
    VIEW_TURN,   /* 0.5.1: the "Turn screen" chooser (from home's battery arc corner) */
    VIEW_CREW,   /* 0.5.2: the crew's moons (a face, after the glance) */
    VIEW_DAY,    /* 0.5.2: the day's arc (a face, after the crew) */
    VIEW_SETTINGS, /* 0.6.0: Settings (from the row's last button) */
    VIEW_ABOUT,    /* 0.6.0: Settings' About panel */
    VIEW_ASK_THINK, /* 0.6.8: "Thinking..." between the ask and its answer */
    VIEW_ASK_ANS,   /* 0.6.8: the answer's text card (and "No answer (JARVIS offline?)") */
} view_t;
typedef enum { PRESS_NONE, PRESS_CORE, PRESS_ROW } press_t;
/* 0.6.0: the navigation (watch_nav.c has every rule and every place, nav_ui.c draws it) */
typedef enum { SET_NONE = 0, SET_LIST, SET_TURN, SET_ABOUT } settings_t;   /* which of Settings' screens is open */
typedef enum { TOUCH_NONE = 0, TOUCH_HOME, TOUCH_SETTINGS } touch_mode_t; /* who settles this touch when it lifts */
typedef enum { GROW_IDLE = 0, GROW_OPEN, GROW_FADE, GROW_SHRINK } grow_phase_t;
typedef enum { BACKLIGHT_OFF, BACKLIGHT_DIM, BACKLIGHT_ON } backlight_t;
typedef enum { STORAGE_PREPARING, STORAGE_OK, STORAGE_FAILED } storage_state_t;

static lv_obj_t *s_sun;
static lv_obj_t *s_arc;
static lv_obj_t *s_brand;
static lv_obj_t *s_time_label;
static lv_obj_t *s_date_label;
static lv_obj_t *s_battery_label;
static lv_obj_t *s_wait_label;
static lv_obj_t *s_rings[RING_COUNT];
static lv_obj_t *s_cap_title;
static lv_obj_t *s_cap_sub;
static lv_obj_t *s_ask_cap; /* 0.6.8: "hold to ask" under home's core */
static lv_obj_t *s_ans_label; /* 0.6.8: the answer card's text */
static lv_obj_t *s_band[2]; /* sideways card back's two rules (Again | Good) */
static lv_obj_t *s_img_w;
static lv_obj_t *s_img_r;
static lv_obj_t *s_img_m;
static lv_obj_t *s_flip_label;
static lv_obj_t *s_btn_again;
static lv_obj_t *s_btn_good;
static lv_obj_t *s_done_title;
static lv_obj_t *s_wifi_glyph[3]; /* two small arcs and a dot, shown only while a Wi-Fi session is up */
static lv_obj_t *s_bigsun;        /* 0.5.0: the big sun and the small time under it */
static lv_obj_t *s_bigsun_time;
static lv_timer_t *s_bigsun_timer; /* the big sun's one timer: paused unless it is on a lit screen */
static lv_obj_t *s_gl_icon[WL_LINE_COUNT]; /* 0.5.1: the glance's lines (next, weather, room, needs you, JARVIS) */
static lv_obj_t *s_gl_text[WL_LINE_COUNT];
static lv_obj_t *s_gl_rule[3];             /* its two rules and, sideways, the upright one between the columns */
static lv_obj_t *s_gl_stale;               /* the small dot: the lines are older than 3 h */
static lv_obj_t *s_turn[WL_ROT_COUNT + 1]; /* "Turn screen": made when it opens, deleted when it closes */
static lv_obj_t *s_crew_obj[CREW_OBJ_MAX]; /* 0.5.2: the crew face's own things, made while it is the view */
static int s_crew_obj_n;
static lv_obj_t *s_crew_pulse[WF_CREW_MAX]; /* the moons that need her (their ring breathes), else NULL */
static lv_obj_t *s_crew_tap;                /* a tapped moon's one line */
static lv_obj_t *s_day_obj[DAY_OBJ_MAX];    /* 0.5.2: the day face's own things, made while it is the view */
static int s_day_obj_n;

/* 0.6.0: the navigation (LVGL task only). Each of the three is ONE object that draws itself (nav_ui.c), and it
 * exists only while it is on screen: the row while it is up, the panel while it grows, Settings while it is open. */
static lv_obj_t *s_row;
static bool s_row_up;           /* the row is up (or on its way up); false while it slides away */
static int s_row_page;
static int32_t s_row_p;         /* its slide, 0 (away) .. 1000 (up): home makes room by the same measure */
static uint32_t s_row_touch_at; /* it hides 6 s after the last touch */
static bool s_cards_live;       /* there are cards to study (the row's Cards button is lit) */
static lv_obj_t *s_panel;       /* the plain dark panel that grows out of a button, and shrinks back into it */
static struct {
    grow_phase_t phase;
    wn_rect_t from;
    wn_item_t item;
    uint32_t t0;
    unsigned frames;
} s_grow;
static wn_item_t s_origin = WN_ITEM_COUNT; /* the button the open screen grew from (none: home's core) */
static lv_obj_t *s_set;         /* Settings (the list, or About) */
static settings_t s_settings;
static int s_set_scroll;
static int s_set_scroll0;       /* where the list was when this touch landed */
static wn_touch_t s_touch;      /* the touch now on the screen */
static touch_mode_t s_touch_mode;
static bool s_touch_acted;      /* its swipe has done its work */
static bool s_press_on_row;
static int s_press_btn;
static bool s_sync_seen;        /* a sync (Wi-Fi or cable) was seen since boot, */
static uint32_t s_sync_at;      /* last at this tick */
static char s_bright_text[8];
static char s_wifi_text[WN_TEXT_MAX];
static char s_about[NAVUI_ABOUT_LINES][WN_TEXT_MAX];

/* 0.5.1: the orientation (LVGL task, under the display lock). */
static wl_rot_t s_rot = WL_ROT_UP;
static bool s_land;            /* sideways: the picture is 502 x 410 */
static int s_w = WL_PHYS_W;    /* the picture as it is turned */
static int s_h = WL_PHYS_H;
static int s_core_cx = 205;    /* home's core (the rings flow into it) */
static int s_core_cy = 141;
static int32_t s_sun_base = LV_SCALE_NONE; /* the small core's size on the view on screen */
static atomic_int s_rot_save;  /* rot + 1 waiting to go to NVS (the main task writes it), 0 = nothing */
static wg_glance_t s_glance;   /* the glance on screen */
static bool s_gl_has[WL_LINE_COUNT];
static bool s_glance_stale;
static wf_crew_t s_crew;       /* 0.5.2: the crew on screen (LVGL task, under the display lock) */
static bool s_crew_stale = true;
static int s_crew_tapped = -1; /* the moon she tapped: its line shows for 3 s */
static uint32_t s_crew_tap_at;
static wf_day_t s_day;         /* 0.5.2: the day on screen */
static bool s_day_stale = true;
static int s_day_min;          /* the local minute of the day now */

/* LVGL task only */
static view_t s_view = VIEW_HOME;
static view_t s_ask_rest = VIEW_HOME; /* 0.6.8: the ask's own view while one is on (THINK / ANS), else VIEW_HOME = none */
static bool s_ans_noans;              /* the ANS view says "No answer" rather than an answer */
static bool s_ask_cap_on;             /* "hold to ask" is wanted: paired for Wi-Fi, or the cable is a link */
static char s_ans_raw[WA_TEXT_MAX + 1];
static char s_ans_wrapped[WA_TEXT_MAX + 32];
static uint32_t s_view_since;
static uint32_t s_seen_saved;
static uint32_t s_seen_note;
static int32_t s_ring_r[RING_COUNT];
#if !WATCH_BASICS
static uint32_t s_ring_phase;
static int32_t s_level_smooth;
#endif
static bool s_night_shown; /* the palette on screen */
static bool s_cards_open;    /* a card session is on (a capture or its notice may be in front of it) */
static bool s_card_back;     /* the card on screen shows its answer */
static uint32_t s_card_gen;  /* the deck the session belongs to */
static deck_card_t s_card;   /* the image files of the card on screen */
static uint32_t s_tap_last;
static uint32_t s_heap_log_at; /* 0 = nothing to log */
static ws_face_t s_face = WS_FACE_HOME; /* the face she is on when no capture view or card is in front */
static press_t s_press;          /* this touch landed on home's core (a tap opens the sun) or on one of the row's buttons */
static bool s_bigsun_running;    /* its timer is not paused */
static bool s_bigsun_logged;     /* its heap line went out (once) */
static uint32_t s_bigsun_log_at; /* 0 = nothing to log */
static int s_bigsun_dx, s_bigsun_dy; /* the burn-in drift on screen */
static uint32_t s_refr_start;
static uint32_t s_refr_ms;       /* how long LVGL's last redraw took */

/* between the LVGL task and the main task */
static atomic_bool s_touch_down;
static atomic_bool s_boot_short; /* PWR side button was pressed = back */
static atomic_bool s_night;      /* 21:30..07:00 by a valid clock, unless she touched it in the last 90 s */
static volatile uint32_t s_day_until; /* 12-04 field report: the night face could not be left; a touch at night
                                         brings the normal face back for 90 s, then the embers return */
#define NIGHT_PEEK_MS 90000u
static uint32_t now_ms(void);
static atomic_bool s_screen_off;
static atomic_int s_storage = STORAGE_PREPARING;
/* 0.6.0 */
static atomic_int s_bright = WN_BRIGHT_DEFAULT; /* Settings: the screen's brightness in percent */
static atomic_bool s_nightf = true;             /* Settings: the night face */
static atomic_bool s_voice;                     /* 0.6.8: Settings: Voice replies (never saved = Off) */
static atomic_int s_voice_save;                 /* 1 = off, 2 = on waiting to go to NVS, 0 = none */
static atomic_bool s_clock_night;               /* 0.6.8: 21:30..07:00 by a valid clock (no peek: the voice's own rule) */
static atomic_int s_bright_save;                /* a percent waiting to go to NVS (the main task writes it), 0 = none */
static atomic_int s_nightf_save;                /* 1 = off, 2 = on waiting to go to NVS, 0 = none */
static atomic_bool s_listen_quiet;              /* unused since 0.6.1 (BOOT only records) */
static atomic_bool s_cards_wanted;              /* Cards tap waiting for the main task to release idle Wi-Fi RAM */
static atomic_bool s_cards_go;                  /* main task cleared the way (or timed out): view_cb opens the cards */
static atomic_bool s_cards_active;              /* cards are on screen (fallback RAM release if radio stopped late) */
/* 0.6.7: boot reason, dark boot flush counter, and atomic state for WATCH1 TEST */
static atomic_int s_reset_reason;
static atomic_int s_bright_now;
static atomic_int s_state_view;
static atomic_int s_state_face;
static atomic_int s_state_screen = BACKLIGHT_ON;
static atomic_uint s_refr_count;
static atomic_uint s_perf_frames_last;
static atomic_bool s_test_press_active;
static atomic_uint s_test_press_until_ms;

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *make_rule(lv_obj_t *parent, int32_t w, int32_t h, int32_t y)
{
    lv_obj_t *rule = lv_obj_create(parent);
    lv_obj_remove_style_all(rule);
    lv_obj_remove_flag(rule, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(rule, w, h);
    lv_obj_set_style_bg_color(rule, lv_color_hex(COLOR_RULE), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
    lv_obj_align(rule, LV_ALIGN_TOP_MID, 0, y);
    return rule;
}

/* Avoids a redraw when nothing changed. */
static void set_text_if_changed(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void set_hidden(lv_obj_t *obj, bool hidden)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) == hidden) {
        return;
    }
    if (hidden) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void mmss(uint32_t seconds, const char *suffix, char *buf, size_t len)
{
    snprintf(buf, len, "%02u:%02u%s", (unsigned)(seconds / 60), (unsigned)(seconds % 60), suffix);
}

static bool view_is_card(view_t view)
{
    return view == VIEW_CARD_FRONT || view == VIEW_CARD_BACK;
}

/* A capture's own pictures: they come in front of whatever is open and leave by themselves. */
static bool view_is_capture(view_t view)
{
    return view == VIEW_LISTEN || view == VIEW_SAVED || view == VIEW_NOTE;
}

static void row_delete_now(void);
static void show_settings(bool on);

/* ---- 0.5.1: where things sit. One function per screen; s_land picks upright or sideways (watch_layout.c). ---- */

/* The top-middle of obj at (cx, y) / its top-left corner at (x, y), on the picture as it is turned. */
static void put_mid(lv_obj_t *obj, int cx, int y)
{
    lv_obj_align(obj, LV_ALIGN_TOP_MID, cx - s_w / 2, y);
}

static void put(lv_obj_t *obj, int x, int y)
{
    lv_obj_align(obj, LV_ALIGN_TOP_LEFT, x, y);
}

/* Sideways card back's two rules (Again | Good). Home no longer draws a bottom Capture | Cards band (0.6.3). */
static void layout_band(void)
{
    const wl_home_t *g = wl_home(s_land);

    lv_obj_set_size(s_band[0], g->band_rule_w, 1);
    put_mid(s_band[0], s_w / 2, g->band_top);
    lv_obj_set_size(s_band[1], 1, g->band_split_h);
    put_mid(s_band[1], s_w / 2, g->band_split_y);
}

/* Home's core (with its arc and the Wi-Fi glyph), its time and its date. 0.6.0: they move up a little while the
 * row is up (n1, n5), by the row's own slide. */
static void place_home_core(void)
{
    static const int32_t wifi_size[2] = {22, 12};
    const wl_home_t *g = wl_home(s_land);
    int core_dy, time_dy, date_dy;

    wn_home_shift(s_land, (int)s_row_p, &core_dy, &time_dy, &date_dy);
    int cy = g->core_cy + core_dy;
    if (g->core_cx != s_core_cx || cy != s_core_cy) {
        s_core_cx = g->core_cx;
        s_core_cy = cy;
        for (int i = 0; i < RING_COUNT; i++) {
            s_ring_r[i] = -1; /* update_rings puts them round the core where it is now */
        }
    }
    put_mid(s_sun, g->core_cx, cy - SUN_SIZE / 2);
    put_mid(s_arc, g->core_cx, cy - ARC_SIZE / 2);
    put_mid(s_time_label, g->text_cx, g->time_y + time_dy);
    put_mid(s_date_label, g->text_cx, g->date_y + date_dy);
    for (int i = 0; i < 2; i++) {
        put_mid(s_wifi_glyph[i], g->core_cx + WIFI_GLYPH_X, cy + WIFI_GLYPH_Y - wifi_size[i] / 2);
    }
    put_mid(s_wifi_glyph[2], g->core_cx + WIFI_GLYPH_X, cy + WIFI_GLYPH_Y - 2);
    put_mid(s_ask_cap, g->core_cx, cy + SUN_SIZE / 2 + ASK_CAP_GAP); /* 0.6.8: under the core, with it */
}

/* Home, and the capture views and "Done for today" that share its core. */
static void layout_home(void)
{
    const wl_home_t *g = wl_home(s_land);

    s_sun_base = LV_SCALE_NONE;
    place_home_core();
    put_mid(s_brand, g->brand_cx, g->brand_y);
    put_mid(s_battery_label, g->text_cx, g->battery_y);
    put_mid(s_wait_label, g->text_cx, g->wait_y);
    put_mid(s_cap_title, g->cap_cx, g->cap_title_y);
    put_mid(s_cap_sub, g->cap_cx, g->cap_sub_y);
    put_mid(s_done_title, g->cap_cx, g->cap_title_y);
}

/* 0.6.8: the answer card: the "JARVIS" mark, then the text word-wrapped to the picture's width (watch_ask.c breaks
 * the lines; the label's own wrap is only a net for a line of wide letters). Made again on every layout, so a turned
 * screen re-wraps it. The text is the Mac's, never logged. */
static void layout_ans(void)
{
    const wl_home_t *g = wl_home(s_land);
    unsigned cols = s_land ? 34 : 28;
    unsigned rows = (unsigned)((s_h - ANS_TOP - ANS_BOTTOM) / lv_font_get_line_height(&lv_font_montserrat_20));

    if (s_ans_noans) {
        snprintf(s_ans_raw, sizeof(s_ans_raw), "%s", ASK_NOANS_TEXT);
    } else {
        ask_copy_text(s_ans_raw, sizeof(s_ans_raw));
    }
    wa_wrap(s_ans_raw, cols, rows, s_ans_wrapped, sizeof(s_ans_wrapped));
    set_text_if_changed(s_ans_label, s_ans_wrapped);
    lv_obj_set_width(s_ans_label, s_w - 2 * ANS_MARGIN);
    put(s_ans_label, ANS_MARGIN, ANS_TOP);
    put_mid(s_brand, g->brand_cx, g->brand_y);
}

/* A card: the small core on top, the word (front), or the reading above the meaning and the two buttons (back). */
static void layout_card(void)
{
    const wl_card_t *g = wl_card(s_land);

    s_sun_base = g->sun_scale;
    put_mid(s_sun, g->sun_cx, g->sun_cy - SUN_SIZE / 2);
    lv_obj_align(s_img_w, LV_ALIGN_CENTER, 0, g->word_cy - s_h / 2); /* centred there, whatever its size */
    put_mid(s_flip_label, s_w / 2, g->flip_y);
    if (s_card_back) {
        int32_t rh = lv_image_get_src_height(s_img_r);
        int32_t mh = lv_image_get_src_height(s_img_m);
        int32_t top = g->back_top + (g->back_bottom - g->back_top - (rh + CARD_BACK_GAP + mh)) / 2;

        if (top < g->back_top) {
            top = g->back_top;
        }
        put_mid(s_img_r, s_w / 2, top);
        put_mid(s_img_m, s_w / 2, top + rh + CARD_BACK_GAP);
    }
    put(s_btn_again, g->again_x, g->button_y);
    put(s_btn_good, g->good_x, g->button_y);
    /* Upright: soft pills. Sideways (l3-card-back.png): the band's rule with the two words under it. */
    lv_obj_set_style_bg_opa(s_btn_again, g->pills ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(s_btn_good, g->pills ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_btn_again, g->pills ? 1 : 0, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(s_btn_good, 0), lv_color_hex(g->pills ? COLOR_CHECK_FG : COLOR_TIME), 0);
    layout_band();
}

/* The big sun and its small time, with the burn-in drift on screen now. */
static void layout_sun(void)
{
    const wl_sun_t *g = wl_sun(s_land);

    put_mid(s_bigsun, g->cx + s_bigsun_dx, g->cy - WS_SUN_SIZE / 2 + s_bigsun_dy);
    put_mid(s_bigsun_time, g->cx + s_bigsun_dx, g->time_y + s_bigsun_dy);
}

/* The Calm glance: the small core, the time and the date, then the Mac's lines (g1-stack.png, l5-glance.png). */
static void layout_glance(void)
{
    const wl_glance_t *g = wl_glance(s_land);
    int32_t row_h = lv_font_get_line_height(&lv_font_montserrat_20);

    s_sun_base = g->sun_scale;
    put_mid(s_sun, g->sun_cx, g->sun_cy - SUN_SIZE / 2);
    if (g->text_left) {
        put(s_time_label, g->text_x, g->time_y);
        put(s_date_label, g->text_x, g->date_y);
    } else {
        put_mid(s_time_label, g->text_x, g->time_y);
        put_mid(s_date_label, g->text_x, g->date_y);
    }
    lv_obj_set_size(s_gl_rule[0], g->rule1_w, 1);
    put(s_gl_rule[0], g->rule1_x, g->rule1_y);
    lv_obj_set_size(s_gl_rule[1], g->rule2_w, 1);
    put(s_gl_rule[1], g->rule2_x, g->rule2_y);
    lv_obj_set_size(s_gl_rule[2], 1, g->split_h > 0 ? g->split_h : 1);
    put(s_gl_rule[2], g->split_x, g->split_y);
    put(s_gl_stale, g->stale_x, g->stale_y);
    for (int i = 0; i < WL_LINE_COUNT; i++) {
        put(s_gl_icon[i], g->line[i].icon_x, g->line[i].y + GLANCE_ICON_DY);
        lv_obj_set_size(s_gl_text[i], g->line[i].text_w, g->line[i].rows * row_h); /* longer text ends in dots */
        put(s_gl_text[i], g->line[i].text_x, g->line[i].y);
    }
}

/* ---- 0.5.2: the crew's moons and the day's arc (watch_faces.c has every place and every text) ---- */

static void free_objs(lv_obj_t **objs, int *n)
{
    for (int i = 0; i < *n; i++) {
        lv_obj_delete(objs[i]);
    }
    *n = 0;
}

/* A small filled circle (size x size), never a touch target. */
static lv_obj_t *make_disc(lv_obj_t *parent, int32_t size, uint32_t color, lv_opa_t opa)
{
    lv_obj_t *disc = lv_obj_create(parent);

    lv_obj_remove_style_all(disc);
    lv_obj_remove_flag(disc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(disc, size, size);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(disc, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(disc, opa, 0);
    return disc;
}

/* The crew: the core in the middle of its ring, the time and the date beside (sideways) or under it (upright). */
static void layout_crew(void)
{
    const wf_crew_geo_t *g = wf_crew_geo(s_land);

    s_sun_base = g->sun_scale;
    put_mid(s_sun, g->ring_cx, g->ring_cy - SUN_SIZE / 2);
    put_mid(s_time_label, g->text_cx, g->time_y);
    put_mid(s_date_label, g->text_cx, g->date_y);
}

/* The day: the core rides the arc (or sits under the horizon, or in the middle without data), the time below. */
static void layout_day(void)
{
    const wf_day_geo_t *g = wf_day_geo(s_land);
    bool have = s_day.have && !s_day_stale;
    int permille, x, y;
    wf_phase_t phase = wf_day_phase(s_day_min, s_day.rise, s_day.set, &permille);

    wf_day_core(s_land, have, phase, permille, &x, &y);
    s_sun_base = g->sun_scale;
    put_mid(s_sun, x, y - SUN_SIZE / 2);
    put_mid(s_time_label, s_w / 2, g->time_y);
}

/* The sun is down on the day face: the core is embers under the horizon, whatever the palette. */
static bool day_sunk(void)
{
    int permille;

    return s_day.have && !s_day_stale && wf_day_phase(s_day_min, s_day.rise, s_day.set, &permille) != WF_SUN_UP;
}

/* A tapped moon's one line (nothing more: the face is public), or nothing. */
static void crew_tap_text(void)
{
    char buf[WF_TEXT_MAX] = "";

    if (s_crew_tap == NULL) {
        return;
    }
    if (s_crew_tapped >= 0 && s_crew.have && s_crew_tapped < s_crew.n) {
        wf_moon_text(&s_crew.moon[s_crew_tapped], s_crew_stale, buf, sizeof(buf));
    }
    set_text_if_changed(s_crew_tap, buf);
}

/* The crew face's own things: made new each time (the data, the palette or the orientation changed), gone when the
 * face is left. Lit = working, dim = resting, a breathing ring = needs her; a name beside the lit ones only. */
static void show_crew(bool on)
{
    lv_obj_t *scr = lv_screen_active();
    const wf_crew_geo_t *g = wf_crew_geo(s_land);
    bool night = s_night_shown;
    uint32_t warm = night ? COLOR_NIGHT : COLOR_ARC;
    char buf[WF_TEXT_MAX];
    int n = s_crew.have ? s_crew.n : 0;
    int x, y;

    free_objs(s_crew_obj, &s_crew_obj_n);
    memset(s_crew_pulse, 0, sizeof(s_crew_pulse));
    s_crew_tap = NULL;
    if (!on) {
        s_crew_tapped = -1;
        return;
    }
    lv_obj_t *ring = make_disc(scr, 2 * g->ring_r + 1, 0, LV_OPA_TRANSP);
    lv_obj_set_style_border_width(ring, 1, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(warm), 0);
    lv_obj_set_style_border_opa(ring, night ? CREW_RING_OPA / 2 : CREW_RING_OPA, 0);
    put(ring, g->ring_cx - g->ring_r, g->ring_cy - g->ring_r);
    s_crew_obj[s_crew_obj_n++] = ring;
    for (int i = 0; i < n && i < WF_CREW_MAX; i++) {
        wf_state_t state = wf_moon_shown(&s_crew.moon[i], s_crew_stale);
        uint32_t color = state == WF_WORK ? (night ? COLOR_MOON_NIGHT : WF_COLOR_LIT)
                                          : (night ? COLOR_MOON_DIM_NIGHT : WF_COLOR_DIM);

        if (!wf_moon_pos(s_land, n, i, &x, &y)) {
            break;
        }
        lv_obj_t *moon = make_disc(scr, WF_MOON_SIZE, color, LV_OPA_COVER);
        put(moon, x - WF_MOON_SIZE / 2, y - WF_MOON_SIZE / 2);
        s_crew_obj[s_crew_obj_n++] = moon;
        if (state == WF_NEEDS) {
            lv_obj_set_style_outline_width(moon, CREW_PULSE_W, 0);
            lv_obj_set_style_outline_pad(moon, CREW_PULSE_PAD, 0);
            lv_obj_set_style_outline_color(moon, lv_color_hex(warm), 0);
            lv_obj_set_style_outline_opa(moon, (lv_opa_t)wf_pulse_opa(lv_tick_get()), 0);
            s_crew_pulse[i] = moon; /* view_cb lets it breathe */
        } else if (state == WF_WORK) {
            wf_moon_name(&s_crew.moon[i], buf, sizeof(buf));
            lv_obj_t *name = make_label(scr, &lv_font_montserrat_14, night ? COLOR_NIGHT : COLOR_TIME, buf);
            lv_obj_update_layout(name); /* its size, for its place */
            wf_label_pos(s_land, n, i, lv_obj_get_width(name), lv_obj_get_height(name), &x, &y);
            put(name, x, y);
            s_crew_obj[s_crew_obj_n++] = name;
        }
    }
    /* "4 of the crew working for you" (two rows sideways), or the small dot alone when the data is old. */
    wf_crew_text(&s_crew, s_crew_stale, buf, sizeof(buf));
    lv_obj_t *line = make_label(scr, &lv_font_montserrat_20,
                                s_crew_stale ? (night ? COLOR_NIGHT_STALE : COLOR_STALE) : warm, buf);
    lv_obj_set_width(line, g->line_w);
    lv_obj_set_style_text_align(line, LV_TEXT_ALIGN_CENTER, 0);
    put_mid(line, g->text_cx, g->line_y);
    s_crew_obj[s_crew_obj_n++] = line;
    s_crew_tap = make_label(scr, &lv_font_montserrat_20, night ? COLOR_NIGHT : COLOR_TIME, "");
    put_mid(s_crew_tap, g->tap_cx, g->tap_y);
    s_crew_obj[s_crew_obj_n++] = s_crew_tap;
    crew_tap_text();
}

/* The day face's own things: the dotted arc on its horizon, the two times under its ends, the wins and how long
 * until sunset (or sunrise). Without a line from today there is none of it: the core centred, only the time. */
static void show_day(bool on)
{
    lv_obj_t *scr = lv_screen_active();
    const wf_day_geo_t *g = wf_day_geo(s_land);
    bool night = s_night_shown;
    uint32_t warm = night ? COLOR_NIGHT : COLOR_ARC;
    uint32_t quiet = night ? COLOR_NIGHT : COLOR_QUIET;
    char buf[WF_TEXT_MAX];
    int x, y;

    free_objs(s_day_obj, &s_day_obj_n);
    if (!on || !s_day.have || s_day_stale) {
        return;
    }
    lv_obj_t *rule = make_rule(scr, g->line_w, 1, 0);
    lv_obj_set_style_bg_color(rule, lv_color_hex(COLOR_ARC_DIM), 0);
    put(rule, g->line_x, g->horizon_y);
    lv_obj_move_to_index(rule, 0); /* behind the core, as the dots are */
    s_day_obj[s_day_obj_n++] = rule;
    for (int i = 0; i < WF_DOTS && wf_arc_dot(s_land, i, &x, &y); i++) {
        lv_obj_t *dot = make_disc(scr, DAY_DOT_SIZE, warm, DAY_DOT_OPA);

        put(dot, x - DAY_DOT_SIZE / 2, y - DAY_DOT_SIZE / 2);
        lv_obj_move_to_index(dot, 0);
        s_day_obj[s_day_obj_n++] = dot;
    }
    for (int end = 0; end < 2; end++) {
        wf_min_text(end == 0 ? s_day.rise : s_day.set, buf, sizeof(buf));
        lv_obj_t *label = make_label(scr, &lv_font_montserrat_14, quiet, buf);
        put_mid(label, end == 0 ? g->x0 : g->x1, g->ends_y);
        s_day_obj[s_day_obj_n++] = label;
    }
    if (wf_wins_text(s_day.wins, buf, sizeof(buf)) > 0) {
        lv_obj_t *wins = make_label(scr, &lv_font_montserrat_20, night ? COLOR_NIGHT : COLOR_TIME, buf);
        lv_obj_update_layout(wins); /* its size: the star sits before it, the pair centred */
        int32_t ww = lv_obj_get_width(wins);
        int32_t left = s_w / 2 - (ww + DAY_STAR_SIZE + DAY_STAR_GAP) / 2;
        put(wins, left + DAY_STAR_SIZE + DAY_STAR_GAP, g->wins_y);
        s_day_obj[s_day_obj_n++] = wins;
        /* the star: a small square stood on its corner */
        lv_obj_t *star = make_disc(scr, DAY_STAR_SIZE, warm, LV_OPA_COVER);
        lv_obj_set_style_radius(star, 0, 0);
        lv_obj_set_style_transform_pivot_x(star, DAY_STAR_SIZE / 2, 0);
        lv_obj_set_style_transform_pivot_y(star, DAY_STAR_SIZE / 2, 0);
        lv_obj_set_style_transform_rotation(star, 450, 0);
        put(star, left, g->wins_y + (lv_obj_get_height(wins) - DAY_STAR_SIZE) / 2);
        s_day_obj[s_day_obj_n++] = star;
    }
    wf_until_text(s_day_min, s_day.rise, s_day.set, buf, sizeof(buf));
    lv_obj_t *until = make_label(scr, &lv_font_montserrat_14, quiet, buf);
    lv_obj_set_style_text_letter_space(until, 3, 0);
    put_mid(until, s_w / 2, g->until_y);
    s_day_obj[s_day_obj_n++] = until;
}

/* Shows what belongs to s_view, where it belongs, in the day's or the night's palette. */
static void apply_view(void)
{
    view_t view = s_view;
    bool night = s_night_shown;
    bool home = view == VIEW_HOME;
    bool day_home = home && !night; /* night's home is the core and the time alone */
    bool capture = view == VIEW_LISTEN || view == VIEW_SAVED || view == VIEW_NOTE;
    bool card = view_is_card(view);
    bool front = view == VIEW_CARD_FRONT;
    bool back = view == VIEW_CARD_BACK;
    bool sun = view == VIEW_SUN;
    bool glance = view == VIEW_GLANCE;
    bool done = view == VIEW_CARD_DONE;
    bool crew = view == VIEW_CREW;
    bool day = view == VIEW_DAY;
    bool settings = view == VIEW_SETTINGS || view == VIEW_ABOUT;
    bool ask_think = view == VIEW_ASK_THINK; /* 0.6.8 */
    bool ask_ans = view == VIEW_ASK_ANS;
    bool home_low = day_home && s_row == NULL; /* 0.6.0: the row covers home's bottom band and its small lines */
    bool ember = night || (day && day_sunk()); /* the core as embers: at night, and under the day's horizon */
    bool back_band = back && !wl_card(s_land)->pills; /* sideways: Again | Good sit under the band's rule */
    bool stale = s_glance_stale;
    uint32_t text = night ? COLOR_NIGHT : COLOR_TIME;
    uint32_t soft = night ? COLOR_NIGHT : COLOR_DATE;
    uint32_t gl_text = night ? (stale ? COLOR_NIGHT_STALE : COLOR_NIGHT) : (stale ? COLOR_STALE : COLOR_TIME);
    uint32_t gl_soft = (night || stale) ? gl_text : COLOR_DATE;

    if (card) {
        layout_card();
    } else if (sun) {
        layout_sun();
    } else if (glance) {
        layout_glance();
    } else if (crew) {
        layout_crew();
    } else if (day) {
        layout_day();
    } else if (ask_ans) {
        layout_ans();
    } else {
        layout_home();
    }
#if WATCH_BASICS
    /* 0.7.0 (DeepSeek HIGH): update_sun, the only place that applied the layout's core size, is parked under basics;
     * apply it here once, still (the glance's small core is sun_scale, not the native 150 px over the time) */
    lv_image_set_rotation(s_sun, 0);
    lv_image_set_scale(s_sun, (uint32_t)s_sun_base);
#endif
    lv_obj_set_style_image_opa(s_sun, ember ? SUN_NIGHT_OPA : LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor_opa(s_sun, ember ? SUN_NIGHT_TINT : LV_OPA_TRANSP, 0);
    set_hidden(s_sun, sun || view == VIEW_TURN || settings || ask_ans);
    /* The glance: only the lines the Mac gave; older than 3 h they are dim, with the small dot. */
    for (int i = 0; i < WL_LINE_COUNT; i++) {
        set_hidden(s_gl_icon[i], !(glance && s_gl_has[i]));
        set_hidden(s_gl_text[i], !(glance && s_gl_has[i]));
        lv_obj_set_style_text_color(s_gl_icon[i], lv_color_hex(gl_soft), 0);
        lv_obj_set_style_text_color(s_gl_text[i], lv_color_hex(i == WL_LINE_NOTE ? gl_soft : gl_text), 0);
    }
    set_hidden(s_gl_rule[0], !glance);
    set_hidden(s_gl_rule[1], !glance);
    set_hidden(s_gl_rule[2], !(glance && wl_glance(s_land)->split_h > 0));
    set_hidden(s_gl_stale, !(glance && stale && s_glance.have));
    lv_obj_set_style_text_color(s_gl_stale, lv_color_hex(gl_text), 0);
    /* The big sun: at night about 30%, tinted toward the same warm ember as the core, and its time in soft amber. */
    set_hidden(s_bigsun, !sun);
    set_hidden(s_bigsun_time, !sun);
    lv_obj_set_style_image_opa(s_bigsun, night ? WS_NIGHT_OPA : LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor_opa(s_bigsun, night ? WS_NIGHT_TINT : LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(s_bigsun_time, lv_color_hex(night ? WS_COLOR_TIME_NIGHT : WS_COLOR_TIME), 0);

    set_hidden(s_arc, !day_home);
    set_hidden(s_brand, !(day_home || ask_ans));
    lv_obj_set_style_text_color(s_brand, lv_color_hex(night ? COLOR_NIGHT : COLOR_DATE), 0);
    set_hidden(s_ask_cap, !(day_home && s_ask_cap_on)); /* 0.6.8: only where an ask can get an answer */
    set_hidden(s_ans_label, !ask_ans);
    lv_obj_set_style_text_color(s_ans_label, lv_color_hex(night ? COLOR_NIGHT : COLOR_TIME), 0);
    set_hidden(s_time_label, !(home || glance || crew || day));
    set_hidden(s_date_label, !(day_home || glance || crew));
    set_hidden(s_battery_label, !home_low);
    set_hidden(s_wait_label, !home_low);
    set_hidden(s_cap_title, view != VIEW_LISTEN && view != VIEW_NOTE && !ask_think);
    if (ask_think) {
        set_text_if_changed(s_cap_title, "Thinking..."); /* 0.6.8: whatever a capture note left in that label */
    }
    set_hidden(s_cap_sub, !capture && !done);
    for (int i = 0; i < RING_COUNT; i++) {
        set_hidden(s_rings[i], view != VIEW_LISTEN);
        lv_obj_set_style_border_color(s_rings[i], lv_color_hex(night ? COLOR_NIGHT : COLOR_ARC), 0);
    }
#if WATCH_BASICS
    if (view == VIEW_LISTEN) { /* 0.6.7: one still ring state while listening, no per-level redraw */
        for (int i = 0; i < RING_COUNT; i++) {
            int32_t r = RING_IN_R + (RING_OUT_R - RING_IN_R) * i / (RING_COUNT - 1);
            int32_t opa = (200 - i * 45) / (night ? 3 : 1);
            lv_obj_set_style_border_opa(s_rings[i], (lv_opa_t)opa, 0);
            if (r != s_ring_r[i]) {
                s_ring_r[i] = r;
                lv_obj_set_size(s_rings[i], 2 * r, 2 * r);
                put_mid(s_rings[i], s_core_cx, s_core_cy - r);
            }
        }
    }
#endif
    for (int i = 0; i < 2; i++) {
        set_hidden(s_band[i], !back_band);
    }
    set_hidden(s_img_w, !front);
    set_hidden(s_flip_label, !front);
    set_hidden(s_img_r, !back);
    set_hidden(s_img_m, !back);
    set_hidden(s_btn_again, !back);
    set_hidden(s_btn_good, !back);
    set_hidden(s_done_title, !done);
    for (int i = 0; i < 3; i++) {
        set_hidden(s_wifi_glyph[i], !(day_home && wnet_session_up()));
    }

    lv_obj_set_style_text_color(s_time_label, lv_color_hex(text), 0);
    lv_obj_set_style_text_color(s_date_label, lv_color_hex(soft), 0); /* the glance shows the date at night too */
    lv_obj_set_style_text_color(s_cap_title, lv_color_hex(text), 0);
    /* The elapsed time is a quiet, spaced counter; "Got it." is the one line of its screen. */
    lv_obj_set_style_text_color(s_cap_sub, lv_color_hex(view == VIEW_SAVED ? text : (view == VIEW_LISTEN && !night ? COLOR_ARC : soft)), 0);
    lv_obj_set_style_text_letter_space(s_cap_sub, view == VIEW_LISTEN ? 2 : 0, 0);
    show_crew(crew); /* 0.5.2: each face's own things exist only while it is the view */
    show_day(day);
    show_settings(settings); /* 0.6.0: and so does Settings */
}

/* "Turn screen" is leaving the screen: its four words and its title go (they are made again when it opens). */
static void close_turn(void)
{
    for (int i = 0; i <= WL_ROT_COUNT; i++) {
        if (s_turn[i] != NULL) {
            lv_obj_delete(s_turn[i]);
            s_turn[i] = NULL;
        }
    }
}

static void set_view(view_t view)
{
    if (view == s_view) {
        return;
    }
    if (s_view == VIEW_TURN) {
        close_turn();
    }
    if (view != VIEW_HOME) {
        row_delete_now(); /* 0.6.0: the row belongs to home alone */
    }
    s_view = view;
    atomic_store(&s_state_view, (int)view);
    s_view_since = lv_tick_get();
    apply_view();
}

#if !WATCH_BASICS
/* The rings are born at the outer edge, faint, and flow into the core, brightening as they arrive. Her voice
 * (fast up, slow back) speeds the flow and lifts the light. */
static void update_rings(uint8_t level)
{
    if (level > s_level_smooth) {
        s_level_smooth = level;
    } else {
        s_level_smooth -= (s_level_smooth - level) / 4 + 1;
        if (s_level_smooth < 0) {
            s_level_smooth = 0;
        }
    }
    s_ring_phase = (s_ring_phase + RING_STEP_QUIET + (uint32_t)(s_level_smooth * RING_STEP_VOICE) / 255) % RING_CYCLE;
    for (int i = 0; i < RING_COUNT; i++) {
        int32_t phase = (int32_t)((s_ring_phase + (uint32_t)i * RING_CYCLE / RING_COUNT) % RING_CYCLE); /* 0 = born */
        int32_t r = RING_OUT_R - (RING_OUT_R - RING_IN_R) * phase / RING_CYCLE;
        int32_t opa = (40 + s_level_smooth / 2) * phase / RING_CYCLE + 215 * phase / RING_CYCLE * phase / RING_CYCLE;

        if (s_night_shown) {
            opa /= 3;
        }
        lv_obj_set_style_border_opa(s_rings[i], (lv_opa_t)(opa > 255 ? 255 : opa), 0);
        if (r != s_ring_r[i]) {
            s_ring_r[i] = r;
            lv_obj_set_size(s_rings[i], 2 * r, 2 * r);
            put_mid(s_rings[i], s_core_cx, s_core_cy - r);
        }
    }
}

/* The core is alive everywhere: a slow turn and a breath. On a card and on the glance it is small. */
static void update_sun(uint32_t now)
{
    int32_t base = s_sun_base;
    int32_t angle = (int32_t)((now % SUN_TURN_MS) * 3600U / SUN_TURN_MS);
    int32_t phase = (int32_t)((now % SUN_BREATH_MS) * 360U / SUN_BREATH_MS);
    int32_t scale = base + (lv_trigo_sin((int16_t)phase) * SUN_BREATH_SCALE) / 32768 * base / LV_SCALE_NONE;
    uint32_t age = now - s_view_since;

    if (s_view == VIEW_SAVED && age < SUN_SAVED_GLOW_MS) {
        scale += (int32_t)(SUN_SAVED_GLOW_SCALE * (SUN_SAVED_GLOW_MS - age) / SUN_SAVED_GLOW_MS);
    }
    lv_image_set_rotation(s_sun, angle);
    lv_image_set_scale(s_sun, (uint32_t)scale);
}
#endif

static void update_wait_line(void)
{
    char buf[32] = "";
    unsigned clips = store_clip_count();

    if (link_sync_active()) {
        unsigned index, total;
        link_sync_progress(&index, &total);
        snprintf(buf, sizeof(buf), "syncing %u/%u", index, total > index ? total : index);
    } else if (atomic_load(&s_storage) == STORAGE_PREPARING) {
        snprintf(buf, sizeof(buf), "preparing storage");
    } else if (atomic_load(&s_storage) == STORAGE_FAILED) {
        snprintf(buf, sizeof(buf), "storage error");
    } else if (clips > 0) {
        snprintf(buf, sizeof(buf), "%u waiting", clips);
    }
    set_text_if_changed(s_wait_label, buf);
}

static capture_note_t s_note_shown; /* LVGL task: the note on screen (VIEW_NOTE) */

static void show_note(capture_note_t note)
{
    const char *title = "Storage";
    const char *sub = store_ready() ? "write failed" : "not ready yet";

    if (note == CAPTURE_NOTE_FULL) {
        title = "Full";
        sub = "sync to make room";
    } else if (note == CAPTURE_NOTE_MIC) {
        title = "Mic";
        sub = "did not start";
    } else if (note == CAPTURE_NOTE_SHORT) { /* 0.6.4: a hold never ends without words */
        title = "Too short";
        sub = "nothing kept: hold, then talk";
    } else if (note == CAPTURE_NOTE_LOST) {
        title = "Mic stopped";
        sub = "part is missing: say it again";
    }
    s_note_shown = note;
    set_text_if_changed(s_cap_title, title);
    set_text_if_changed(s_cap_sub, sub);
    set_view(VIEW_NOTE);
}

/* ---- the cards (LVGL task only) ---- */

/* The front of the card that is due now. false = the session is over. */
static bool show_card(void)
{
    if (!deck_current(&s_card)) {
        return false;
    }
    lv_image_set_src(s_img_w, s_card.w);
    s_card_back = false;
    set_view(VIEW_CARD_FRONT);
    s_heap_log_at = lv_tick_get() + HEAP_LOG_AFTER_MS;
    return true;
}

/* The answer: the reading above the meaning, the pair centred between the top band and the buttons. */
static void flip_card(void)
{
    lv_image_set_src(s_img_r, s_card.r);
    lv_image_set_src(s_img_m, s_card.m);
    s_card_back = true;
    set_view(VIEW_CARD_BACK); /* layout_card centres the pair, now that their sizes are known */
    s_heap_log_at = lv_tick_get() + HEAP_LOG_AFTER_MS;
}

static void open_cards(void)
{
    deck_info_t deck;

    deck_info(&deck);
    if (deck_open() && show_card()) {
        s_cards_open = true;
        s_card_gen = deck.gen;
    }
}

static view_t rest_view(void);

static void close_cards(void)
{
    s_cards_open = false;
    if (view_is_card(s_view)) {
        set_view(rest_view());
    }
}

/* ---- the faces (LVGL task only): home -> sun -> glance -> crew moons -> day arc -> home ----
 * A tap turns to the next face (watch_sun.h has the list; rest_view() has each face's view). */
/* A face was just opened (by a tap through the faces, or from the row): its heap lines. */
static void face_opened(void)
{
    if (s_face == WS_FACE_SUN && !s_bigsun_logged && s_bigsun_log_at == 0) {
        s_bigsun_log_at = lv_tick_get() + BIGSUN_HEAP_LOG_AFTER_MS;
    }
    if (s_face == WS_FACE_CREW || s_face == WS_FACE_DAY) {
        s_heap_log_at = lv_tick_get() + HEAP_LOG_AFTER_MS; /* "heap= min=" with the face's things made and drawn */
    }
}

static void view_next(void)
{
#if WATCH_BASICS
    return; /* 0.6.7: face cycle parked on HOME */
#else
    s_face = ws_face_next(s_face);
    atomic_store(&s_state_face, (int)s_face);
    set_view(rest_view());
    face_opened();
#endif
}

/* ---- 0.5.1: the orientation (LVGL task, or under the display lock) ----
 * LVGL draws the picture turned (502 x 410 when sideways); esp_lvgl_port turns each strip onto the panel in its
 * flush (its rotation buffer), and LVGL turns every touch point the same way (lv_display_rotate_point). */
static void apply_rot(wl_rot_t rot, bool save)
{
    s_rot = rot;
    s_land = wl_landscape(rot);
    wl_screen_size(rot, &s_w, &s_h);
    lv_display_set_rotation(lv_display_get_default(), (lv_display_rotation_t)rot);
    for (int i = 0; i < RING_COUNT; i++) {
        s_ring_r[i] = -1;
    }
    apply_view();
    if (save) {
        atomic_store(&s_rot_save, (int)rot + 1); /* the main task writes it to NVS (not this task's stack) */
    }
}

/* "Turn screen": four big words that stay at the watch's own edges; the edge she taps becomes the top. */
static void open_turn(void)
{
    lv_obj_t *scr = lv_screen_active();
    int cx, cy;

    for (int r = 0; r < WL_ROT_COUNT; r++) {
        s_turn[r] = make_label(scr, &lv_font_montserrat_28, (wl_rot_t)r == s_rot ? COLOR_ARC : COLOR_TIME,
                               wl_rot_name((wl_rot_t)r));
        wl_turn_label_pos(s_rot, (wl_rot_t)r, &cx, &cy);
        lv_obj_align(s_turn[r], LV_ALIGN_CENTER, cx - s_w / 2, cy - s_h / 2);
    }
    s_turn[WL_ROT_COUNT] = make_label(scr, &lv_font_montserrat_14, COLOR_DATE, "Turn screen");
    lv_obj_center(s_turn[WL_ROT_COUNT]);
    set_view(VIEW_TURN);
}

static void grade_card(bool good)
{
    deck_info_t deck;
    char buf[24];

    if (!deck_grade(good)) {
        return; /* not taken (flash is behind): the card stays, she taps again */
    }
    if (show_card()) {
        return;
    }
    s_cards_open = false;
    deck_info(&deck);
    if (deck.left == 0) {
        snprintf(buf, sizeof(buf), "%u cards", deck.n);
    } else {
        snprintf(buf, sizeof(buf), "%u of %u cards", deck.n - deck.left, deck.n);
    }
    set_text_if_changed(s_cap_sub, buf);
    set_view(VIEW_CARD_DONE);
}

/* ---- 0.6.0: the navigation (LVGL task only; watch_nav.c decides, nav_ui.c draws) ---- */

/* The screen she is on, whatever capture picture may be in front of it for a moment. */
static wn_screen_t nav_screen(void)
{
    if (s_cards_open) {
        return WN_SCR_CARDS;
    }
    switch (s_settings) {
    case SET_LIST:
        return WN_SCR_SETTINGS;
    case SET_TURN:
        return WN_SCR_TURN;
    case SET_ABOUT:
        return WN_SCR_ABOUT;
    default:
        break;
    }
    switch (s_face) {
    case WS_FACE_SUN:
        return WN_SCR_SUN;
    case WS_FACE_GLANCE:
        return WN_SCR_GLANCE;
    case WS_FACE_CREW:
        return WN_SCR_CREW;
    case WS_FACE_DAY:
        return WN_SCR_DAY;
    default:
        return WN_SCR_HOME;
    }
}

/* -- the row: one object over home's bottom third, made when it comes up and deleted when it is away -- */

static void row_delete_now(void)
{
    lv_anim_delete(&s_row_p, NULL);
    if (s_row != NULL) {
        lv_obj_delete(s_row);
        s_row = NULL;
    }
    s_row_up = false;
    s_row_p = 0;
}

static void row_draw_cb(lv_event_t *e)
{
    lv_area_t a;

    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    navui_row(lv_event_get_layer(e), a.x1, a.y1 - wn_row_top(s_land), s_land, s_row_page, s_cards_live, WATCH_BASICS != 0);
}

/* One step of the slide: the row, and home's core, time and date making room by the same measure. */
static void row_anim_cb(void *var, int32_t v)
{
    LV_UNUSED(var);
    s_row_p = v;
    if (s_row != NULL) {
        lv_obj_set_pos(s_row, 0, wn_row_top(s_land) + wn_row_slide_dy(s_land, s_h, (int)v));
    }
    place_home_core();
}

static void row_anim_done(lv_anim_t *a)
{
    LV_UNUSED(a);
    if (!s_row_up) { /* it slid away: gone, and home's band and small lines are back */
        row_delete_now();
        apply_view();
    }
}

static void row_slide(int32_t to)
{
    lv_anim_t a;

    lv_anim_delete(&s_row_p, row_anim_cb); /* a newer slide replaces the old one; its completion never runs (L2) */
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_row_p);
    lv_anim_set_exec_cb(&a, row_anim_cb);
    lv_anim_set_values(&a, s_row_p, to);
    lv_anim_set_duration(&a, WN_ROW_SLIDE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, row_anim_done);
    lv_anim_start(&a);
}

static void row_show(void)
{
    if (s_row == NULL) {
        s_row = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(s_row);
        lv_obj_remove_flag(s_row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(s_row, s_w, s_h - wn_row_top(s_land));
        lv_obj_add_event_cb(s_row, row_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
        s_row_page = wn_row_start_page(WATCH_BASICS != 0);
    }
    s_row_up = true;
    s_row_touch_at = lv_tick_get();
    lv_obj_set_pos(s_row, 0, wn_row_top(s_land) + wn_row_slide_dy(s_land, s_h, (int)s_row_p));
    apply_view(); /* home's band and small lines make room */
    row_slide(1000);
}

static void row_hide(bool slide)
{
    if (s_row == NULL) {
        return;
    }
    s_row_up = false;
    if (slide) {
        row_slide(0);
    } else {
        row_delete_now();
        apply_view();
    }
}

/* -- the grow: one plain dark panel from a button's place to the whole screen, and back -- */

static void panel_delete(void)
{
    lv_anim_delete(&s_grow, NULL);
    if (s_panel != NULL) {
        lv_obj_delete(s_panel);
        s_panel = NULL;
    }
    s_grow.phase = GROW_IDLE;
}

/* No transform, no zoom, no snapshot layer (there is no RAM for one): only its place, its size and its corners. */
static void panel_rect(int32_t permille)
{
    wn_rect_t r;

    wn_grow_rect(&s_grow.from, s_w, s_h, (int)permille, &r);
    lv_obj_set_pos(s_panel, r.x, r.y);
    lv_obj_set_size(s_panel, r.w, r.h);
    lv_obj_set_style_radius(s_panel, r.r, 0);
}

static void panel_make(int32_t permille)
{
    s_panel = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_panel);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(NAVUI_PANEL_BG), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_panel, 1, 0);
    lv_obj_set_style_border_color(s_panel, lv_color_hex(NAVUI_PANEL_EDGE), 0);
    lv_obj_set_style_border_opa(s_panel, LV_OPA_60, 0);
    panel_rect(permille);
}

static void grow_anim_cb(void *var, int32_t v)
{
    LV_UNUSED(var);
    if (s_panel != NULL) {
        panel_rect(v);
    }
}

/* The opened screen fades in: it is whole under the panel, and the panel thins away over it. */
static void fade_anim_cb(void *var, int32_t v)
{
    LV_UNUSED(var);
    if (s_panel != NULL) {
        lv_obj_set_style_bg_opa(s_panel, (lv_opa_t)v, 0);
        lv_obj_set_style_border_opa(s_panel, (lv_opa_t)(v * LV_OPA_60 / 255), 0);
    }
}

static void panel_done(lv_anim_t *a)
{
    LV_UNUSED(a);
    panel_delete();
}

static void panel_anim(lv_anim_exec_xcb_t exec, int32_t from, int32_t to, uint32_t ms, lv_anim_path_cb_t path,
                       lv_anim_completed_cb_t done)
{
    lv_anim_t a;

    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_grow);
    lv_anim_set_exec_cb(&a, exec);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, path);
    lv_anim_set_completed_cb(&a, done);
    lv_anim_start(&a);
}

/* Where the open screen came from: its button on the row, or home's core. */
static void origin_rect(wn_rect_t *out)
{
    const wl_home_t *g = wl_home(s_land);

    int slot = wn_row_slot_of(WATCH_BASICS != 0, s_origin); /* 0.7.0: the button it opened from (basics moves the glance) */
    if (slot >= 0) {
        wn_row_button(s_land, slot, out);
        return;
    }
    out->x = g->core_cx - SUN_SIZE / 2;
    out->y = g->core_cy - SUN_SIZE / 2;
    out->w = SUN_SIZE;
    out->h = SUN_SIZE;
    out->r = SUN_SIZE / 2;
}

/* The words on Settings' pills (their right side). */
static void settings_text(void)
{
    snprintf(s_bright_text, sizeof(s_bright_text), "%d%%", (int)atomic_load(&s_bright));
    wn_wifi_text(wsetup_paired(), s_sync_seen, lv_tick_elaps(s_sync_at) / 1000, s_wifi_text, sizeof(s_wifi_text));
}

/* What a row button opens. */
static void open_item(wn_item_t item)
{
#if WATCH_BASICS
    if (!wn_item_shown(true, item)) {
        return; /* 0.6.7: extra faces and deck cards parked; Settings (and 0.7.0 the glance) stay open */
    }
#endif
    s_origin = item;
    switch (item) {
    case WN_ITEM_DAY:
        s_face = WS_FACE_DAY;
        break;
    case WN_ITEM_CARDS:
        wnet_set_cards_open(true);
        atomic_store(&s_cards_wanted, true);
        return;
    case WN_ITEM_GLANCE:
        s_face = WS_FACE_GLANCE;
        break;
    case WN_ITEM_SUN:
        s_face = WS_FACE_SUN;
        break;
    case WN_ITEM_CREW:
        s_face = WS_FACE_CREW;
        break;
    case WN_ITEM_SETTINGS:
        s_settings = SET_LIST;
        s_set_scroll = 0;
        break;
    default:
        return;
    }
    atomic_store(&s_state_face, (int)s_face);
    if (item != WN_ITEM_CARDS && !view_is_capture(s_view)) {
        set_view(rest_view());
    }
    face_opened();
    s_heap_log_at = lv_tick_get() + HEAP_LOG_AFTER_MS; /* "heap= min=" with the opened screen made and drawn */
}

/* The panel covers the screen: now the screen's own things are made under it, and it fades away over them. */
static void grow_open_done(lv_anim_t *a)
{
    LV_UNUSED(a);
    ESP_LOGI(TAG, "grow fps=%u", wn_fps(s_grow.frames, lv_tick_elaps(s_grow.t0)));
    row_delete_now();
    open_item(s_grow.item);
    if (s_view == VIEW_HOME) {
        apply_view(); /* nothing opened (no cards after all): home as it was */
    }
    if (s_panel == NULL) {
        s_grow.phase = GROW_IDLE;
        return;
    }
    lv_obj_move_foreground(s_panel);
    s_grow.phase = GROW_FADE;
    panel_anim(fade_anim_cb, LV_OPA_COVER, LV_OPA_TRANSP, WN_FADE_MS, lv_anim_path_linear, panel_done);
}

static void grow_open(wn_item_t item, int button)
{
    wn_row_button(s_land, button, &s_grow.from);
    s_grow.item = item;
    s_grow.phase = GROW_OPEN;
    s_grow.frames = 0;
    s_grow.t0 = lv_tick_get();
    panel_make(0);
    panel_anim(grow_anim_cb, 0, 1000, WN_GROW_MS, lv_anim_path_ease_out, grow_open_done);
}

/* Back to home from whatever is open. shrink: the panel covers the screen at once and shrinks into the button the
 * screen came from (150 ms), home showing round it. */
static void go_home(bool shrink)
{
    bool cover = shrink && s_grow.phase == GROW_IDLE && !view_is_capture(s_view) && s_view != VIEW_HOME &&
                 !atomic_load(&s_screen_off);

    panel_delete();
    row_delete_now();
    atomic_store(&s_cards_wanted, false);
    s_cards_open = false;
    s_settings = SET_NONE;
    s_face = WS_FACE_HOME;
    atomic_store(&s_state_face, (int)WS_FACE_HOME);
    view_t rest = rest_view(); /* home, or the ask's own card while one is on (0.6.8) */
    if (s_view == rest) {
        apply_view();
    } else if (!view_is_capture(s_view)) {
        set_view(rest); /* a capture's picture leaves by itself, to home */
    }
    if (cover) {
        origin_rect(&s_grow.from);
        s_grow.phase = GROW_SHRINK;
        panel_make(1000);
        panel_anim(grow_anim_cb, 1000, 0, WN_SHRINK_MS, lv_anim_path_ease_out, panel_done);
    }
    s_origin = WN_ITEM_COUNT;
}

/* BOOT, one short press (the main task has already left out a press that began on a dark screen). */
static void do_back(void)
{
    atomic_store(&s_cards_wanted, false);
    if (s_view == VIEW_ASK_ANS) { /* 0.6.8: BOOT or PWR on the answer card: it goes, and its voice with it */
        ask_dismiss();
        return;
    }
    if (s_grow.phase == GROW_OPEN) { /* in the 200 ms of a grow: it is called off */
        panel_delete();
        row_hide(true);
        return;
    }
    switch (wn_back(nav_screen(), s_row != NULL && s_row_up)) {
    case WN_BACK_ROW:
        row_hide(true);
        break;
    case WN_BACK_HOME:
        go_home(true);
        break;
    default:
        break;
    }
}

/* A tap on one of the row's buttons. */
static void row_tap(int button)
{
    wn_item_t item = wn_row_slot(WATCH_BASICS != 0, s_row_page, button);

    if (!wn_item_shown(WATCH_BASICS != 0, item)) {
        return; /* 0.6.7: extra faces and deck cards parked; empty slot does nothing */
    }
    if (item == WN_ITEM_CARDS) {
        if (!s_cards_live) {
            return; /* nothing to study: the button is dim and stays where it is */
        }
        /* Defer opening until the main task releases any idle Wi-Fi driver RAM (<= 2 s). */
        s_origin = WN_ITEM_CARDS;
        wnet_set_cards_open(true);
        atomic_store(&s_cards_wanted, true);
        return;
    }
    if (item < WN_ITEM_COUNT) {
        atomic_store(&s_cards_wanted, false);
        grow_open(item, button);
    }
}

/* -- Settings: one object that draws the title, the five pills and the chevron (or About's lines) -- */

static void set_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);

    if (s_view == VIEW_ABOUT) {
        const char *const about[NAVUI_ABOUT_LINES] = {s_about[0], s_about[1], s_about[2], s_about[3]};

        navui_about(layer, s_land, s_w, about);
        return;
    }
    const navui_settings_t list = {
        .landscape = s_land, .w = s_w, .h = s_h, .scroll = s_set_scroll,
        .value = {NULL, s_bright_text, atomic_load(&s_voice) ? "On" : "Off", s_wifi_text,
                  atomic_load(&s_nightf) ? "On" : "Off", NULL},
    };
    navui_settings(layer, &list);
}

static void show_settings(bool on)
{
    if (!on) {
        if (s_set != NULL) {
            lv_obj_delete(s_set);
            s_set = NULL;
        }
        return;
    }
    if (s_set == NULL) {
        s_set = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(s_set);
        lv_obj_remove_flag(s_set, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(s_set, set_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    }
    lv_obj_set_pos(s_set, 0, 0);
    lv_obj_set_size(s_set, s_w, s_h); /* the picture as it is turned now */
    s_set_scroll = wn_settings_scroll(s_land, s_h, s_set_scroll);
    settings_text();
    lv_obj_invalidate(s_set);
}

/* A tap on a pill. */
static void settings_tap(int row)
{
    switch (row) {
    case WN_SET_TURN:
        s_settings = SET_TURN;
        open_turn(); /* 0.5.1's chooser; the edge she taps becomes the top, then Settings again */
        break;
    case WN_SET_BRIGHT: {
        int percent = wn_bright_next(atomic_load(&s_bright));

        atomic_store(&s_bright, percent);      /* the main task's next tick lights the screen so, */
        atomic_store(&s_bright_save, percent); /* and writes it to NVS */
        settings_text();
        lv_obj_invalidate(s_set);
        break;
    }
    case WN_SET_VOICE: { /* 0.6.8: the answer spoken on the watch's speaker (default Off) */
        bool on = !atomic_load(&s_voice);

        atomic_store(&s_voice, on);
        atomic_store(&s_voice_save, on ? 2 : 1);
        lv_obj_invalidate(s_set);
        break;
    }
    case WN_SET_NIGHT: {
        bool on = !atomic_load(&s_nightf);

        atomic_store(&s_nightf, on);
        atomic_store(&s_nightf_save, on ? 2 : 1);
        lv_obj_invalidate(s_set);
        break;
    }
    case WN_SET_ABOUT:
        s_settings = SET_ABOUT;
        set_view(VIEW_ABOUT);
        break;
    default: /* Wi-Fi: read-only (pairing stays on the cable) */
        break;
    }
}

/* -- the touch -- */

/* A swipe on home, at the moment it is one: the row comes up, goes away or turns its page. */
static void home_swipe(wn_gesture_t g)
{
    if (g == WN_G_NONE || s_touch_acted || s_touch_mode != TOUCH_HOME || s_view != VIEW_HOME ||
        s_grow.phase != GROW_IDLE) {
        return;
    }
    switch (wn_row_gesture(s_row != NULL && s_row_up, s_press_on_row, g)) {
    case WN_ROW_SHOW:
        row_show();
        break;
    case WN_ROW_HIDE:
        row_hide(true);
        break;
    case WN_ROW_PAGE:
#if WATCH_BASICS
        return; /* 0.6.7: pinned to Settings' page, no page swipes */
#else
        s_row_page = wn_row_page_after(s_row_page, g);
        lv_obj_invalidate(s_row);
        break;
#endif
    default:
        return;
    }
    s_touch_acted = true;
}

/* Every touch starts here (LVGL sends it when the finger lands). A screen touch never records (BOOT is the record
 * button). It is the tap for the cards, the faces and "Turn screen": only where the finger landed. Home and Settings
 * wait for the finger to move or lift (pressing_cb, released_cb): there a touch may be a swipe. */
static void pressed_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p = {0, 0};
    uint32_t now = lv_tick_get();

    LV_UNUSED(e);
    if (indev == NULL) {
        return;
    }
    lv_indev_get_point(indev, &p);
    wn_touch_begin(&s_touch, p.x, p.y, now);
    /* 0.6.1 diag (12-05 field report: row buttons not responding): one line per touch, so a cable log shows the real cause */
    ESP_LOGI(TAG, "touch down x=%d y=%d view=%d grow=%d row=%d row_p=%d set=%d rot=%d off=%d guard=%u",
             (int)p.x, (int)p.y, (int)s_view, (int)s_grow.phase, s_row != NULL, (int)s_row_p, (int)s_settings, (int)s_rot,
             (int)atomic_load(&s_screen_off), (unsigned)(now - s_tap_last));
    s_touch_mode = TOUCH_NONE;
    s_touch_acted = false;
    s_press = PRESS_NONE;
    if (s_grow.phase != GROW_IDLE) {
        return; /* a panel is on its way: this touch is nothing */
    }
    bool on_row = s_view == VIEW_HOME && s_row != NULL && wn_row_zone(s_land, p.x, p.y, s_w, s_h);
    bool face_view = s_view == VIEW_SUN || s_view == VIEW_GLANCE || s_view == VIEW_CREW || s_view == VIEW_DAY;
    if (atomic_load(&s_screen_off) || now - s_tap_last < TAP_GUARD_MS) {
        return; /* the first touch on a dark screen only wakes it */
    }
    s_row_touch_at = now;
    if (s_view == VIEW_ASK_ANS) { /* 0.6.8: a tap anywhere on the answer card: it goes (and its voice) */
        s_tap_last = now;
        ask_dismiss();
        return;
    }
    if (face_view) {
        int moon = s_view == VIEW_CREW && s_crew.have ? wf_moon_hit(s_land, s_crew.n, p.x, p.y) : -1;

        if (moon >= 0) {
            s_tap_last = now;
            s_crew_tapped = moon; /* a tap on a moon: its one line for 3 s (view_cb takes it away) */
            s_crew_tap_at = now;
            crew_tap_text();
            return;
        }
        if (ws_tap_turns(s_face, p.x, p.y, s_w, s_h, s_core_cx, s_core_cy, SUN_SIZE)) {
            s_tap_last = now;
            view_next(); /* a tap anywhere: on to the next face (sun -> glance -> crew -> day -> home) */
        }
        return;
    }
    if (s_view == VIEW_TURN) {
        wl_rot_t pick;

        if (wl_turn_pick(s_rot, p.x, p.y, &pick)) {
            s_tap_last = now;
            s_settings = SET_LIST;
            set_view(rest_view()); /* back to Settings, */
            if (pick != s_rot) {
                apply_rot(pick, true); /* turned */
            }
        } else {
            /* Touches off the four edge zones still reach released_cb so a back swipe leaves Turn screen;
             * released_cb ignores non-swipes on VIEW_TURN, keeping its tap rule unchanged. */
            s_touch_mode = TOUCH_SETTINGS;
        }
        return;
    }
    if (s_view == VIEW_SETTINGS || s_view == VIEW_ABOUT) {
        s_touch_mode = TOUCH_SETTINGS;
        s_set_scroll0 = s_set_scroll;
        return;
    }
    if (s_view == VIEW_HOME) {
        s_touch_mode = TOUCH_HOME;
        s_press_on_row = on_row;
        if (on_row) {
            s_press_btn = s_row_p == 1000 ? wn_row_hit(s_land, p.x, p.y, s_w, s_h) : -1; /* not mid-slide (L3) */
            if (s_press_btn >= 0 && !wn_item_shown(WATCH_BASICS != 0, wn_row_slot(WATCH_BASICS != 0, s_row_page, s_press_btn))) {
                s_press_btn = -1; /* 0.6.7: empty slot does nothing */
            }
            s_press = s_press_btn >= 0 ? PRESS_ROW : PRESS_NONE;
        } else if (ws_tap_turns(WS_FACE_HOME, p.x, p.y, s_w, s_h, s_core_cx, s_core_cy, SUN_SIZE)) {
            s_press = PRESS_CORE; /* a tap opens the big sun once settled (not a swipe); Cards open from the row only */
        }
        return;
    }
    if (!view_is_card(s_view)) {
        return;
    }
    wc_tap_t tap = wl_tap_card(s_land, s_view == VIEW_CARD_BACK, p.x, p.y, s_w, s_h);
    if (tap == WC_TAP_NONE) {
        return;
    }
    s_tap_last = now;
    if (tap == WC_TAP_HOME) {
        close_cards();
    } else if (tap == WC_TAP_FLIP) {
        flip_card();
    } else {
        grade_card(tap == WC_TAP_GOOD);
    }
}

/* The finger is down and LVGL has read where (every read): tracks swipes on home and scrolling in Settings. */
static void pressing_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p = {0, 0};
    uint32_t now = lv_tick_get();

    LV_UNUSED(e);
    if (indev == NULL) {
        return;
    }
    lv_indev_get_point(indev, &p);
    wn_gesture_t g = wn_touch_move(&s_touch, p.x, p.y, now, s_w, s_h);
    if (s_touch_mode == TOUCH_HOME) {
        s_row_touch_at = now;
        home_swipe(g);
    } else if (s_touch_mode == TOUCH_SETTINGS && s_view == VIEW_SETTINGS && s_set != NULL) {
        int scroll = wn_settings_scroll(s_land, s_h, s_set_scroll0 + s_touch.y0 - p.y);

        if (scroll != s_set_scroll) { /* the list follows the finger (when it is longer than the screen) */
            s_set_scroll = scroll;
            lv_obj_invalidate(s_set);
        }
    }
}

/* The finger lifted. On home: a still touch on the core opens the big sun, and one on a row button is that button's
 * tap. Cards open from the row only. In Settings: a pill. */
static void released_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p = {s_touch.x, s_touch.y};
    uint32_t now = lv_tick_get();
    touch_mode_t mode = s_touch_mode;
    press_t press = s_press;

    LV_UNUSED(e);
    s_touch_mode = TOUCH_NONE;
    s_press = PRESS_NONE;
    if (mode == TOUCH_NONE || s_grow.phase != GROW_IDLE) {
        ESP_LOGI(TAG, "touch up ignored mode=%d grow=%d", (int)mode, (int)s_grow.phase); /* 0.6.1 diag */
        return;
    }
    if (indev != NULL) {
        lv_indev_get_point(indev, &p);
    }
    wn_gesture_t swipe = wn_touch_move(&s_touch, p.x, p.y, now, s_w, s_h);
    wn_gesture_t g = wn_touch_end(&s_touch, now);
    s_row_touch_at = now;
    ESP_LOGI(TAG, "touch up x=%d y=%d g=%d swipe=%d press=%d mode=%d btn=%d is_press=%d ms=%u", (int)p.x, (int)p.y, (int)g,
             (int)swipe, (int)press, (int)mode, s_press_btn, (int)wn_touch_is_press(&s_touch), (unsigned)(now - s_touch.t0));
    if (mode == TOUCH_SETTINGS) {
        if (wn_back_swipe(g)) {
            s_tap_last = now;
            if (s_view == VIEW_TURN) {
                s_settings = SET_LIST;
                set_view(rest_view());
            } else if (s_view == VIEW_ABOUT) {
                s_settings = SET_LIST;
                set_view(VIEW_SETTINGS);
            } else if (s_view == VIEW_SETTINGS) {
                do_back();
            }
            return;
        }
        if (s_view == VIEW_TURN || !wn_touch_is_press(&s_touch)) {
            return;
        }
        s_tap_last = now;
        if (wn_settings_close_hit(s_land, s_touch.x0, s_touch.y0, s_view == VIEW_SETTINGS ? s_set_scroll : 0)) {
            if (s_view == VIEW_ABOUT) {
                s_settings = SET_LIST;
                set_view(VIEW_SETTINGS);
            } else if (s_view == VIEW_SETTINGS) {
                do_back();
            }
            return;
        }
        if (s_view == VIEW_ABOUT) {
            s_settings = SET_LIST;
            set_view(VIEW_SETTINGS); /* a tap anywhere on About: the list again */
        } else if (s_view == VIEW_SETTINGS) {
            settings_tap(wn_settings_hit(s_land, s_touch.x0, s_touch.y0, s_set_scroll));
        }
        return;
    }
    if (s_view != VIEW_HOME || s_face != WS_FACE_HOME) {
        return;
    }
    s_touch_mode = mode; /* for home_swipe: a swipe that is only now one */
    home_swipe(swipe);
    s_touch_mode = TOUCH_NONE;
    if (s_touch_acted) {
        return;
    }
    if (press == PRESS_ROW) {
        if (s_row != NULL && s_row_up && wn_touch_is_press(&s_touch)) {
            s_tap_last = now;
            row_tap(s_press_btn);
        }
        return;
    }
    if (press == PRESS_CORE && wn_touch_is_press(&s_touch) && !ask_gesture_owns_touch()) { /* 0.6.8: a hold is the ask's */
        s_tap_last = now;
        s_origin = WN_ITEM_COUNT;
        view_next();
    }
}

/* Tracks whether there are cards to study so the row's Cards button is lit or dim. */
static void update_cards_live(const deck_info_t *deck)
{
    static int shown = -1;
    int live = deck->have && deck->left > 0;

    if (live != shown) {
        shown = live;
        s_cards_live = live != 0;
        if (s_row != NULL) {
            lv_obj_invalidate(s_row); /* the row's Cards button is lit or dim with it */
        }
    }
}

/* What is on screen when no capture view is in front. */
static view_t rest_view(void)
{
    if (!s_cards_open && s_ask_rest != VIEW_HOME) {
        return s_ask_rest; /* 0.6.8: the ask's "Thinking..." or its answer (the cards keep their place) */
    }
    if (!s_cards_open) {
        switch (s_settings) { /* 0.6.0: Settings and its two screens are in front of the faces */
        case SET_LIST:
            return VIEW_SETTINGS;
        case SET_TURN:
            return VIEW_TURN;
        case SET_ABOUT:
            return VIEW_ABOUT;
        default:
            break;
        }
        switch (s_face) {
        case WS_FACE_SUN:
            return VIEW_SUN;
        case WS_FACE_GLANCE:
            return VIEW_GLANCE;
        case WS_FACE_CREW:
            return VIEW_CREW;
        case WS_FACE_DAY:
            return VIEW_DAY;
        default:
            return VIEW_HOME;
        }
    }
    return s_card_back ? VIEW_CARD_BACK : VIEW_CARD_FRONT;
}

/* ---- the big sun, alive, gently: a very slow turn, a breath, and a drift against burn-in ----
 * Its one timer. Everything comes from the clock, so a pause (screen off) costs nothing to catch up. The 360 px image
 * is drawn from flash; LVGL turns and zooms it a few rows at a time through one small buffer (4 screen rows of
 * RGB565 = 3280 bytes, lv_draw_sw_img.c MAX_BUF_SIZE), the same buffer the small core has always used. */
static void bigsun_cb(lv_timer_t *timer)
{
    uint32_t now = lv_tick_get();
    int dx, dy;

    ws_drift(now, &dx, &dy);
    if (dx != s_bigsun_dx || dy != s_bigsun_dy) {
        s_bigsun_dx = dx;
        s_bigsun_dy = dy;
        layout_sun();
    }
    lv_image_set_rotation(s_bigsun, ws_turn_angle(now));
    lv_image_set_scale(s_bigsun, (uint32_t)ws_breath_scale(now));
    /* A whole-screen redraw is heavy for this chip: wait long enough that drawing never takes more than two thirds
     * of the time, so the buttons, a capture and the radio always get their share. */
    lv_timer_set_period(timer, ws_frame_period(s_refr_ms));
}

static uint32_t s_perf_frames, s_perf_ms, s_perf_max, s_perf_at; /* 0.6.1 diag, LVGL task only */

/* How long each redraw takes (the display's own start and ready events), for the big sun's pace. */
static void refr_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_REFR_START) {
        s_refr_start = lv_tick_get();
    } else {
        s_refr_ms = lv_tick_elaps(s_refr_start);
        atomic_fetch_add(&s_refr_count, 1); /* 0.6.7: lets dark boot wait for the first flushed frame */
        s_perf_frames++; /* 0.6.1 diag: how busy drawing keeps the one core */
        s_perf_ms += s_refr_ms;
        if (s_refr_ms > s_perf_max) {
            s_perf_max = s_refr_ms;
        }
        if (s_grow.phase == GROW_OPEN) {
            s_grow.frames++; /* 0.6.0: the grow's real frame rate ("grow fps=") */
        }
    }
}

/* Runs in the LVGL task every 50 ms: reads the touch, picks the view from what the capture tasks report, animates. */
static void view_cb(lv_timer_t *timer)
{
    capture_view_t cap;
    deck_info_t deck;
    char buf[24];
    uint32_t now = lv_tick_get();
    lv_indev_t *touch = bsp_display_get_input_dev();

    LV_UNUSED(timer);
    if (now - s_perf_at >= 5000U) { /* 0.6.1 diag: one line every 5 s while the screen draws */
        atomic_store(&s_perf_frames_last, (unsigned)s_perf_frames);
        if (s_perf_frames != 0U) {
            ESP_LOGI(TAG, "perf frames=%u draw_ms=%u max=%u of_ms=%u view=%d rot=%d set=%d row=%d", (unsigned)s_perf_frames,
                     (unsigned)s_perf_ms, (unsigned)s_perf_max, (unsigned)(now - s_perf_at), (int)s_view, (int)s_rot,
                     (int)s_settings, s_row != NULL);
        }
        s_perf_frames = s_perf_ms = s_perf_max = 0;
        s_perf_at = now;
    }
    atomic_store(&s_touch_down, touch != NULL && lv_indev_get_state(touch) == LV_INDEV_STATE_PRESSED);
    capture_get_view(&cap);
    deck_info(&deck);
    bool screen_off = atomic_load(&s_screen_off);
    if (atomic_exchange(&s_boot_short, false)) {
        do_back(); /* 0.6.0: BOOT, one short press on a lit screen = back */
    }
    if (s_cards_open && deck.gen != s_card_gen) {
        s_cards_open = false; /* a new deck arrived under the session */
    }
    if (atomic_load(&s_cards_go)) {
        bool wanted = atomic_exchange(&s_cards_wanted, false);
        atomic_store(&s_cards_go, false);
        if (wanted) {
            s_origin = WN_ITEM_CARDS;
            open_cards();
        }
    }
    if (wnet_session_up() || link_sync_active()) {
        s_sync_seen = true; /* for Settings' Wi-Fi pill: "synced 12 min ago" */
        s_sync_at = now;
    }
    bool cards_active = s_cards_open || view_is_card(s_view);
    atomic_store(&s_cards_active, cards_active);
    wnet_set_cards_open(cards_active || atomic_load(&s_cards_wanted)); /* the cards' images need the RAM: no radio then */
    static bool wifi_shown;
    if (atomic_load(&s_night) != s_night_shown || wnet_session_up() != wifi_shown) {
        s_night_shown = atomic_load(&s_night);
        wifi_shown = wnet_session_up();
        apply_view();
    }

    /* 0.6.8: the ask. The core held on home, then her question's way to an answer (watch_ask.c decides, ask.c owns it). */
    {
        bool finger = touch != NULL && lv_indev_get_state(touch) == LV_INDEV_STATE_PRESSED;
        wa_gin_t gin = {
            .real = finger && s_touch_mode == TOUCH_HOME && s_press == PRESS_CORE && wn_touch_may_hold(&s_touch),
            .sim = ask_sim_live(),
            .ok = s_view == VIEW_HOME && s_face == WS_FACE_HOME && s_grow.phase == GROW_IDLE && !s_cards_open &&
                  s_settings == SET_NONE && !screen_off && !capture_wanted() && now - s_tap_last >= TAP_GUARD_MS,
        };
        ask_view_t av;
        bool cap_on = wsetup_paired() || link_cable_is_link();

        ask_gesture_step(&gin, &cap);
        ask_tick(&cap, link_sync_active() || wnet_session_up());
        ask_get_view(&av);
        view_t ask_rest = av.view == WA_V_THINK ? VIEW_ASK_THINK
                          : (av.view == WA_V_ANSWER || av.view == WA_V_NOANS) ? VIEW_ASK_ANS : VIEW_HOME;
        if (ask_rest != s_ask_rest) {
            s_ask_rest = ask_rest;
            s_ans_noans = av.view == WA_V_NOANS;
            if (ask_rest != VIEW_HOME && (s_settings != SET_NONE || s_face != WS_FACE_HOME)) {
                go_home(false); /* the answer comes to her, wherever she went meanwhile (not into a card session) */
            }
            if (!view_is_capture(s_view) && !view_is_card(s_view)) {
                set_view(rest_view()); /* a capture picture in front keeps its place; it leaves to rest_view() */
            }
        }
        if (cap_on != s_ask_cap_on) {
            s_ask_cap_on = cap_on;
            apply_view();
        }
    }

    /* 0.6.0: while a BOOT press may still be "back", its recording (it began at once) is not shown yet. */
    if (cap.listening && (s_view == VIEW_LISTEN || !atomic_load(&s_listen_quiet))) {
        s_seen_saved = cap.saved_seq; /* a 30 s split saved mid-hold: keep listening */
        s_seen_note = cap.note_seq;   /* 0.6.4 review: a note from the hold before is answered by this new one */
        mmss(cap.hold_ms / 1000, "", buf, sizeof(buf));
        set_text_if_changed(s_cap_title, cap.ask ? "Asking JARVIS..." : "I'm listening"); /* 0.6.8 */
        set_text_if_changed(s_cap_sub, buf);
        set_view(VIEW_LISTEN);
    } else if (cap.note_seq != s_seen_note && cap.note == CAPTURE_NOTE_LOST) {
        /* 0.6.4: "part is missing" outranks the "Got it" of the part that was kept, whichever came first */
        s_seen_note = cap.note_seq;
        s_seen_saved = cap.saved_seq;
        show_note(cap.note);
    } else if (cap.saved_seq != s_seen_saved) {
        s_seen_saved = cap.saved_seq;
        if (cap.saved_ask) {
            set_view(rest_view()); /* 0.6.8: an ask clip is not "in your notes": its next picture is "Thinking..." */
        } else if (s_view != VIEW_NOTE || s_note_shown != CAPTURE_NOTE_LOST) {
            set_text_if_changed(s_cap_sub, "Got it. It's in your notes.");
            set_view(VIEW_SAVED);
        }
    } else if (cap.note_seq != s_seen_note) {
        s_seen_note = cap.note_seq;
        show_note(cap.note);
    } else if (s_view == VIEW_LISTEN && !cap.busy) {
        set_view(rest_view()); /* released before 0.6 s: nothing kept */
    } else if ((s_view == VIEW_SAVED || s_view == VIEW_NOTE || s_view == VIEW_CARD_DONE) &&
               now - s_view_since >= NOTICE_MS) {
        set_view(rest_view());
    } else if (view_is_card(s_view) && !s_cards_open) {
        set_view(rest_view());
    } else if (s_settings != SET_NONE && screen_off) {
        go_home(false); /* Settings left alone until the screen went dark: home, nothing changed */
    }
    /* 0.6.0: the row slides away after 6 s with no touch; with the screen it just goes. */
    if (s_row != NULL && s_row_up &&
        (screen_off || wn_row_idle_hides(now - s_row_touch_at, atomic_load(&s_touch_down)))) {
        row_hide(!screen_off);
    }

    /* The big sun's timer runs only while the sun is on a lit screen (battery). */
#if WATCH_BASICS
    bool sun_runs = false; /* 0.6.7: big sun timer stays paused */
#else
    bool sun_runs = ws_anim_runs(s_view == VIEW_SUN, atomic_load(&s_screen_off));
#endif
    if (sun_runs != s_bigsun_running) {
        s_bigsun_running = sun_runs;
        if (sun_runs) {
            lv_timer_resume(s_bigsun_timer);
            lv_timer_ready(s_bigsun_timer); /* in step with the clock at once */
        } else {
            lv_timer_pause(s_bigsun_timer);
        }
    }
    if (s_bigsun_log_at != 0 && (int32_t)(now - s_bigsun_log_at) >= 0) {
        s_bigsun_log_at = 0;
        s_bigsun_logged = true;
        ESP_LOGI(TAG, "bigsun heap=%u min=%u", (unsigned)esp_get_free_heap_size(),
                 (unsigned)esp_get_minimum_free_heap_size());
    }

    if (s_heap_log_at != 0 && (int32_t)(now - s_heap_log_at) >= 0) {
        s_heap_log_at = 0;
        ESP_LOGI(TAG, "heap=%u min=%u", (unsigned)esp_get_free_heap_size(),
                 (unsigned)esp_get_minimum_free_heap_size());
    }
    if (atomic_load(&s_screen_off)) {
        return; /* nothing to draw */
    }
    /* 0.6.1 (12-05 perf line: home sideways drew ~18 frames/s = 97% of the one core, so touches and buttons starved):
     * the core's slow turn and breath step 5 times a second, not 20. 0.6.7: parked under WATCH_BASICS. */
#if !WATCH_BASICS
    static uint32_t sun_at;
    if (s_view != VIEW_SUN && s_view != VIEW_TURN && s_view != VIEW_SETTINGS && s_view != VIEW_ABOUT &&
        now - sun_at >= SUN_STEP_MS) {
        sun_at = now;
        update_sun(now); /* the small core is hidden behind the big sun */
    }
    if (s_view == VIEW_LISTEN) {
        update_rings(cap.level);
    }
#endif
    if (s_view == VIEW_CREW) {
        if (s_crew_tapped >= 0 && now - s_crew_tap_at >= WF_TAP_SHOW_MS) {
            s_crew_tapped = -1;
            crew_tap_text();
        }
        for (int i = 0; i < WF_CREW_MAX; i++) {
            if (s_crew_pulse[i] != NULL) { /* needs her: the soft ring breathes */
                lv_obj_set_style_outline_opa(s_crew_pulse[i], (lv_opa_t)(wf_pulse_opa(now) / (s_night_shown ? 2 : 1)), 0);
            }
        }
    }
    update_wait_line();
    update_cards_live(&deck);
}

static void build_sun(lv_obj_t *scr)
{
    s_arc = lv_arc_create(scr);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_arc, ARC_SIZE, ARC_SIZE);
    lv_arc_set_bg_angles(s_arc, 170, 10); /* over the top, open at the bottom */
    lv_arc_set_range(s_arc, 0, 100);
    lv_arc_set_value(s_arc, 0);
    lv_obj_set_style_arc_width(s_arc, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(COLOR_ARC_DIM), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(COLOR_ARC), LV_PART_INDICATOR);

    for (int i = 0; i < RING_COUNT; i++) {
        lv_obj_t *ring = lv_obj_create(scr);
        lv_obj_remove_style_all(ring);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(COLOR_ARC), 0);
        lv_obj_set_style_border_opa(ring, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(ring, LV_OBJ_FLAG_HIDDEN);
        s_rings[i] = ring;
    }

    s_sun = lv_image_create(scr);
    lv_image_set_src(s_sun, &sun_img);

    lv_obj_set_style_image_recolor(s_sun, lv_color_hex(COLOR_EMBER), 0); /* used at night only (apply_view) */
}

/* 0.5.0: the big sun and its small time. No allocation grows with the image: the object points at the const array. */
static void build_bigsun(lv_obj_t *scr)
{
    s_bigsun = lv_image_create(scr);
    lv_image_set_src(s_bigsun, &bigsun_img);
    lv_obj_set_style_image_recolor(s_bigsun, lv_color_hex(WS_COLOR_EMBER), 0); /* used at night only (apply_view) */
    lv_obj_add_flag(s_bigsun, LV_OBJ_FLAG_HIDDEN);

    s_bigsun_time = make_label(scr, &lv_font_montserrat_28, WS_COLOR_TIME, "--:--");
    lv_obj_set_style_text_letter_space(s_bigsun_time, 1, 0);
    lv_obj_add_flag(s_bigsun_time, LV_OBJ_FLAG_HIDDEN);

    s_bigsun_timer = lv_timer_create(bigsun_cb, WS_FRAME_MS, NULL);
    lv_timer_pause(s_bigsun_timer); /* view_cb lets it run while the sun is on a lit screen */
    lv_display_add_event_cb(lv_display_get_default(), refr_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(lv_display_get_default(), refr_cb, LV_EVENT_REFR_READY, NULL);
}

/* A tiny Wi-Fi sign by the battery arc: two arcs over a dot. Hidden unless a session with the Mac is up. */
static void build_wifi_glyph(lv_obj_t *scr)
{
    static const int32_t size[2] = {22, 12};

    for (int i = 0; i < 2; i++) {
        lv_obj_t *arc = lv_arc_create(scr);
        lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
        lv_obj_remove_style(arc, NULL, LV_PART_INDICATOR);
        lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(arc, size[i], size[i]);
        lv_arc_set_bg_angles(arc, 225, 315);
        lv_obj_set_style_arc_width(arc, 2, LV_PART_MAIN);
        lv_obj_set_style_arc_color(arc, lv_color_hex(COLOR_ARC), LV_PART_MAIN);
        lv_obj_add_flag(arc, LV_OBJ_FLAG_HIDDEN);
        s_wifi_glyph[i] = arc;
    }
    lv_obj_t *dot = lv_obj_create(scr);
    lv_obj_remove_style_all(dot);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(dot, 3, 3);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(COLOR_ARC), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
    s_wifi_glyph[2] = dot;
}

static lv_obj_t *make_card_image(lv_obj_t *scr, uint32_t color)
{
    lv_obj_t *img = lv_image_create(scr);

    /* The files are alpha only (A8): this colour is the text's colour. */
    lv_obj_set_style_image_recolor(img, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
    return img;
}

/* A soft button as in the mockup. It is only a picture: the touch target is its whole half of the bottom 30%. */
static lv_obj_t *make_card_button(lv_obj_t *scr, const char *text, bool filled)
{
    lv_obj_t *btn = lv_obj_create(scr);

    lv_obj_remove_style_all(btn);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(btn, CARD_BUTTON_W, CARD_BUTTON_H);
    lv_obj_set_style_radius(btn, 30, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(filled ? COLOR_GOOD_BG : COLOR_AGAIN_BG), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    if (!filled) {
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(COLOR_AGAIN_EDGE), 0);
    }
    lv_obj_t *label = make_label(btn, &lv_font_montserrat_20, filled ? COLOR_CHECK_FG : COLOR_TIME, text);
    lv_obj_center(label);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
    return btn;
}

static void build_cards(lv_obj_t *scr)
{
    s_img_w = make_card_image(scr, COLOR_WORD);
    s_img_r = make_card_image(scr, COLOR_WORD);
    s_img_m = make_card_image(scr, COLOR_MEANING);

    s_flip_label = make_label(scr, &lv_font_montserrat_20, COLOR_DATE, "Tap to flip");
    lv_obj_align(s_flip_label, LV_ALIGN_TOP_MID, 0, 398);
    lv_obj_add_flag(s_flip_label, LV_OBJ_FLAG_HIDDEN);

    s_btn_again = make_card_button(scr, "Again", false);
    s_btn_good = make_card_button(scr, "Good", true);

    s_done_title = make_label(scr, &lv_font_montserrat_28, COLOR_TIME, "Done for today");
    lv_obj_add_flag(s_done_title, LV_OBJ_FLAG_HIDDEN);
}

/* 0.5.1: the Calm glance's own things (the core, the time and the date are home's, moved). Each line is a tiny icon
 * from the font's symbols and its text; text that does not fit its rows ends in dots. */
static void build_glance(lv_obj_t *scr)
{
    static const char *const icon[WL_LINE_COUNT] = {LV_SYMBOL_BELL, LV_SYMBOL_TINT, LV_SYMBOL_HOME, "\xE2\x80\xA2",
                                                    LV_SYMBOL_CHARGE};

    for (int i = 0; i < WL_LINE_COUNT; i++) {
        s_gl_icon[i] = make_label(scr, &lv_font_montserrat_14, COLOR_DATE, icon[i]);
        lv_obj_add_flag(s_gl_icon[i], LV_OBJ_FLAG_HIDDEN);
        s_gl_text[i] = make_label(scr, &lv_font_montserrat_20, COLOR_TIME, "");
        lv_label_set_long_mode(s_gl_text[i], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_add_flag(s_gl_text[i], LV_OBJ_FLAG_HIDDEN);
    }
    for (int i = 0; i < 3; i++) {
        s_gl_rule[i] = make_rule(scr, 1, 1, 0);
        lv_obj_add_flag(s_gl_rule[i], LV_OBJ_FLAG_HIDDEN);
    }
    s_gl_stale = make_label(scr, &lv_font_montserrat_14, COLOR_STALE, "\xE2\x80\xA2");
    lv_obj_add_flag(s_gl_stale, LV_OBJ_FLAG_HIDDEN);
}

static void build_screen(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    build_sun(scr);
    build_bigsun(scr);
    build_wifi_glyph(scr);

    s_brand = make_label(scr, &lv_font_montserrat_14, COLOR_DATE, "JARVIS");
    lv_obj_set_style_text_letter_space(s_brand, 5, 0);
    lv_obj_align(s_brand, LV_ALIGN_TOP_MID, 0, 22);

    s_time_label = make_label(scr, &lv_font_montserrat_48, COLOR_TIME, "--:--");
    lv_obj_set_style_text_letter_space(s_time_label, 2, 0);
    lv_obj_align(s_time_label, LV_ALIGN_TOP_MID, 0, 258);

    s_date_label = make_label(scr, &lv_font_montserrat_20, COLOR_DATE, "");
    lv_obj_set_style_text_letter_space(s_date_label, 3, 0);
    lv_obj_align(s_date_label, LV_ALIGN_TOP_MID, 0, 326);

    s_battery_label = make_label(scr, &lv_font_montserrat_14, COLOR_QUIET, "");
    lv_obj_align(s_battery_label, LV_ALIGN_TOP_MID, 0, 357);

    s_wait_label = make_label(scr, &lv_font_montserrat_14, COLOR_ARC, "");
    lv_obj_align(s_wait_label, LV_ALIGN_TOP_MID, 0, 378);

    /* The capture views (Listening / Saved / a short notice) use their own labels in the same places. */
    s_cap_title = make_label(scr, &lv_font_montserrat_28, COLOR_TIME, "");
    s_cap_sub = make_label(scr, &lv_font_montserrat_20, COLOR_DATE, "");
    lv_obj_add_flag(s_cap_title, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_cap_sub, LV_OBJ_FLAG_HIDDEN);

    /* 0.6.8: "hold to ask" under home's core, and the answer card's text (both hidden until they are wanted). */
    s_ask_cap = make_label(scr, &lv_font_montserrat_14, COLOR_QUIET, "hold to ask");
    lv_obj_add_flag(s_ask_cap, LV_OBJ_FLAG_HIDDEN);
    s_ans_label = make_label(scr, &lv_font_montserrat_20, COLOR_TIME, "");
    lv_label_set_long_mode(s_ans_label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(s_ans_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(s_ans_label, LV_OBJ_FLAG_HIDDEN);

    /* Sideways card back's two rules (Again | Good). Home no longer draws Capture | Cards (0.6.3). */
    s_band[0] = make_rule(scr, 262, 1, 0);
    s_band[1] = make_rule(scr, 1, 30, 420);

    build_cards(scr);
    build_glance(scr);
    lv_obj_add_event_cb(scr, pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, pressing_cb, LV_EVENT_PRESSING, NULL); /* 0.6.0: where the finger goes (swipes) */
    lv_obj_add_event_cb(scr, released_cb, LV_EVENT_RELEASED, NULL);
    lv_timer_create(view_cb, VIEW_PERIOD_MS, NULL);
    apply_view(); /* everything to its place for this orientation */
}

/* The glance's lines from the Mac's last payload (store.c keeps it), and whether they are older than 3 h by the
 * watch's own clock. Called under the display lock, once a second. */
static void refresh_glance(const watch_status_t *st)
{
    static uint32_t seq_shown;
    uint32_t seq = store_glance_seq();
    bool changed = false;
    char buf[WG_SHOW_MAX];

    if (seq != seq_shown) {
        seq_shown = seq;
        store_glance_get(&s_glance);
        const char *field[WL_LINE_COUNT] = {s_glance.next, s_glance.wx, s_glance.room, NULL, s_glance.note};
        for (int i = 0; i < WL_LINE_COUNT; i++) {
            if (i == WL_LINE_NEEDS) {
                wg_needs_text(s_glance.needs, buf, sizeof(buf));
            } else {
                wg_show_text(field[i], buf, sizeof(buf));
            }
            s_gl_has[i] = s_glance.have && buf[0] != '\0';
            set_text_if_changed(s_gl_text[i], buf);
        }
        changed = true;
    }
    /* The RTC keeps local time: UTC = local - the offset the Mac's TIME line gave. */
    bool stale = wg_stale(st->time.valid, watch_time_to_epoch(&st->time) - (int64_t)store_offset_min() * 60, s_glance.at);
    if (stale != s_glance_stale) {
        s_glance_stale = stale;
        changed = true;
    }
    if (changed && s_view == VIEW_GLANCE) {
        apply_view();
    }
}

/* 0.5.2: the crew and the day from the Mac's last lines (store.c keeps them in RAM), their stale rules by the
 * watch's own clock, and the minute the day's arc is at. Called under the display lock, once a second. */
static void refresh_faces(const watch_status_t *st)
{
    static uint32_t crew_seq;
    static uint32_t day_seq;
    int64_t local = watch_time_to_epoch(&st->time);
    int off_min = store_offset_min();
    bool changed = false;
    uint32_t seq = store_crew_seq();

    if (seq != crew_seq) {
        crew_seq = seq;
        store_crew_get(&s_crew);
        s_crew_tapped = -1; /* the moons may have moved */
        changed = true;
    }
    bool stale = wf_crew_stale(st->time.valid, local - (int64_t)off_min * 60, s_crew.at);
    if (stale != s_crew_stale) {
        s_crew_stale = stale;
        changed = true;
    }
    if (changed && s_view == VIEW_CREW) {
        apply_view();
    }

    changed = false;
    seq = store_day_seq();
    if (seq != day_seq) {
        day_seq = seq;
        store_day_get(&s_day);
        changed = true;
    }
    stale = wf_day_stale(st->time.valid, local, s_day.at, off_min);
    if (stale != s_day_stale) {
        s_day_stale = stale;
        changed = true;
    }
    int min = watch_time_local_min(&st->time);
    if (min != s_day_min) {
        s_day_min = min; /* the core moves along the arc, "SUNSET IN" counts down */
        changed = true;
    }
    if (changed && s_view == VIEW_DAY) {
        apply_view();
    }
}

/* 0.6.0: Settings' small words (the Wi-Fi pill's age moves on) and About's four lines. Called under the display
 * lock by the main task, once a second while Settings is open (the storage is asked here, not on the LVGL task). */
static void refresh_settings(const watch_status_t *st)
{
    char was_wifi[WN_TEXT_MAX];
    char was_about[NAVUI_ABOUT_LINES][WN_TEXT_MAX];
    unsigned clips = store_clip_count();

    memcpy(was_wifi, s_wifi_text, sizeof(was_wifi));
    memcpy(was_about, s_about, sizeof(was_about));
    settings_text();
    snprintf(s_about[0], sizeof(s_about[0]), "Firmware %s", WATCH_FW_VERSION);
    snprintf(s_about[1], sizeof(s_about[1]), clips == 1 ? "%u clip waiting" : "%u clips waiting", clips);
    if (store_ready()) {
        wn_storage_text(store_free_bytes(), s_about[2], sizeof(s_about[2]));
    } else {
        snprintf(s_about[2], sizeof(s_about[2]), "Storage not ready");
    }
    if (st->pmu_ok) {
        wn_battery_text(st->pmu.present, st->pmu.adc_on, st->pmu.chg == 1, (int)st->pmu.vbat_mv, s_about[3],
                        sizeof(s_about[3]));
    } else {
        snprintf(s_about[3], sizeof(s_about[3]), "Battery unknown");
    }
    if (s_set != NULL && (memcmp(was_wifi, s_wifi_text, sizeof(was_wifi)) != 0 ||
                          memcmp(was_about, s_about, sizeof(was_about)) != 0)) {
        lv_obj_invalidate(s_set);
    }
}

static void show_status(const watch_status_t *st)
{
    char buf[40];
    bool battery = st->pmu_ok && st->pmu.present;

    if (!bsp_display_lock(0)) {
        return;
    }
    refresh_glance(st);
    refresh_faces(st);
    if (s_settings != SET_NONE || s_about[0][0] == '\0') {
        refresh_settings(st); /* 0.6.0: the words on Settings' pills and About's lines */
    }
    /* 0.6.0: the night face is a setting (off = no ember face; the screen's own rules do not change). */
    bool is_night = st->clock.night;
    atomic_store(&s_night, wn_night_face(is_night, (int32_t)(now_ms() - s_day_until) < 0, atomic_load(&s_nightf)));
    /* 0.6.6: stay quiet across 21:30..07:00 (is_night, not s_night, so pressing BOOT at night never un-mutes release). */
    capture_set_quiet(watch_sound_quiet(is_night, false));
    atomic_store(&s_clock_night, is_night); /* 0.6.8: the voice's own night rule, the clock alone */
    watch_time_text(&st->time, buf, sizeof(buf));
    set_text_if_changed(s_time_label, buf);
    set_text_if_changed(s_bigsun_time, buf);
    watch_date_text(&st->time, buf, sizeof(buf));
    set_text_if_changed(s_date_label, buf);

    if (st->pmu_ok) {
        watch_battery_screen_text(&st->pmu, buf, sizeof(buf));
        if (battery && st->pmu.chg == 1) { /* 01H[6:5] == 1: current is flowing into the cell */
            strlcat(buf, "  charging", sizeof(buf));
        }
    } else {
        snprintf(buf, sizeof(buf), "battery: unknown");
    }
    set_text_if_changed(s_battery_label, buf);

    /* No gauge is proven on this board: the arc is all bright (battery) or all dim (none), never a level. */
    if (lv_arc_get_value(s_arc) != (battery ? 100 : 0)) {
        lv_arc_set_value(s_arc, battery ? 100 : 0);
    }
    bsp_display_unlock();
}

static void read_status(watch_status_t *st)
{
    rtc_pcf85063_read(&st->time);
    wn_clock_step(&st->clock, st->time.valid, wc_is_night(st->time.valid, watch_time_local_min(&st->time)));
    st->pmu_ok = pmu_read_status(&st->pmu);
    /* The radio policy's view of the power: USB (AXP 00H bit 5) and the cell's voltage when it can be read. */
    wnet_set_power(st->pmu_ok && st->pmu.vbus, st->pmu_ok && st->pmu.present && st->pmu.adc_on,
                   (int)st->pmu.vbat_mv);
    link_set_usb(st->pmu_ok && st->pmu.vbus); /* 0.6.5: the cable's watchdog and "is the cable a link" */
}

static void log_battery(const watch_status_t *st)
{
    char buf[32];

    if (st->pmu_ok) {
        watch_battery_log_text(&st->pmu, buf, sizeof(buf));
    } else {
        snprintf(buf, sizeof(buf), "unknown (pmu read failed)");
    }
    ESP_LOGI(TAG, "BATTERY %s", buf);
}

static const char *rtc_text(const watch_status_t *st)
{
    return st->time.valid ? "valid" : "invalid";
}

static void log_ready(const watch_status_t *st)
{
    ESP_LOGI(TAG, "READY fw=%s chip=%s rtc=%s bat=%d chg=%d clips=%u free=%lu boot=%lu reset=%s",
             esp_app_get_description()->version, CONFIG_IDF_TARGET, rtc_text(st), st->pmu.present ? 1 : 0,
             (int)st->pmu.chg, store_clip_count(), store_free_bytes(), (unsigned long)store_boot(),
             watch_proto_reset_word(atomic_load(&s_reset_reason)));
    log_battery(st);
}

static void log_heartbeat(const watch_status_t *st)
{
    ESP_LOGI(TAG, "HB up=%u rtc=%s bat=%d chg=%d heap=%u min=%u clips=%u",
             (unsigned)(esp_timer_get_time() / 1000000), rtc_text(st), st->pmu.present ? 1 : 0, (int)st->pmu.chg,
             (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(), store_clip_count());
    log_battery(st);
}

/* ---- power: the shared AXP2101 setup. The cell is always the 200 mAh one (100 mA), safe for either of hers. ---- */

static void apply_power(const watch_status_t *st, bool force)
{
    static const axp_io_t io = {.rd = pmu_reg_read, .wr = pmu_reg_write, .ctx = NULL};
    static bool applied;
    static bool applied_allow;
    static axp_report_t report;
    static char line[400];
    bool allow = axp_charge_allowed(AXP_CHG_AUTO, st->time.valid, watch_time_local_min(&st->time));

    if (!force && applied && allow == applied_allow) {
        return;
    }
    applied = axp2101_cfg_apply(&io, AXP_CELL_EHAO_302530_200, allow, &report) == AXP_OK; /* a failure is tried again */
    applied_allow = allow;
    axp2101_cfg_line(&report, line, sizeof(line));
    ESP_LOGI(TAG, "%s", line);
}

/* ---- the screen's light and the two ways to hold-to-talk ---- */

static backlight_t s_backlight = BACKLIGHT_ON;

static void set_backlight(backlight_t level, bool rtc_valid)
{
    bool night = atomic_load(&s_night);
    int bright = atomic_load(&s_bright); /* 0.6.0: Settings' brightness (40 / 60 / 80 / 100 %) */
    /* 0.6.7: compare applied panel percent against s_bright_now (not inputs), keeping the 60% cap while RTC invalid. */
    int pct = wn_backlight_percent(level == BACKLIGHT_OFF, level == BACKLIGHT_DIM, rtc_valid, night, bright,
                                   BRIGHTNESS_DIM_PERCENT, BRIGHTNESS_NIGHT_PERCENT);

    if (level == s_backlight && (level == BACKLIGHT_OFF || pct == atomic_load(&s_bright_now))) {
        return;
    }
    /* Under the display lock: the panel's command bus is shared with the LVGL task's drawing. */
    bsp_display_lock(0);
    if (level == BACKLIGHT_OFF) {
        bsp_display_backlight_off();
    } else {
        bsp_display_brightness_set(pct);
    }
    bsp_display_unlock();
    s_backlight = level;
    atomic_store(&s_bright_now, pct);
    atomic_store(&s_state_screen, (int)level);
    atomic_store(&s_screen_off, level == BACKLIGHT_OFF);
}

static void boot_button_init(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&cfg);
}

bool capture_boot_down(void)
{
    return gpio_get_level(BOOT_BUTTON_GPIO) == 0;
}

/* Debounced (watch_nav.c wn_btn_step: down after two equal reads; 0.6.4 TEST HUNK: up only after
 * WN_BTN_RELEASE_READS "released" reads in a row), and ignored until it has been seen released once after boot.
 * The "released" reads it bridged mid-hold go to the capture, which puts them in the hold's record. */
static bool boot_button_held(void)
{
    static wn_btn_t btn;
    bool phys = capture_boot_down();
    bool sim = false;

    /* 0.6.7: WATCH1 TEST PRESS ORs into the same raw input path as the physical BOOT GPIO. */
    if (atomic_load(&s_test_press_active)) {
        if ((int32_t)(now_ms() - atomic_load(&s_test_press_until_ms)) < 0) {
            sim = true;
        } else {
            atomic_store(&s_test_press_active, false);
        }
    }
    /* 0.6.7: report live simulated injection and physical GPIO to capture before wn_btn_step/capture_set_want. */
    capture_set_test_input(sim || ask_sim_live(), phys || ask_real_down()); /* 0.6.8: the core's hold counts the same way */
    bool held = wn_btn_step(&btn, phys || sim);

    capture_set_blips(btn.blips);
    return held;
}

/* 0.6.7: USB-only test mode getters/trigger (called from the link task; atomics only, never calls LVGL). */
void watch_get_test_state(watch_test_state_t *out)
{
    int scr = atomic_load(&s_state_screen);

    out->view = atomic_load(&s_state_view);
    out->face = atomic_load(&s_state_face);
    out->bright = atomic_load(&s_bright_now);
    out->night = atomic_load(&s_night);
    out->reset_reason = atomic_load(&s_reset_reason);
    out->frames5s = atomic_load(&s_perf_frames_last);
    out->screen = scr == BACKLIGHT_OFF ? "off" : (scr == BACKLIGHT_DIM ? "dim" : "on");
    out->voice = atomic_load(&s_voice);
    out->ask = ask_state_word();
}

bool watch_test_press(uint32_t ms)
{
    capture_view_t cap;

    capture_get_view(&cap);
    if (atomic_load(&s_test_press_active) || gpio_get_level(BOOT_BUTTON_GPIO) == 0 || capture_wanted() || cap.busy) {
        return false;
    }
    /* 0.6.7: set deadline then active; boot_button_held alone arms capture's live sim flag while injecting. */
    atomic_store(&s_test_press_until_ms, (unsigned)(now_ms() + ms));
    atomic_store(&s_test_press_active, true);
    return true;
}

/* 0.6.8: WATCH1 TEST ASK. Only from home on a lit screen with nothing going on (the gesture's own rule for an ask);
 * ask.c injects the hold, the gesture path and the capture do the rest. */
bool watch_test_ask(uint32_t ms)
{
    capture_view_t cap;

    capture_get_view(&cap);
    if (atomic_load(&s_test_press_active) || gpio_get_level(BOOT_BUTTON_GPIO) == 0 || capture_wanted() || cap.busy ||
        atomic_load(&s_touch_down) || atomic_load(&s_state_view) != (int)VIEW_HOME || atomic_load(&s_screen_off)) {
        return false;
    }
    return ask_test_hold(ms);
}

bool watch_test_play(void)
{
    return ask_test_play();
}

/* Main task only: before LVGL allocates card images, release any idle Wi-Fi driver RAM (or wait up to 2 s for a
 * busy radio to stop), then signal view_cb via s_cards_go. */
static void cards_prepare_step(uint32_t now)
{
    static bool waiting;
    static uint32_t wait_since;

    if (!atomic_load(&s_cards_wanted) || atomic_load(&s_cards_go)) {
        waiting = false;
        if (atomic_load(&s_cards_active) && wnet_driver_inited() && wnet_radio_down()) {
            wnet_release_ram();
        }
        return;
    }
    if (!waiting) {
        waiting = true;
        wait_since = now;
    }
    if (wnet_radio_down()) {
        if (wnet_driver_inited()) {
            wnet_release_ram();
            if (!wnet_driver_inited()) {
                ESP_LOGI(TAG, "cards: radio released first");
                waiting = false;
                atomic_store(&s_cards_go, true);
                return;
            }
        } else {
            waiting = false;
            atomic_store(&s_cards_go, true);
            return;
        }
    }
    if ((uint32_t)(now - wait_since) >= CARDS_WAIT_MS) {
        waiting = false;
        atomic_store(&s_cards_go, true);
    }
}

/* Every 20 ms. 0.6.3: BOOT is the only record button (talk at once, even dark); a screen touch wakes and navigates
 * but never records. PWR short press is Back (or wake on a dark screen). */
static void input_step(const watch_status_t *st, uint32_t now)
{
    static uint32_t last_activity;
    static wn_pwr_t pwr;
    static bool pwr_en_done;
    static uint32_t pwr_next;
    capture_view_t cap;
    bool touch = atomic_load(&s_touch_down);
    bool boot = boot_button_held();

    capture_get_view(&cap);
    atomic_store(&s_listen_quiet, false);

    /* 0.6.1: the PWR side button (AXP2101 POWERON short press) is Back (or wake on a dark screen). */
    if (pwr_next == 0 || (int32_t)(now - pwr_next) >= 0) {
        pwr_next = now + WN_PWR_POLL_MS;
        if (!pwr_en_done) {
            uint8_t en = 0;
            if (pmu_reg_read(NULL, WN_PWR_IRQ_EN1, &en) == 0) {
                if ((en & WN_PWR_SHORT) != 0u ||
                    pmu_reg_write(NULL, WN_PWR_IRQ_EN1, (uint8_t)(en | WN_PWR_SHORT)) == 0) {
                    pwr_en_done = true;
                }
            }
        }
        uint8_t v = 0;
        if (pmu_reg_read(NULL, WN_PWR_IRQ_ST1, &v) == 0) {
            if ((v & WN_PWR_SHORT) == 0u || pmu_reg_write(NULL, WN_PWR_IRQ_ST1, WN_PWR_SHORT) == 0) {
                if (wn_pwr_status(&pwr, v)) {
                    ESP_LOGI(TAG, "pwr tap n=%u", (unsigned)pwr.taps);
                    last_activity = now;
                    s_day_until = now + NIGHT_PEEK_MS;
                    if (wn_boot_release(0, s_backlight == BACKLIGHT_OFF, false) == WN_BOOT_BACK) {
                        atomic_store(&s_boot_short, true);
                    }
                }
            }
        }
    }
    /* 0.6.8: the core held on home asks (the same capture as BOOT; the clip says ask=1 voice=<0|1>). The voice flag is
     * decided when the ask begins; capture latches it with the hold, so it is set before the want goes up. */
    static bool ask_was;
    static bool ask_voice;
    bool ask_on = ask_want();

    ask_set_env(atomic_load(&s_voice), atomic_load(&s_clock_night), false);
    if (ask_on && !ask_was) {
        ask_voice = wa_voice_flag(atomic_load(&s_voice), atomic_load(&s_clock_night), false);
    }
    ask_was = ask_on;
    capture_set_ask(ask_on && !boot, ask_voice);
    /* 0.6.3: BOOT records everywhere (eyes-free capture); screen touches never record. The core's hold is the one
     * exception, and only after 0.6 s (watch_ask.c). */
    capture_set_want(wn_capture_want(boot, ask_on, false));

    if (touch || boot || cap.busy || ask_attention() || last_activity == 0) {
        last_activity = now;
    }
    if (touch || boot) {
        s_day_until = now + NIGHT_PEEK_MS;
    }
    /* On USB power (AXP 00H bit 5), or when the PMU cannot be asked, the screen stays on. */
    bool usb = !st->pmu_ok || st->pmu.vbus;
    uint32_t idle = now - last_activity;
    set_backlight((usb || idle < DIM_AFTER_MS) ? BACKLIGHT_ON : (idle < OFF_AFTER_MS ? BACKLIGHT_DIM : BACKLIGHT_OFF),
                  st->clock.valid);
    cards_prepare_step(now);
#if MAIN_USB_RELEASES_WIFI
    /* >>> TEST HUNK 0.6.5, a hypothesis, not a proven cause: the cable went dead on the first plug-in that found the
     * Wi-Fi driver initialised (0.6.3 keeps it for the whole boot; before 0.6.3 it was gone after every sync and a
     * re-plug answered). While the cable is the link no Wi-Fi starts anyway, so the idle driver is released, by the
     * same guarded path the cards use (only after STA_STOP, only with no radio task): the watch is then in the state
     * every earlier firmware was in on the cable, and ~50 KB of heap is free while it sits there. */
    if (link_cable_is_link() && wnet_driver_inited() && wnet_radio_down()) {
        wnet_release_ram();
    }
#endif
}

/* The first mount formats the clip storage, which takes minutes: it runs beside the clock, not before it. */
static void storage_task(void *arg)
{
    (void)arg;
    bool ok = store_mount();
    if (ok) {
        deck_start(); /* the cards live on the same storage */
    }
    atomic_store(&s_storage, ok ? STORAGE_OK : STORAGE_FAILED);
    vTaskDelete(NULL);
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* 0.6.6 (MOCHI's board-family find): the BSP hardcodes buff_dma=false, and ESP32-C6 allows RTC fast memory as heap,
 * so LVGL's draw buffer may not be DMA-capable (forcing SPI to malloc a bounce buffer on every flush). Check once
 * right after bsp_display_start(); if not DMA-capable, install one internal DMA-capable replacement of the same size
 * under the LVGL port lock while keeping the render mode and the BSP's rotation buffer behaviour. */
#define WATCH_LVBUF_SWAP 0
static void check_lvgl_draw_buf(lv_display_t *disp)
{
    uint32_t heap_before = (uint32_t)esp_get_free_heap_size();

    if (!bsp_display_lock(0)) {
        return;
    }
    lv_draw_buf_t *buf = disp->buf_1 != NULL ? disp->buf_1 : lv_display_get_buf_active(disp);
    if (buf == NULL || buf->data == NULL) {
        bsp_display_unlock();
        ESP_LOGW(TAG, "lvbuf missing");
        return;
    }
    void *old_raw = buf->unaligned_data != NULL ? buf->unaligned_data : (void *)buf->data;
    uint32_t align_pad = (buf->unaligned_data != NULL && (const uint8_t *)buf->data >= (const uint8_t *)buf->unaligned_data)
                             ? (uint32_t)((const uint8_t *)buf->data - (const uint8_t *)buf->unaligned_data)
                             : 0u;
    uint32_t size = buf->data_size + align_pad;
    bool is_dma = esp_ptr_dma_capable(buf->data);
    bool is_int = esp_ptr_internal(buf->data);
    lv_display_render_mode_t mode = disp->render_mode;
    void *buf2_raw = NULL;
    if (disp->buf_2 != NULL) {
        buf2_raw = disp->buf_2->unaligned_data != NULL ? disp->buf_2->unaligned_data : (void *)disp->buf_2->data;
    }

    ESP_LOGI(TAG, "lvbuf addr=%p size=%u dma=%d internal=%d heap=%u",
             (void *)buf->data, (unsigned)size, is_dma ? 1 : 0, is_int ? 1 : 0, (unsigned)heap_before);
    if (is_dma || !WATCH_LVBUF_SWAP) { /* 0.6.6: log first; the swap stays off until a boot line shows dma=0 */
        bsp_display_unlock();
        return;
    }

    void *dma_buf = heap_caps_malloc(size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (dma_buf == NULL) {
        bsp_display_unlock();
        ESP_LOGW(TAG, "lvbuf dma alloc failed size=%u heap=%u: keeping old buffer",
                 (unsigned)size, (unsigned)esp_get_free_heap_size());
        return;
    }

    lv_display_set_buffers(disp, dma_buf, buf2_raw, size, mode);
    heap_caps_free(old_raw);
    lv_draw_buf_t *now_buf = disp->buf_1 != NULL ? disp->buf_1 : lv_display_get_buf_active(disp);
    void *now_addr = now_buf != NULL && now_buf->data != NULL ? (void *)now_buf->data : dma_buf;
    bsp_display_unlock();

    uint32_t heap_after = (uint32_t)esp_get_free_heap_size();
    ESP_LOGI(TAG, "lvbuf replaced addr=%p size=%u dma=%d internal=%d heap_before=%u heap_after=%u",
             now_addr, (unsigned)size, esp_ptr_dma_capable(now_addr) ? 1 : 0,
             esp_ptr_internal(now_addr) ? 1 : 0, (unsigned)heap_before, (unsigned)heap_after);
}

void app_main(void)
{
    static watch_status_t st;
    uint32_t last_status;
    uint32_t last_heartbeat;
    uint32_t last_power;
    uint32_t last_net;
    bool ready_logged = false;

    console_init(); /* first: from here every log line goes out under the console mutex */
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_log_level_set(TAG, ESP_LOG_INFO);
    int reset_reason = (int)esp_reset_reason(); /* 0.6.7: kept for READY, TEST STATE, and next Wi-Fi sync */
    atomic_store(&s_reset_reason, reset_reason);
    store_init();
    wsetup_init(); /* the Wi-Fi settings, if she has paired */
    wnet_init();   /* the radio stays off until the policy has a reason */
    deck_init();

    lv_display_t *disp = bsp_display_start();
    if (disp == NULL) {
        ESP_LOGE(TAG, "display start failed");
        return;
    }
    check_lvgl_draw_buf(disp);
    atomic_store(&s_bright, store_bright()); /* 0.6.0: Settings (NVS; never saved = 60% and the night face on) */
    atomic_store(&s_nightf, store_nightf());
    atomic_store(&s_voice, store_voice()); /* 0.6.8: Voice replies (never saved = Off) */
    /* 0.6.7: panel stays at 0 until the first real frame is flushed below (dark boot, no flash). */

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (rtc_pcf85063_init(bus) != ESP_OK) {
        ESP_LOGW(TAG, "rtc not added to the i2c bus");
    }
    if (pmu_read_init(bus) != ESP_OK) {
        ESP_LOGW(TAG, "pmu not added to the i2c bus");
    }

    bsp_display_lock(0);
    card_image_init();
    /* 0.5.1: the orientation she chose (NVS; never saved = as today), before anything is placed. */
    s_rot = wl_rot_from_saved(store_rot());
    s_land = wl_landscape(s_rot);
    wl_screen_size(s_rot, &s_w, &s_h);
    if (s_rot != WL_ROT_UP) {
        lv_display_set_rotation(lv_display_get_default(), (lv_display_rotation_t)s_rot);
    }
    ask_init(); /* 0.6.9 r3: before the screen, whose view timer calls ask_tick (the lock must exist) */
    build_screen();
    bsp_display_unlock();

    unsigned refr_before = atomic_load(&s_refr_count);
    read_status(&st);
    int boot_vbat = (st.pmu_ok && st.pmu.present && st.pmu.adc_on) ? (int)st.pmu.vbat_mv : -1;
    wnet_set_boot_info(store_boot(), reset_reason, boot_vbat);
    show_status(&st);
    bsp_display_lock(0);
    lv_obj_invalidate(lv_screen_active());
    bsp_display_unlock();
    uint32_t wait_t0 = now_ms();
    while (atomic_load(&s_refr_count) == refr_before && (uint32_t)(now_ms() - wait_t0) < 500U) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bool clock_night = wc_is_night(st.time.valid, watch_time_local_min(&st.time));
    bool nightf_on = atomic_load(&s_nightf);
    bool boot_night = st.time.valid && wn_night_face(clock_night, false, nightf_on);
    int boot_target = wn_boot_bright_target(st.time.valid, clock_night, nightf_on,
                                            atomic_load(&s_bright), BRIGHTNESS_NIGHT_PERCENT);
    uint32_t ramp_t0 = now_ms();
    for (int i = 1; i <= WN_BOOT_RAMP_STEPS; i++) {
        vTaskDelay(pdMS_TO_TICKS(WN_BOOT_RAMP_STEP_MS));
        int pct = wn_ramp_step(i, WN_BOOT_RAMP_STEPS, boot_target);
        bsp_display_lock(0);
        bsp_display_brightness_set(pct);
        bsp_display_unlock();
        atomic_store(&s_bright_now, pct);
    }
    s_backlight = BACKLIGHT_ON;
    atomic_store(&s_state_screen, (int)BACKLIGHT_ON);
    atomic_store(&s_screen_off, false);
    ESP_LOGI(TAG, "bright boot target=%d night=%d ms=%u", boot_target, boot_night ? 1 : 0,
             (unsigned)(now_ms() - ramp_t0));
    apply_power(&st, true);

    capture_init();
    ask_start(); /* 0.6.8: the player after the capture (it lends the speaker) */
    boot_button_init();
    /* 0.6.5 (12-05 boot 206: task_wdt, IDLE starved, "running: storage" at 6.2 s): mounting reads every clip's header
     * (store_mount), seconds of flash work that never blocks. At priority 1 that starved the idle task; at the idle
     * priority the two share the core tick by tick, as the first boot's format already does (store.c). */
    xTaskCreate(storage_task, "storage", 6144, NULL, tskIDLE_PRIORITY, NULL);
    link_start();

    last_status = last_heartbeat = last_power = last_net = now_ms();
    /* 0.6.1 (12-05 cable log: IDLE starved, "swdraw"/"taskLVGL" always running): the LVGL task (priority 4) draws back
     * to back and this task (1) only ran in its 1 ms gaps, so a quick BOOT press was measured long or missed. At LVGL's
     * own priority the two share the core by time slices: the buttons are read every TICK_MS again. */
    vTaskPrioritySet(NULL, 4);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        uint32_t now = now_ms();
        input_step(&st, now);
        int rot_save = atomic_exchange(&s_rot_save, 0);
        if (rot_save != 0) {
            store_set_rot((uint8_t)(rot_save - 1)); /* she turned the screen: kept for the next boot */
            ESP_LOGI(TAG, "rot=%d heap=%u min=%u", rot_save - 1, (unsigned)esp_get_free_heap_size(),
                     (unsigned)esp_get_minimum_free_heap_size());
        }
        int bright_save = atomic_exchange(&s_bright_save, 0);
        if (bright_save != 0) {
            store_set_bright(bright_save); /* Settings: kept for the next boot (written here, not on the LVGL task) */
        }
        int nightf_save = atomic_exchange(&s_nightf_save, 0);
        if (nightf_save != 0) {
            store_set_nightf(nightf_save == 2);
        }
        int voice_save = atomic_exchange(&s_voice_save, 0);
        if (voice_save != 0) {
            store_set_voice(voice_save == 2); /* 0.6.8: Voice replies, kept for the next boot */
        }
        if (now - last_net >= NET_TICK_MS) {
            last_net = now;
            wnet_tick(now);
        }
        if (now - last_status < STATUS_PERIOD_MS) {
            continue;
        }
        last_status = now;
        read_status(&st);
        show_status(&st);
        if (!ready_logged && atomic_load(&s_storage) != STORAGE_PREPARING) {
            ready_logged = true;
            log_ready(&st);
        }
        bool time_set = link_take_time_changed();
        if (time_set || now - last_power >= POWER_CHECK_MS) {
            last_power = now;
            apply_power(&st, false);
        }
        if (now - last_heartbeat >= HEARTBEAT_MS) {
            last_heartbeat = now;
            if (!link_sync_active()) { /* a sync owns the cable: no heartbeat in the middle of a clip */
                log_heartbeat(&st);
            }
        }
    }
}
