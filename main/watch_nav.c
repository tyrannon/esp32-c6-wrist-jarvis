#include "watch_nav.h"

#include <stdio.h>

static int iabs(int v)
{
    return v < 0 ? -v : v;
}

static bool inside(int x, int y, int w, int h)
{
    return x >= 0 && y >= 0 && x < w && y < h;
}

static int lerp(int a, int b, int permille)
{
    return a + (b - a) * permille / 1000;
}

static int clamp_permille(int permille)
{
    return permille < 0 ? 0 : (permille > 1000 ? 1000 : permille);
}

/* ---- a touch ---- */

void wn_touch_begin(wn_touch_t *t, int x, int y, uint32_t now)
{
    t->x0 = t->x = x;
    t->y0 = t->y = y;
    t->t0 = now;
    t->moved = false;
    t->held = false;
    t->far = false;
    t->swipe = WN_G_NONE;
}

static bool is_far(const wn_touch_t *t)
{
    int dx = t->x - t->x0;
    int dy = t->y - t->y0;

    return dx * dx + dy * dy > WN_MOVE_PX * WN_MOVE_PX;
}

wn_gesture_t wn_touch_move(wn_touch_t *t, int x, int y, uint32_t now, int w, int h)
{
    uint32_t age = now - t->t0;
    int dx, dy;

    t->x = x;
    t->y = y;
    if (is_far(t)) {
        t->far = true;
        if (!t->held) { /* far before a still reading past WN_HOLD_MS: a swipe, even if this reading came late */
            t->moved = true;
        }
    }
    if (age >= WN_HOLD_MS && !t->moved) {
        t->held = true;
    }
    if (!t->moved || t->swipe != WN_G_NONE || age > WN_SWIPE_MS) {
        return WN_G_NONE;
    }
    dx = t->x - t->x0;
    dy = t->y - t->y0;
    if (iabs(dy) >= WN_SWIPE_PX && 2 * iabs(dy) >= 3 * iabs(dx)) {
        if (dy > 0) {
            t->swipe = WN_G_DOWN;
        } else if (inside(t->x0, t->y0, w, h) && t->y0 >= h * WN_SWIPE_FROM / 100) {
            t->swipe = WN_G_UP;
        }
    } else if (iabs(dx) >= WN_SWIPE_PX && 2 * iabs(dx) >= 3 * iabs(dy)) {
        t->swipe = dx < 0 ? WN_G_LEFT : WN_G_RIGHT;
    }
    return t->swipe;
}

bool wn_touch_may_hold(const wn_touch_t *t)
{
    return !t->moved;
}

wn_gesture_t wn_touch_end(const wn_touch_t *t, uint32_t now)
{
    if (t->moved) {
        return t->swipe;
    }
    if (t->held || now - t->t0 >= WN_HOLD_MS) {
        return WN_G_HOLD;
    }
    return WN_G_TAP;
}

bool wn_touch_is_press(const wn_touch_t *t)
{
    return !t->far;
}

/* ---- the screens and back ---- */

wn_boot_t wn_boot_release(uint32_t held_ms, bool was_dark, bool stopped_latch)
{
    if (held_ms >= WN_BOOT_SHORT_MS) {
        return WN_BOOT_NONE;
    }
    if (was_dark) {
        return WN_BOOT_WAKE;
    }
    return stopped_latch ? WN_BOOT_NONE : WN_BOOT_BACK;
}

bool wn_boot_may_be_back(bool down, uint32_t held_ms, bool was_dark, bool stopped_latch)
{
    return down && wn_boot_release(held_ms, was_dark, stopped_latch) == WN_BOOT_BACK;
}

wn_back_t wn_back(wn_screen_t scr, bool row_up)
{
    if (scr > WN_SCR_HOME && scr < WN_SCR_COUNT) {
        return WN_BACK_HOME;
    }
    return scr == WN_SCR_HOME && row_up ? WN_BACK_ROW : WN_BACK_NONE;
}

bool wn_back_swipe(wn_gesture_t g)
{
    return g == WN_G_RIGHT || g == WN_G_DOWN;
}

bool wn_hold_records(wn_screen_t scr, bool on_row, bool on_cards_button)
{
    (void)scr;
    (void)on_row;
    (void)on_cards_button;
    return false;
}

/* ---- the row ---- */

wn_item_t wn_row_item(int page, int index)
{
    if (page < 0 || page >= WN_ROW_PAGES || index < 0 || index >= WN_ROW_BTNS) {
        return WN_ITEM_COUNT;
    }
    return (wn_item_t)(page * WN_ROW_BTNS + index);
}

bool wn_item_shown(bool basics, wn_item_t item)
{
    if (item < 0 || item >= WN_ITEM_COUNT) {
        return false;
    }
    return !basics || item == WN_ITEM_SETTINGS || item == WN_ITEM_GLANCE;
}

wn_item_t wn_row_slot(bool basics, int page, int index)
{
    if (!basics) {
        return wn_row_item(page, index);
    }
    if (index == 0) {
        return WN_ITEM_GLANCE;
    }
    return index == WN_ROW_BTNS - 1 ? WN_ITEM_SETTINGS : WN_ITEM_COUNT;
}

int wn_row_slot_of(bool basics, wn_item_t item)
{
    if (item < 0 || item >= WN_ITEM_COUNT || !wn_item_shown(basics, item)) {
        return -1;
    }
    for (int i = 0; i < WN_ROW_BTNS; i++) {
        if (wn_row_slot(basics, (int)item / WN_ROW_BTNS, i) == item) {
            return i;
        }
    }
    return -1;
}

int wn_row_start_page(bool basics)
{
    return basics ? (int)WN_ITEM_SETTINGS / WN_ROW_BTNS : 0;
}

wn_screen_t wn_item_screen(wn_item_t item)
{
    switch (item) {
    case WN_ITEM_DAY:
        return WN_SCR_DAY;
    case WN_ITEM_CARDS:
        return WN_SCR_CARDS;
    case WN_ITEM_GLANCE:
        return WN_SCR_GLANCE;
    case WN_ITEM_SUN:
        return WN_SCR_SUN;
    case WN_ITEM_CREW:
        return WN_SCR_CREW;
    case WN_ITEM_SETTINGS:
        return WN_SCR_SETTINGS;
    default:
        return WN_SCR_HOME;
    }
}

wn_row_act_t wn_row_gesture(bool row_up, bool on_row, wn_gesture_t g)
{
    if (!row_up) {
        return g == WN_G_UP ? WN_ROW_SHOW : WN_ROW_KEEP;
    }
    if (g == WN_G_DOWN) {
        return WN_ROW_HIDE;
    }
    return on_row && (g == WN_G_LEFT || g == WN_G_RIGHT) ? WN_ROW_PAGE : WN_ROW_KEEP;
}

int wn_row_page_after(int page, wn_gesture_t g)
{
    if (page < 0 || page >= WN_ROW_PAGES) {
        page = 0;
    }
    if (g == WN_G_LEFT) {
        return (page + 1) % WN_ROW_PAGES;
    }
    if (g == WN_G_RIGHT) {
        return (page + WN_ROW_PAGES - 1) % WN_ROW_PAGES;
    }
    return page;
}

bool wn_row_idle_hides(uint32_t idle_ms, bool touching)
{
    return !touching && idle_ms >= WN_ROW_IDLE_MS;
}

/* n1 (upright) and n5 (sideways), to the pixel: the buttons' centres, their line, the dots under them. */
typedef struct {
    int top;
    int cx[WN_ROW_BTNS];
    int cy;
    int dot_cy;
    int dot_cx;  /* the middle of the dots */
    int hit_w;   /* a tap this near a button's centre is on it */
    int hit_h;
} row_geo_t;

static const row_geo_t *row_geo(bool landscape)
{
    static const row_geo_t portrait = {.top = 340, .cx = {98, 205, 312}, .cy = 400, .dot_cy = 464, .dot_cx = 205,
                                       .hit_w = 106, .hit_h = 108};
    static const row_geo_t sideways = {.top = 256, .cx = {133, 251, 369}, .cy = 308, .dot_cy = 372, .dot_cx = 251,
                                       .hit_w = 116, .hit_h = 104};

    return landscape ? &sideways : &portrait;
}

int wn_row_top(bool landscape)
{
    return row_geo(landscape)->top;
}

bool wn_row_zone(bool landscape, int x, int y, int w, int h)
{
    return inside(x, y, w, h) && y >= row_geo(landscape)->top;
}

void wn_row_button(bool landscape, int index, wn_rect_t *out)
{
    const row_geo_t *g = row_geo(landscape);

    if (index < 0 || index >= WN_ROW_BTNS) {
        index = 0;
    }
    out->x = g->cx[index] - WN_BTN_SIZE / 2;
    out->y = g->cy - WN_BTN_SIZE / 2;
    out->w = WN_BTN_SIZE;
    out->h = WN_BTN_SIZE;
    out->r = WN_BTN_SIZE / 2;
}

int wn_row_hit(bool landscape, int x, int y, int w, int h)
{
    const row_geo_t *g = row_geo(landscape);

    if (!inside(x, y, w, h) || iabs(y - g->cy) > g->hit_h / 2) {
        return -1;
    }
    for (int i = 0; i < WN_ROW_BTNS; i++) {
        if (iabs(x - g->cx[i]) <= g->hit_w / 2) {
            return i;
        }
    }
    return -1;
}

void wn_row_dot(bool landscape, int page, int *cx, int *cy)
{
    const row_geo_t *g = row_geo(landscape);

    *cx = g->dot_cx - 8 + 16 * (page <= 0 ? 0 : 1);
    *cy = g->dot_cy;
}

int wn_row_slide_dy(bool landscape, int h, int permille)
{
    int dist = h - row_geo(landscape)->top;

    return dist - dist * clamp_permille(permille) / 1000;
}

void wn_home_shift(bool landscape, int permille, int *core_dy, int *time_dy, int *date_dy)
{
    permille = clamp_permille(permille);
    *core_dy = lerp(0, landscape ? -31 : -5, permille);
    *time_dy = lerp(0, landscape ? -28 : -29, permille);
    *date_dy = lerp(0, landscape ? -25 : -14, permille);
}

/* ---- the grow ---- */

void wn_grow_rect(const wn_rect_t *from, int w, int h, int permille, wn_rect_t *out)
{
    permille = clamp_permille(permille);
    int left = lerp(from->x, 0, permille);
    int top = lerp(from->y, 0, permille);
    int right = lerp(from->x + from->w, w, permille);
    int bottom = lerp(from->y + from->h, h, permille);

    out->x = left;
    out->y = top;
    out->w = right - left;
    out->h = bottom - top;
    out->r = permille >= 1000 ? 0 : lerp(from->r, WN_GROW_R, permille);
}

unsigned wn_fps(unsigned frames, uint32_t ms)
{
    return ms == 0 ? 0 : (unsigned)((frames * 1000u + ms / 2) / ms);
}

/* ---- Settings ---- */

const wn_settings_geo_t *wn_settings_geo(bool landscape)
{
    static const wn_settings_geo_t portrait = { /* n4-settings.png */
        .title_cy = 37, .close_cx = 53, .pill_x = 25, .pill_w = 360, .pill_h = 70, .pill_y = 64, .pitch = 78,
        .icon_dx = 40, .text_dx = 73, .chevron_cy = 466, .content_h = 540, /* 0.6.8: six pills (was 502 for five) */
    };
    static const wn_settings_geo_t sideways = { /* n5-landscape.png */
        .title_cy = 38, .close_cx = 76, .pill_x = 48, .pill_w = 406, .pill_h = 54, .pill_y = 58, .pitch = 59,
        .icon_dx = 41, .text_dx = 73, .chevron_cy = 372, .content_h = 424, /* 0.6.8: six pills (was 410 for five) */
    };

    return landscape ? &sideways : &portrait;
}

const char *wn_settings_name(int row)
{
    static const char *const names[WN_SET_COUNT] = {"Turn screen", "Brightness", "Voice replies", "Wi-Fi", "Night face",
                                                    "About"};

    return row >= 0 && row < WN_SET_COUNT ? names[row] : "";
}

int wn_settings_max_scroll(bool landscape, int h)
{
    int over = wn_settings_geo(landscape)->content_h - h;

    return over > 0 ? over : 0;
}

int wn_settings_scroll(bool landscape, int h, int scroll)
{
    int max = wn_settings_max_scroll(landscape, h);

    return scroll < 0 ? 0 : (scroll > max ? max : scroll);
}

int wn_settings_hit(bool landscape, int x, int y, int scroll)
{
    const wn_settings_geo_t *g = wn_settings_geo(landscape);
    int cy = y + scroll - g->pill_y;

    if (x < g->pill_x || x >= g->pill_x + g->pill_w || cy < 0) {
        return -1;
    }
    /* the gap under a pill belongs to nobody: a tap between two never picks the wrong one */
    return cy / g->pitch < WN_SET_COUNT && cy % g->pitch < g->pill_h ? cy / g->pitch : -1;
}

bool wn_settings_close_hit(bool landscape, int x, int y, int scroll)
{
    const wn_settings_geo_t *g = wn_settings_geo(landscape);
    int cy = y + scroll;

    return iabs(x - g->close_cx) <= 36 && iabs(cy - g->title_cy) <= 30 && cy < g->pill_y;
}

int wn_bright_from_saved(bool found, int saved)
{
    return found && (saved == 40 || saved == 60 || saved == 80 || saved == 100) ? saved : WN_BRIGHT_DEFAULT;
}

int wn_bright_next(int percent)
{
    switch (percent) {
    case 40:
        return 60;
    case 60:
        return 80;
    case 80:
        return 100;
    case 100:
        return 40;
    default:
        return WN_BRIGHT_DEFAULT;
    }
}

bool wn_nightf_from_saved(bool found, int saved)
{
    return !found || saved != 0;
}

bool wn_voice_from_saved(bool found, int saved)
{
    return found && saved == 1;
}

void wn_clock_step(wn_clock_t *clock, bool valid, bool night)
{
    if (!valid && clock->valid && clock->misses < 3u) {
        clock->misses++;
        return;
    }
    *clock = (wn_clock_t){.valid = valid, .night = valid && night};
}

bool wn_night_face(bool is_night, bool peeking, bool nightf_on)
{
    return is_night && !peeking && nightf_on;
}

int wn_boot_bright_target(bool rtc_valid, bool is_night, bool nightf_on, int saved_bright, int night_bright)
{
    int b = saved_bright < 0 ? 0 : (saved_bright > 100 ? 100 : saved_bright);
    int n = night_bright < 0 ? 0 : (night_bright > 100 ? 100 : night_bright);

    if (rtc_valid && wn_night_face(is_night, false, nightf_on)) {
        return n;
    }
    if (!rtc_valid && b > WN_BOOT_BRIGHT_INVALID_MAX) {
        return WN_BOOT_BRIGHT_INVALID_MAX;
    }
    return b;
}

int wn_ramp_step(int i, int n, int target)
{
    if (target <= 0 || i <= 0) {
        return 0;
    }
    if (n <= 0 || i >= n) {
        return target;
    }
    return target * i / n;
}

int wn_backlight_percent(bool off, bool dim, bool rtc_valid, bool night, int saved_bright, int dim_bright,
                         int night_bright)
{
    int b = saved_bright < 0 ? 0 : (saved_bright > 100 ? 100 : saved_bright);
    int d = dim_bright < 0 ? 0 : (dim_bright > 100 ? 100 : dim_bright);
    int n = night_bright < 0 ? 0 : (night_bright > 100 ? 100 : night_bright);

    if (off) {
        return 0;
    }
    if (night) {
        return n;
    }
    if (dim) {
        return (!rtc_valid && d > WN_BOOT_BRIGHT_INVALID_MAX) ? WN_BOOT_BRIGHT_INVALID_MAX : d;
    }
    if (!rtc_valid && b > WN_BOOT_BRIGHT_INVALID_MAX) {
        return WN_BOOT_BRIGHT_INVALID_MAX;
    }
    return b;
}

bool wn_phys_seen(bool down, bool latched, bool boot_down)
{
    return down || latched || boot_down;
}

bool wn_hold_is_test(bool sim_injecting_at_start, bool phys_pressed_seen)
{
    return sim_injecting_at_start && !phys_pressed_seen;
}

#define BULLET "\xE2\x80\xA2" /* the font has no middle dot */

void wn_wifi_text(bool paired, bool synced, uint32_t age_s, char *buf, size_t len)
{
    if (!paired) {
        snprintf(buf, len, "Not paired");
    } else if (!synced) {
        snprintf(buf, len, "Paired");
    } else if (age_s < 60) {
        snprintf(buf, len, "Paired " BULLET " synced just now");
    } else if (age_s < 3600) {
        snprintf(buf, len, "Paired " BULLET " synced %u min ago", (unsigned)(age_s / 60));
    } else if (age_s < 360000) {
        snprintf(buf, len, "Paired " BULLET " synced %u h ago", (unsigned)(age_s / 3600));
    } else {
        snprintf(buf, len, "Paired");
    }
}

void wn_storage_text(unsigned long free_bytes, char *buf, size_t len)
{
    unsigned long kb = free_bytes / 1024;

    if (kb < 1024) {
        snprintf(buf, len, "%lu KB free", kb);
    } else {
        snprintf(buf, len, "%lu.%lu MB free", kb / 1024, (kb % 1024) * 10 / 1024);
    }
}

int wn_battery_percent(int vbat_mv)
{
    static const int at_least[10] = {3580, 3640, 3680, 3710, 3750, 3800, 3870, 3950, 4050, 4150}; /* 10% .. 100% */
    int percent = 0;

    for (int i = 0; i < 10; i++) {
        if (vbat_mv >= at_least[i]) {
            percent = (i + 1) * 10;
        }
    }
    return percent;
}

void wn_battery_text(bool present, bool adc_on, bool charging, int vbat_mv, char *buf, size_t len)
{
    /* 0.6.7 (design decision 12-06: show the battery voltage, not a percent): two decimals. */
    unsigned hundredths = vbat_mv > 0 ? ((unsigned)vbat_mv + 5) / 10 : 0;

    if (!present) {
        snprintf(buf, len, "No battery");
    } else if (!adc_on) {
        snprintf(buf, len, "Battery present");
    } else if (charging) {
        snprintf(buf, len, "Charging %u.%02u V", hundredths / 100, hundredths % 100);
    } else {
        snprintf(buf, len, "%u.%02u V", hundredths / 100, hundredths % 100);
    }
}

/* ---- the latched capture ---- */

void wn_latch_start(wn_latch_t *l, uint32_t now, uint32_t note_seq)
{
    l->on = true;
    l->since = now;
    l->note_seq = note_seq;
}

bool wn_latch_stop(wn_latch_t *l)
{
    bool was = l->on;

    l->on = false;
    return was;
}

bool wn_latch_tick(wn_latch_t *l, uint32_t now, uint32_t note_seq)
{
    if (l->on && (now - l->since >= WN_LATCH_MAX_MS || note_seq != l->note_seq)) {
        l->on = false;
    }
    return l->on;
}

bool wn_capture_want(bool boot, bool touch_hold, bool latched)
{
    return boot || touch_hold || latched;
}

/* ---- 0.6.4: the record button ---- */

bool wn_btn_step(wn_btn_t *b, bool raw_pressed)
{
    if (!b->armed) {
        b->held = false;
        b->run = raw_pressed ? 0 : (uint8_t)(b->run + 1);
        if (b->run >= WN_BTN_PRESS_READS) {
            b->armed = true;
            b->run = 0;
        }
        return false;
    }
    if (raw_pressed == b->held) {
        if (b->held && b->run > 0) { /* it said "released" for a moment and came back: bridged, and counted */
            unsigned sum = (unsigned)b->blips + b->run;
            b->blips = (uint8_t)(sum > 255u ? 255u : sum);
        }
        b->run = 0;
        return b->held;
    }
    b->run++;
    if (b->run >= (raw_pressed ? WN_BTN_PRESS_READS : WN_BTN_RELEASE_READS)) {
        b->held = raw_pressed;
        b->run = 0;
        if (raw_pressed) {
            b->blips = 0; /* a new hold */
        }
    }
    return b->held;
}

/* ---- the PWR side button ---- */

bool wn_pwr_status(wn_pwr_t *p, uint8_t irq_status1)
{
    if (!p->primed) {
        p->primed = true;
        return false; /* discard any stale latch from before boot */
    }
    if ((irq_status1 & WN_PWR_SHORT) == 0u) {
        return false;
    }
    p->taps++;
    return true;
}
