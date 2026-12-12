#include "watch_layout.h"

#include "watch_sun.h"

wl_rot_t wl_rot_from_saved(int saved)
{
    return saved >= 0 && saved < WL_ROT_COUNT ? (wl_rot_t)saved : WL_ROT_UP;
}

bool wl_landscape(wl_rot_t rot)
{
    return rot == WL_ROT_LEFT || rot == WL_ROT_RIGHT;
}

void wl_screen_size(wl_rot_t rot, int *w, int *h)
{
    *w = wl_landscape(rot) ? WL_PHYS_H : WL_PHYS_W;
    *h = wl_landscape(rot) ? WL_PHYS_W : WL_PHYS_H;
}

const char *wl_rot_name(wl_rot_t rot)
{
    static const char *const names[WL_ROT_COUNT] = {"Up", "Left", "Down", "Right"};

    return rot >= 0 && rot < WL_ROT_COUNT ? names[rot] : "";
}

void wl_to_logical(wl_rot_t rot, int px, int py, int *x, int *y)
{
    switch (rot) {
    case WL_ROT_LEFT: /* 90 */
        *x = WL_PHYS_H - py - 1;
        *y = px;
        break;
    case WL_ROT_DOWN: /* 180 */
        *x = WL_PHYS_W - px - 1;
        *y = WL_PHYS_H - py - 1;
        break;
    case WL_ROT_RIGHT: /* 270 */
        *x = py;
        *y = WL_PHYS_W - px - 1;
        break;
    default:
        *x = px;
        *y = py;
        break;
    }
}

void wl_to_phys(wl_rot_t rot, int x, int y, int *px, int *py)
{
    switch (rot) {
    case WL_ROT_LEFT: /* rotate90: the picture's row y is the panel's column y; its column x runs up the panel */
        *px = y;
        *py = WL_PHYS_H - x - 1;
        break;
    case WL_ROT_DOWN:
        *px = WL_PHYS_W - x - 1;
        *py = WL_PHYS_H - y - 1;
        break;
    case WL_ROT_RIGHT:
        *px = WL_PHYS_W - y - 1;
        *py = x;
        break;
    default:
        *px = x;
        *py = y;
        break;
    }
}

wl_rot_t wl_turn_pick_phys(int px, int py)
{
    if (py < WL_PHYS_H / 3) {
        return WL_ROT_UP;
    }
    if (py >= WL_PHYS_H - WL_PHYS_H / 3) {
        return WL_ROT_DOWN;
    }
    return px < WL_PHYS_W / 2 ? WL_ROT_LEFT : WL_ROT_RIGHT;
}

bool wl_turn_pick(wl_rot_t now, int x, int y, wl_rot_t *pick)
{
    int w, h, px, py;

    wl_screen_size(now, &w, &h);
    if (x < 0 || y < 0 || x >= w || y >= h) {
        return false;
    }
    wl_to_phys(now, x, y, &px, &py);
    *pick = wl_turn_pick_phys(px, py);
    return true;
}

void wl_turn_label_pos(wl_rot_t now, wl_rot_t button, int *cx, int *cy)
{
    int px = WL_PHYS_W / 2;
    int py = WL_PHYS_H / 2;

    if (button == WL_ROT_UP) {
        py = WL_PHYS_H / 6;
    } else if (button == WL_ROT_DOWN) {
        py = WL_PHYS_H - WL_PHYS_H / 6;
    } else if (button == WL_ROT_LEFT) {
        px = WL_PHYS_W / 4;
    } else {
        px = WL_PHYS_W - WL_PHYS_W / 4;
    }
    wl_to_logical(now, px, py, cx, cy);
}

/* ---- upright: exactly 0.5.0's numbers. Sideways: Astra's l1..l5. ---- */

const wl_home_t *wl_home(bool landscape)
{
    static const wl_home_t portrait = {
        .brand_cx = 205, .brand_y = 22,
        .core_cx = 205, .core_cy = 141,
        .text_cx = 205, .time_y = 258, .date_y = 326, .battery_y = 357, .wait_y = 378,
        .cap_cx = 205, .cap_title_y = 300, .cap_sub_y = 346,
        .band_top = 402, .band_rule_w = 262, .band_split_y = 420, .band_split_h = 30,
        .band_label_y = 423, .capture_cx = 135, .cards_cx = 272,
    };
    static const wl_home_t sideways = { /* l1-face.png: the core left, the time right, Capture | Cards halves */
        .brand_cx = 251, .brand_y = 46,
        .core_cx = 128, .core_cy = 185,
        .text_cx = 347, .time_y = 150, .date_y = 226, .battery_y = 258, .wait_y = 280,
        .cap_cx = 347, .cap_title_y = 160, .cap_sub_y = 206,
        .band_top = 313, .band_rule_w = 400, .band_split_y = 328, .band_split_h = 42,
        .band_label_y = 337, .capture_cx = 139, .cards_cx = 363,
    };

    return landscape ? &sideways : &portrait;
}

const wl_card_t *wl_card(bool landscape)
{
    static const wl_card_t portrait = {
        .sun_cx = 205, .sun_cy = 98, .sun_scale = 120,
        .word_cy = 255, .flip_y = 398,
        .back_top = 150, .back_bottom = 345,
        .button_y = 360, .again_x = 46, .good_x = 214, .pills = true,
    };
    static const wl_card_t sideways = { /* l2-card.png, l3-card-back.png */
        .sun_cx = 251, .sun_cy = 58, .sun_scale = 96,
        .word_cy = 205, .flip_y = 326,
        .back_top = 96, .back_bottom = 300,
        .button_y = 316, .again_x = 64, .good_x = 288, .pills = false,
    };

    return landscape ? &sideways : &portrait;
}

const wl_sun_t *wl_sun(bool landscape)
{
    static const wl_sun_t portrait = {.cx = 205, .cy = 231, .time_y = 430};
    static const wl_sun_t sideways = {.cx = 251, .cy = 182, .time_y = 368}; /* l4-sun.png: round, the time small */

    return landscape ? &sideways : &portrait;
}

const wl_glance_t *wl_glance(bool landscape)
{
    static const wl_glance_t portrait = { /* g1-stack.png */
        .sun_cx = 205, .sun_cy = 44, .sun_scale = 80,
        .text_left = false, .text_x = 205, .time_y = 72, .date_y = 140,
        .rule1_x = 50, .rule1_y = 178, .rule1_w = 310,
        .rule2_x = 50, .rule2_y = 376, .rule2_w = 310,
        .split_x = 0, .split_y = 0, .split_h = 0,
        .stale_x = 346, .stale_y = 152,
        .line = {
            {54, 88, 198, 280, 1},
            {54, 88, 243, 280, 1},
            {54, 88, 288, 280, 1},
            {54, 88, 333, 280, 1},
            {54, 88, 392, 280, 3},
        },
    };
    static const wl_glance_t sideways = { /* l5-glance.png: the time left, the lines right */
        .sun_cx = 67, .sun_cy = 89, .sun_scale = 80,
        .text_left = true, .text_x = 42, .time_y = 128, .date_y = 196,
        .rule1_x = 42, .rule1_y = 238, .rule1_w = 160,
        .rule2_x = 243, .rule2_y = 222, .rule2_w = 205,
        .split_x = 224, .split_y = 64, .split_h = 280,
        .stale_x = 190, .stale_y = 212,
        .line = {
            {42, 70, 256, 140, 2},
            {243, 271, 95, 211, 1},
            {243, 271, 137, 211, 1},
            {243, 271, 179, 211, 1},
            {243, 271, 242, 211, 3},
        },
    };

    return landscape ? &sideways : &portrait;
}

static bool inside(int x, int y, int w, int h)
{
    return x >= 0 && y >= 0 && x < w && y < h;
}

bool wl_home_core_zone(bool landscape, int x, int y, int w, int h)
{
    const wl_home_t *g = wl_home(landscape);

    return ws_core_zone(x, y, w, h, g->core_cx, g->core_cy, WL_CORE_SIZE);
}

/* 0.6.3: no longer a touch target on home (Cards open from the row only); kept for geometry/tests. */
bool wl_home_cards_zone(bool landscape, int x, int y, int w, int h)
{
    return wc_home_cards_zone(x, y, w, h, wl_home(landscape)->band_top);
}

bool wl_home_turn_zone(bool landscape, int x, int y, int w, int h)
{
    const wl_home_t *g = wl_home(landscape);

    if (!inside(x, y, w, h)) {
        return false;
    }
    if (landscape) {
        return x < w / 2 && y < g->core_cy - WL_CORE_SIZE / 2;
    }
    return x >= g->core_cx + WL_CORE_SIZE / 2 && y < g->core_cy + WL_CORE_SIZE / 2;
}

wc_tap_t wl_tap_card(bool landscape, bool back, int x, int y, int w, int h)
{
    if (!landscape) {
        return back ? wc_tap_back(x, y, w, h) : wc_tap_front(x, y, w, h);
    }
    if (!inside(x, y, w, h)) {
        return WC_TAP_NONE;
    }
    if (y < h * 25 / 100) {
        return WC_TAP_HOME;
    }
    if (!back) {
        return WC_TAP_FLIP;
    }
    if (y >= h * 70 / 100) {
        return x < w / 2 ? WC_TAP_AGAIN : WC_TAP_GOOD;
    }
    return WC_TAP_NONE;
}
