/* Host tests for 0.6.0's navigation (main/watch_nav.c): what a touch is (tap, hold, the four swipes, the 25 px rule
 * and its timing), BOOT's back on every screen and its wake-only rule on a dark screen, the row (its pages, its
 * buttons and taps both ways up, its slide and its 6 s), the growing panel (from the button to the whole screen,
 * every edge one way), Settings (the pills, the taps, the brightness cycle, the NVS keys, the Wi-Fi line) and the
 * latched capture. */
#include <stdio.h>
#include <string.h>

#include "watch_layout.h"
#include "watch_nav.h"

static int s_checks;
static int s_failures;

#define CHECK(cond)                                                \
    do {                                                           \
        s_checks++;                                                \
        if (!(cond)) {                                             \
            s_failures++;                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while (0)

enum { W = 410, H = 502 };

/* A finger from (x0, y0) to (x1, y1) in a straight line over ms, read every 20 ms. Returns the first swipe seen. */
static wn_gesture_t drag(wn_touch_t *t, int x0, int y0, int x1, int y1, uint32_t ms, int w, int h)
{
    wn_gesture_t seen = WN_G_NONE;
    int count = 0;

    wn_touch_begin(t, x0, y0, 1000);
    for (uint32_t at = 20; at <= ms; at += 20) {
        wn_gesture_t g = wn_touch_move(t, x0 + (x1 - x0) * (int)at / (int)ms, y0 + (y1 - y0) * (int)at / (int)ms,
                                       1000 + at, w, h);
        if (g != WN_G_NONE) {
            count++;
            if (seen == WN_G_NONE) {
                seen = g;
            }
        }
    }
    CHECK(count <= 1); /* a swipe is told once */
    return seen;
}

static void test_touch(void)
{
    /* DeepSeek 0.6.0 M1: a dart that LVGL reads late (first reading past 300 ms is already far) is a swipe, never a
     * hold: held is only ever set by a STILL reading past WN_HOLD_MS. */
    {
        wn_touch_t late;
        wn_touch_begin(&late, 200, 300, 1000);
        CHECK(wn_touch_move(&late, 201, 300, 1100, W, H) == WN_G_NONE && !late.held);
        wn_touch_move(&late, 200, 250, 1310, W, H); /* 50 px away, read at 310 ms */
        CHECK(late.moved && !late.held && !wn_touch_may_hold(&late));
        wn_touch_move(&late, 200, 250, 1400, W, H);
        CHECK(!late.held); /* and it never turns into a hold afterwards */
    }

    wn_touch_t t;

    /* a quick still touch is a tap */
    wn_touch_begin(&t, 200, 300, 1000);
    CHECK(wn_touch_move(&t, 203, 298, 1100, W, H) == WN_G_NONE);
    CHECK(wn_touch_may_hold(&t) && wn_touch_is_press(&t));
    CHECK(wn_touch_end(&t, 1150) == WN_G_TAP);
    CHECK(wn_touch_end(&t, 1299) == WN_G_TAP);
    /* still until 300 ms: a hold (hold-to-talk), and moving later does not undo it */
    wn_touch_begin(&t, 200, 300, 1000);
    CHECK(wn_touch_move(&t, 210, 310, 1299, W, H) == WN_G_NONE && !t.held);
    CHECK(wn_touch_move(&t, 210, 310, 1300, W, H) == WN_G_NONE && t.held);
    CHECK(wn_touch_may_hold(&t));
    CHECK(wn_touch_move(&t, 200, 100, 1500, W, H) == WN_G_NONE); /* a capture in progress: her hand moved */
    CHECK(wn_touch_may_hold(&t) && !t.moved && t.far);
    CHECK(wn_touch_end(&t, 3000) == WN_G_HOLD);
    CHECK(!wn_touch_is_press(&t)); /* but it is no longer a button's tap */
    /* a touch never read between landing and 300 ms still ends as a hold */
    wn_touch_begin(&t, 200, 300, 1000);
    CHECK(wn_touch_end(&t, 1300) == WN_G_HOLD);

    /* the 25 px rule: exactly 25 px is still, 26 px before 300 ms is a swipe and never a capture */
    wn_touch_begin(&t, 200, 300, 1000);
    wn_touch_move(&t, 225, 300, 1100, W, H);
    CHECK(!t.moved && wn_touch_may_hold(&t));
    wn_touch_move(&t, 226, 300, 1299, W, H);
    CHECK(t.moved && !wn_touch_may_hold(&t));
    wn_touch_move(&t, 200, 300, 1400, W, H); /* coming back does not make it a hold */
    CHECK(!wn_touch_may_hold(&t) && !t.held);
    CHECK(wn_touch_end(&t, 2000) == WN_G_NONE); /* it wandered: not a tap, not a hold, not a swipe */
    /* the diagonal counts as it is: 18 + 18 px is 25.4 px away */
    wn_touch_begin(&t, 200, 300, 1000);
    wn_touch_move(&t, 217, 317, 1100, W, H);
    CHECK(!t.moved);
    wn_touch_move(&t, 218, 318, 1120, W, H);
    CHECK(t.moved);
    /* 40 px away on the first reading at 300 ms (never seen still past 300 ms): a swipe, never a hold (M1) */
    wn_touch_begin(&t, 200, 300, 1000);
    wn_touch_move(&t, 240, 300, 1300, W, H);
    CHECK(t.moved && !t.held && !wn_touch_may_hold(&t));
    /* seen still at 300 ms, then moved: still a hold (a capture in progress, her hand moved) */
    wn_touch_begin(&t, 200, 300, 1000);
    wn_touch_move(&t, 201, 300, 1300, W, H);
    wn_touch_move(&t, 240, 300, 1320, W, H);
    CHECK(!t.moved && t.held && wn_touch_may_hold(&t));

    /* swipe up: from the lower 60%, 60 px or more, mostly upright, within 600 ms */
    CHECK(drag(&t, 205, 450, 205, 330, 200, W, H) == WN_G_UP);
    CHECK(!wn_touch_may_hold(&t) && wn_touch_end(&t, 1200) == WN_G_UP);
    CHECK(drag(&t, 205, 200, 205, 100, 200, W, H) == WN_G_UP);   /* 200 = the first row of the lower 60% */
    CHECK(drag(&t, 205, 199, 205, 100, 200, W, H) == WN_G_NONE); /* from the upper 40%: nothing */
    CHECK(drag(&t, 205, 450, 205, 391, 200, W, H) == WN_G_NONE); /* 59 px: not yet */
    CHECK(drag(&t, 205, 450, 205, 390, 200, W, H) == WN_G_UP);   /* 60 px */
    CHECK(drag(&t, 205, 450, 245, 390, 200, W, H) == WN_G_UP);   /* leaning: 40 across, 60 up */
    CHECK(drag(&t, 205, 450, 246, 390, 200, W, H) == WN_G_NONE); /* too slanted for either */
    CHECK(drag(&t, 205, 450, 205, 330, 1400, W, H) == WN_G_NONE); /* too slow: 26 px only after 300 ms = a hold */
    CHECK(t.held && wn_touch_may_hold(&t));
    /* quick to start, then slow: it is a swipe (no capture), but one that took over 600 ms is no gesture */
    wn_touch_begin(&t, 205, 450, 1000);
    wn_touch_move(&t, 205, 420, 1100, W, H);
    CHECK(t.moved);
    CHECK(wn_touch_move(&t, 205, 380, 1601, W, H) == WN_G_NONE);
    CHECK(wn_touch_end(&t, 1700) == WN_G_NONE && !wn_touch_may_hold(&t));
    wn_touch_begin(&t, 205, 450, 1000);
    wn_touch_move(&t, 205, 420, 1100, W, H);
    CHECK(wn_touch_move(&t, 205, 380, 1600, W, H) == WN_G_UP); /* at 600 ms sharp */

    /* down, left, right: anywhere */
    CHECK(drag(&t, 205, 100, 205, 200, 200, W, H) == WN_G_DOWN);
    CHECK(drag(&t, 205, 400, 205, 480, 200, W, H) == WN_G_DOWN);
    CHECK(drag(&t, 300, 400, 200, 410, 200, W, H) == WN_G_LEFT);
    CHECK(drag(&t, 100, 400, 200, 390, 200, W, H) == WN_G_RIGHT);
    CHECK(drag(&t, 300, 100, 241, 100, 200, W, H) == WN_G_NONE);
    CHECK(drag(&t, 300, 100, 240, 100, 200, W, H) == WN_G_LEFT);
    CHECK(wn_touch_end(&t, 1300) == WN_G_LEFT);
    /* sideways (502 x 410): the lower 60% starts at 164 */
    CHECK(drag(&t, 250, 164, 250, 90, 200, H, W) == WN_G_UP);
    CHECK(drag(&t, 250, 163, 250, 90, 200, H, W) == WN_G_NONE);
    CHECK(drag(&t, 250, 380, 250, 300, 200, H, W) == WN_G_UP);
    /* a swipe up that began off the picture is nothing */
    CHECK(drag(&t, -5, 450, -5, 330, 200, W, H) == WN_G_NONE);
}

static void test_back(void)
{
    /* every opened screen -> home, whatever the row; home: the row hides, or nothing */
    for (int s = WN_SCR_HOME + 1; s < WN_SCR_COUNT; s++) {
        CHECK(wn_back((wn_screen_t)s, false) == WN_BACK_HOME);
        CHECK(wn_back((wn_screen_t)s, true) == WN_BACK_HOME);
    }
    CHECK(wn_back(WN_SCR_HOME, true) == WN_BACK_ROW);
    CHECK(wn_back(WN_SCR_HOME, false) == WN_BACK_NONE);
    CHECK(wn_back(WN_SCR_COUNT, true) == WN_BACK_NONE); /* not a screen */
    CHECK(WN_SCR_COUNT == 9);

    /* BOOT: one short press on a lit screen is back; on a dark screen it only wakes; a hold is a recording */
    CHECK(wn_boot_release(0, false, false) == WN_BOOT_BACK);
    CHECK(wn_boot_release(599, false, false) == WN_BOOT_BACK);
    CHECK(wn_boot_release(600, false, false) == WN_BOOT_NONE);
    CHECK(wn_boot_release(5000, false, false) == WN_BOOT_NONE);
    CHECK(wn_boot_release(100, true, false) == WN_BOOT_WAKE);
    CHECK(wn_boot_release(599, true, true) == WN_BOOT_WAKE);
    CHECK(wn_boot_release(5000, true, false) == WN_BOOT_NONE); /* a hold records at once, even dark */
    CHECK(wn_boot_release(100, false, true) == WN_BOOT_NONE);  /* it stopped the latched capture: that was its job */
    CHECK(WN_BOOT_SHORT_MS == 600);
    /* while a lit press may still be "back", the Listening picture waits; a dark press or a hold shows it */
    CHECK(wn_boot_may_be_back(true, 0, false, false) && wn_boot_may_be_back(true, 599, false, false));
    CHECK(!wn_boot_may_be_back(true, 600, false, false) && !wn_boot_may_be_back(true, 100, true, false));
    CHECK(!wn_boot_may_be_back(true, 100, false, true) && !wn_boot_may_be_back(false, 100, false, false));

    /* 0.6.3: a screen touch never records (BOOT is the record button) */
    for (int s = 0; s < WN_SCR_COUNT; s++) {
        CHECK(!wn_hold_records((wn_screen_t)s, false, false));
        CHECK(!wn_hold_records((wn_screen_t)s, true, false));
        CHECK(!wn_hold_records((wn_screen_t)s, false, true));
        CHECK(!wn_hold_records((wn_screen_t)s, true, true));
    }

    /* back swipes on Settings, About and Turn screen: right and down only */
    CHECK(wn_back_swipe(WN_G_RIGHT) && wn_back_swipe(WN_G_DOWN));
    CHECK(!wn_back_swipe(WN_G_UP) && !wn_back_swipe(WN_G_LEFT));
    CHECK(!wn_back_swipe(WN_G_TAP) && !wn_back_swipe(WN_G_HOLD) && !wn_back_swipe(WN_G_NONE));
}

static void test_row(void)
{
    static const wn_item_t want[WN_ROW_PAGES][WN_ROW_BTNS] = {
        {WN_ITEM_DAY, WN_ITEM_CARDS, WN_ITEM_GLANCE}, {WN_ITEM_SUN, WN_ITEM_CREW, WN_ITEM_SETTINGS}};
    wn_rect_t r;
    int cx, cy, core, time, date;

    for (int p = 0; p < WN_ROW_PAGES; p++) {
        for (int i = 0; i < WN_ROW_BTNS; i++) {
            CHECK(wn_row_item(p, i) == want[p][i]);
        }
    }
    CHECK(wn_row_item(2, 0) == WN_ITEM_COUNT && wn_row_item(0, 3) == WN_ITEM_COUNT && wn_row_item(-1, 0) == WN_ITEM_COUNT);
    /* 0.6.7: WATCH_BASICS shows only Settings, pinned to its page; non-basics shows all 6 items starting at page 0 */
    for (int i = 0; i < WN_ITEM_COUNT; i++) {
        CHECK(wn_item_shown(false, (wn_item_t)i));
        CHECK(wn_item_shown(true, (wn_item_t)i) == ((wn_item_t)i == WN_ITEM_SETTINGS || (wn_item_t)i == WN_ITEM_GLANCE));
    }
    CHECK(!wn_item_shown(false, WN_ITEM_COUNT) && !wn_item_shown(true, WN_ITEM_COUNT));
    CHECK(!wn_item_shown(false, (wn_item_t)-1) && !wn_item_shown(true, (wn_item_t)-1));
    CHECK(wn_row_start_page(false) == 0);
    /* 0.7.0: with basics the one row is [Glance, empty, Settings] on any page; Settings keeps its right-hand place;
     * every shown item has exactly one button; without basics the slots are wn_row_item. */
    for (int p = -1; p <= WN_ROW_PAGES; p++) {
        CHECK(wn_row_slot(true, p, 0) == WN_ITEM_GLANCE && wn_row_slot(true, p, 1) == WN_ITEM_COUNT);
        CHECK(wn_row_slot(true, p, WN_ROW_BTNS - 1) == WN_ITEM_SETTINGS);
        CHECK(wn_row_slot(true, p, -1) == WN_ITEM_COUNT && wn_row_slot(true, p, WN_ROW_BTNS) == WN_ITEM_COUNT);
        for (int i = -1; i <= WN_ROW_BTNS; i++) {
            CHECK(wn_row_slot(false, p, i) == wn_row_item(p, i));
        }
    }
    CHECK(wn_row_slot(true, wn_row_start_page(true), WN_ROW_BTNS - 1) == wn_row_item(1, WN_ROW_BTNS - 1)); /* same spot as before */
    {
        int p = wn_row_start_page(true);
        int shown = 0;
        CHECK(p >= 0 && p < WN_ROW_PAGES);
        for (int i = 0; i < WN_ROW_BTNS; i++) {
            wn_item_t it = wn_row_slot(true, p, i);
            if (wn_item_shown(true, it)) {
                CHECK(it == WN_ITEM_SETTINGS || it == WN_ITEM_GLANCE);
                shown++;
            }
            CHECK(wn_item_shown(true, it) == (it != WN_ITEM_COUNT)); /* no slot holds a parked item */
        }
        CHECK(shown == 2);
    }
    /* the reverse mapping, used by Back's shrink: basics glance = slot 0, Settings = slot 2, parked = -1 */
    CHECK(wn_row_slot_of(true, WN_ITEM_GLANCE) == 0 && wn_row_slot_of(true, WN_ITEM_SETTINGS) == WN_ROW_BTNS - 1);
    CHECK(wn_row_slot_of(true, WN_ITEM_DAY) == -1 && wn_row_slot_of(true, WN_ITEM_COUNT) == -1);
    for (int i = 0; i < WN_ITEM_COUNT; i++) {
        CHECK(wn_row_slot_of(false, (wn_item_t)i) == i % WN_ROW_BTNS);
    }
    CHECK(wn_row_slot_of(false, (wn_item_t)-1) == -1);
    CHECK(wn_item_screen(WN_ITEM_DAY) == WN_SCR_DAY && wn_item_screen(WN_ITEM_CARDS) == WN_SCR_CARDS);
    CHECK(wn_item_screen(WN_ITEM_GLANCE) == WN_SCR_GLANCE && wn_item_screen(WN_ITEM_SUN) == WN_SCR_SUN);
    CHECK(wn_item_screen(WN_ITEM_CREW) == WN_SCR_CREW && wn_item_screen(WN_ITEM_SETTINGS) == WN_SCR_SETTINGS);

    /* the gestures: up shows it; down hides it; left / right on the row turn its page */
    CHECK(wn_row_gesture(false, false, WN_G_UP) == WN_ROW_SHOW);
    CHECK(wn_row_gesture(false, false, WN_G_DOWN) == WN_ROW_KEEP && wn_row_gesture(false, true, WN_G_LEFT) == WN_ROW_KEEP);
    CHECK(wn_row_gesture(false, false, WN_G_TAP) == WN_ROW_KEEP && wn_row_gesture(false, false, WN_G_HOLD) == WN_ROW_KEEP);
    CHECK(wn_row_gesture(true, false, WN_G_DOWN) == WN_ROW_HIDE && wn_row_gesture(true, true, WN_G_DOWN) == WN_ROW_HIDE);
    CHECK(wn_row_gesture(true, true, WN_G_LEFT) == WN_ROW_PAGE && wn_row_gesture(true, true, WN_G_RIGHT) == WN_ROW_PAGE);
    CHECK(wn_row_gesture(true, false, WN_G_LEFT) == WN_ROW_KEEP && wn_row_gesture(true, false, WN_G_RIGHT) == WN_ROW_KEEP);
    CHECK(wn_row_gesture(true, true, WN_G_UP) == WN_ROW_KEEP && wn_row_gesture(true, true, WN_G_TAP) == WN_ROW_KEEP);
    /* two pages: either way is the other page; anything else keeps it */
    CHECK(wn_row_page_after(0, WN_G_LEFT) == 1 && wn_row_page_after(1, WN_G_LEFT) == 0);
    CHECK(wn_row_page_after(0, WN_G_RIGHT) == 1 && wn_row_page_after(1, WN_G_RIGHT) == 0);
    CHECK(wn_row_page_after(1, WN_G_UP) == 1 && wn_row_page_after(0, WN_G_TAP) == 0);
    CHECK(wn_row_page_after(7, WN_G_NONE) == 0 && wn_row_page_after(-1, WN_G_LEFT) == 1);
    /* it hides after 6 s with no touch */
    CHECK(!wn_row_idle_hides(5999, false) && wn_row_idle_hides(6000, false) && !wn_row_idle_hides(60000, true));

    for (int land = 0; land < 2; land++) {
        int w = land ? H : W;
        int h = land ? W : H;
        int top = wn_row_top(land != 0);
        int prev_right = 0;

        CHECK(top >= h * 60 / 100 && top < h); /* over the bottom third, and a little more for a thumb */
        CHECK(!wn_row_zone(land != 0, 10, top - 1, w, h) && wn_row_zone(land != 0, 10, top, w, h));
        CHECK(wn_row_zone(land != 0, w - 1, h - 1, w, h) && !wn_row_zone(land != 0, w, h - 1, w, h));
        for (int i = 0; i < WN_ROW_BTNS; i++) {
            wn_row_button(land != 0, i, &r);
            CHECK(r.w == 84 && r.h == 84 && r.r == 42);                 /* round */
            CHECK(r.x >= 16 && r.x + r.w <= w - 16 && r.y >= top && r.y + r.h <= h); /* on the screen, in the row */
            CHECK(r.x >= prev_right + 8);                                /* apart */
            prev_right = r.x + r.w;
            /* every pixel of the button is its tap, and nobody else's */
            for (int y = r.y; y < r.y + r.h; y += 7) {
                for (int x = r.x; x < r.x + r.w; x += 7) {
                    CHECK(wn_row_hit(land != 0, x, y, w, h) == i);
                }
            }
            CHECK(wn_row_hit(land != 0, r.x + r.w - 1, r.y + r.h - 1, w, h) == i);
        }
        wn_row_button(land != 0, 1, &r);
        CHECK(r.x + r.w / 2 == w / 2); /* the middle one in the middle */
        CHECK(wn_row_hit(land != 0, w / 2, top - 30, w, h) == -1); /* above the row: no button */
        CHECK(wn_row_hit(land != 0, -1, r.y + 10, w, h) == -1 && wn_row_hit(land != 0, w, r.y + 10, w, h) == -1);
        CHECK(wn_row_hit(land != 0, w / 2, h, w, h) == -1);
        /* the dots: two, under the buttons, about the middle */
        wn_row_dot(land != 0, 0, &cx, &cy);
        CHECK(cx == w / 2 - 8 && cy > r.y + r.h && cy < h - 20);
        wn_row_dot(land != 0, 1, &cx, &cy);
        CHECK(cx == w / 2 + 8);
        /* the slide: off the screen at 0, in its place at 1000, never the wrong way */
        CHECK(wn_row_slide_dy(land != 0, h, 0) == h - top && wn_row_slide_dy(land != 0, h, 1000) == 0);
        CHECK(wn_row_slide_dy(land != 0, h, -5) == h - top && wn_row_slide_dy(land != 0, h, 2000) == 0);
        for (int p = 1; p <= 1000; p++) {
            CHECK(wn_row_slide_dy(land != 0, h, p) <= wn_row_slide_dy(land != 0, h, p - 1));
        }
        /* home makes room: the core, the time and the date go up a little, and stay clear of the row; the sun's
         * whole disc stays on the screen */
        const wl_home_t *hg = wl_home(land != 0);
        wn_home_shift(land != 0, 0, &core, &time, &date);
        CHECK(core == 0 && time == 0 && date == 0);
        wn_home_shift(land != 0, 1000, &core, &time, &date);
        CHECK(core <= 0 && time < 0 && date < 0 && core >= -40 && time >= -40 && date >= -40);
        CHECK(hg->core_cy + core - WL_CORE_SIZE / 2 >= 0);
        CHECK(hg->core_cy + core + WL_CORE_SIZE / 2 <= top);
        CHECK(hg->date_y + date + 24 <= top);          /* the date's line (20 px type) ends above the row */
        CHECK(hg->time_y + time + 54 <= hg->date_y + date + 6); /* and the time above the date */
        wn_row_button(land != 0, 0, &r);
        CHECK(hg->date_y + date + 24 <= r.y);
    }
}

static void test_grow(void)
{
    for (int land = 0; land < 2; land++) {
        int w = land ? H : W;
        int h = land ? W : H;

        for (int i = 0; i < WN_ROW_BTNS; i++) {
            wn_rect_t from, at, prev;

            wn_row_button(land != 0, i, &from);
            wn_grow_rect(&from, w, h, 0, &at); /* it starts as the button itself */
            CHECK(at.x == from.x && at.y == from.y && at.w == from.w && at.h == from.h && at.r == from.r);
            wn_grow_rect(&from, w, h, 1000, &at); /* and ends as the whole screen */
            CHECK(at.x == 0 && at.y == 0 && at.w == w && at.h == h && at.r == 0);
            wn_grow_rect(&from, w, h, -10, &at);
            CHECK(at.x == from.x && at.w == from.w);
            wn_grow_rect(&from, w, h, 1500, &at);
            CHECK(at.x == 0 && at.w == w && at.h == h);
            prev = from;
            for (int p = 1; p <= 1000; p++) {
                wn_grow_rect(&from, w, h, p, &at);
                /* every edge goes one way only, and it never leaves the screen */
                CHECK(at.x <= prev.x && at.y <= prev.y);
                CHECK(at.x + at.w >= prev.x + prev.w && at.y + at.h >= prev.y + prev.h);
                CHECK(at.w >= prev.w && at.h >= prev.h);
                CHECK(at.x >= 0 && at.y >= 0 && at.x + at.w <= w && at.y + at.h <= h);
                CHECK(at.r >= 0 && at.r <= WN_GROW_R && 2 * at.r <= at.w && 2 * at.r <= at.h);
                prev = at;
            }
        }
    }
    CHECK(wn_fps(4, 200) == 20 && wn_fps(1, 200) == 5 && wn_fps(0, 200) == 0 && wn_fps(3, 0) == 0);
    CHECK(wn_fps(6, 205) == 29);
    CHECK(WN_GROW_MS == 200 && WN_FADE_MS == 120 && WN_SHRINK_MS == 150 && WN_ROW_SLIDE_MS == 180);
}

static void test_settings(void)
{
    char buf[WN_TEXT_MAX];

    CHECK(WN_SET_COUNT == 6); /* 0.6.8: "Voice replies" is the third pill */
    CHECK(WN_SET_TURN == 0 && WN_SET_BRIGHT == 1 && WN_SET_VOICE == 2 && WN_SET_WIFI == 3 && WN_SET_NIGHT == 4 && WN_SET_ABOUT == 5);
    CHECK(strcmp(wn_settings_name(WN_SET_TURN), "Turn screen") == 0 && strcmp(wn_settings_name(WN_SET_BRIGHT), "Brightness") == 0);
    CHECK(strcmp(wn_settings_name(WN_SET_VOICE), "Voice replies") == 0);
    CHECK(strcmp(wn_settings_name(WN_SET_WIFI), "Wi-Fi") == 0 && strcmp(wn_settings_name(WN_SET_NIGHT), "Night face") == 0);
    CHECK(strcmp(wn_settings_name(WN_SET_ABOUT), "About") == 0 && wn_settings_name(6)[0] == '\0' && wn_settings_name(-1)[0] == '\0');
    /* her setting: Off unless it was saved as exactly 1 (never saved = Off) */
    CHECK(!wn_voice_from_saved(false, 0) && !wn_voice_from_saved(false, 1) && !wn_voice_from_saved(true, 0));
    CHECK(wn_voice_from_saved(true, 1) && !wn_voice_from_saved(true, 2) && !wn_voice_from_saved(true, 255));
    CHECK(strcmp(WN_NVS_VOICE, "voice") == 0 && strlen(WN_NVS_VOICE) <= 15); /* an NVS key is 15 characters at most */

    for (int land = 0; land < 2; land++) {
        int w = land ? H : W;
        int h = land ? W : H;
        const wn_settings_geo_t *g = wn_settings_geo(land != 0);
        int last_bottom = g->pill_y + (WN_SET_COUNT - 1) * g->pitch + g->pill_h;

        CHECK(g->pill_h == (land ? 54 : 70));                       /* ~70 px upright, ~54 px sideways */
        CHECK(g->pill_x >= 16 && g->pill_x + g->pill_w <= w - 16);   /* full width, inside the round corners */
        CHECK(g->pill_x + g->pill_w / 2 == w / 2);
        CHECK(g->pitch > g->pill_h && g->title_cy < g->pill_y);
        int max = g->content_h - h;

        CHECK(g->chevron_cy < h);
        CHECK(g->content_h >= last_bottom);
        /* 0.6.8: six pills. Voice replies is on screen without a scroll (it is reachable on the one button WATCH_BASICS
         * keeps); the last pill is whole at the end of the scroll (upright it scrolls a little, sideways it fits) */
        CHECK(g->pill_y + WN_SET_VOICE * g->pitch + g->pill_h <= h);
        CHECK(wn_settings_max_scroll(land != 0, h) == (max > 0 ? max : 0) && max == (land ? 14 : 38));
        CHECK(last_bottom - wn_settings_max_scroll(land != 0, h) <= h);
        CHECK(wn_settings_max_scroll(land != 0, h - 100) == max + 100);    /* a longer list would scroll more */
        CHECK(wn_settings_scroll(land != 0, h - 100, -5) == 0 && wn_settings_scroll(land != 0, h - 100, 40) == 40);
        CHECK(wn_settings_scroll(land != 0, h - 100, 4000) == max + 100 && wn_settings_scroll(land != 0, h, 4000) == max);
        CHECK(wn_settings_scroll(land != 0, h, 3) == 3);
        for (int row = 0; row < WN_SET_COUNT; row++) {
            int top = g->pill_y + row * g->pitch;

            CHECK(wn_settings_hit(land != 0, g->pill_x, top, 0) == row);
            CHECK(wn_settings_hit(land != 0, g->pill_x + g->pill_w - 1, top + g->pill_h - 1, 0) == row);
            CHECK(wn_settings_hit(land != 0, w / 2, top + g->pill_h, 0) == -1); /* the gap is nobody's */
            CHECK(wn_settings_hit(land != 0, g->pill_x - 1, top + 10, 0) == -1);
            CHECK(wn_settings_hit(land != 0, g->pill_x + g->pill_w, top + 10, 0) == -1);
            CHECK(wn_settings_hit(land != 0, w / 2, top + 10 - 30, 30) == row); /* scrolled up by 30 px */
        }
        CHECK(wn_settings_hit(land != 0, w / 2, g->title_cy, 0) == -1);
        /* the pill under the finger at the end of the scroll is still the right one (Voice replies and About) */
        CHECK(wn_settings_hit(land != 0, w / 2, g->pill_y + WN_SET_ABOUT * g->pitch + 10 - max, max) == WN_SET_ABOUT);
        CHECK(wn_settings_hit(land != 0, w / 2, g->pill_y + WN_SET_VOICE * g->pitch + 10, 0) == WN_SET_VOICE);
        CHECK(wn_settings_hit(land != 0, w / 2, g->pill_y + WN_SET_COUNT * g->pitch + 5, 0) == -1);
        CHECK(wn_settings_hit(land != 0, w / 2, -200, 0) == -1);

        /* the title row's close mark: hits round close_cx, never overlaps pill 0, shifts with scroll */
        CHECK(g->close_cx == (land ? 76 : 53));
        CHECK(wn_settings_close_hit(land != 0, g->close_cx, g->title_cy, 0));
        CHECK(wn_settings_close_hit(land != 0, g->close_cx + 36, g->title_cy, 0));
        CHECK(!wn_settings_close_hit(land != 0, g->close_cx + 37, g->title_cy, 0));
        CHECK(!wn_settings_close_hit(land != 0, g->close_cx - 37, g->title_cy, 0));
        CHECK(!wn_settings_close_hit(land != 0, g->close_cx, g->pill_y, 0));
        CHECK(wn_settings_close_hit(land != 0, g->close_cx, g->title_cy - 20, 20));
        CHECK(!wn_settings_close_hit(land != 0, g->close_cx, g->title_cy, 31));
        for (int y = 0; y < g->pill_y + g->pill_h; y++) {
            for (int x = g->close_cx - 40; x <= g->close_cx + 40; x++) {
                CHECK(!(wn_settings_close_hit(land != 0, x, y, 0) && wn_settings_hit(land != 0, x, y, 0) == 0));
            }
        }
    }

    /* brightness: 40 / 60 / 80 / 100, round; default = 0.5.2's 60% */
    CHECK(wn_bright_next(40) == 60 && wn_bright_next(60) == 80 && wn_bright_next(80) == 100 && wn_bright_next(100) == 40);
    CHECK(wn_bright_next(0) == 60 && wn_bright_next(55) == 60 && wn_bright_next(255) == 60);
    CHECK(wn_bright_from_saved(false, 0) == 60 && wn_bright_from_saved(false, 100) == 60);
    CHECK(wn_bright_from_saved(true, 40) == 40 && wn_bright_from_saved(true, 60) == 60);
    CHECK(wn_bright_from_saved(true, 80) == 80 && wn_bright_from_saved(true, 100) == 100);
    CHECK(wn_bright_from_saved(true, 0) == 60 && wn_bright_from_saved(true, 50) == 60 && wn_bright_from_saved(true, 255) == 60);
    CHECK(WN_BRIGHT_DEFAULT == 60);
    for (int pct = 40, n = 0; n < 8; n++) {
        pct = wn_bright_next(pct);
        CHECK(wn_bright_from_saved(true, pct) == pct); /* every value it gives is one it takes back */
    }
    /* the night face: on unless she turned it off */
    CHECK(wn_nightf_from_saved(false, 0) && wn_nightf_from_saved(true, 1) && !wn_nightf_from_saved(true, 0));
    CHECK(wn_night_face(true, false, true));
    CHECK(!wn_night_face(true, false, false)); /* off: no ember face at night */
    CHECK(!wn_night_face(true, true, true));   /* her touch: the day's face for 90 s */
    CHECK(!wn_night_face(false, false, true));
    /* the NVS keys (at most 15 letters each, and not the older ones) */
    CHECK(strcmp(WN_NVS_BRIGHT, "bright") == 0 && strcmp(WN_NVS_NIGHTF, "nightf") == 0);
    CHECK(strlen(WN_NVS_BRIGHT) <= 15 && strlen(WN_NVS_NIGHTF) <= 15);
    CHECK(strcmp(WN_NVS_BRIGHT, "boot") != 0 && strcmp(WN_NVS_BRIGHT, "off") != 0 && strcmp(WN_NVS_NIGHTF, "rot") != 0);

    /* the Wi-Fi pill: read-only words */
    wn_wifi_text(false, true, 30, buf, sizeof(buf));
    CHECK(strcmp(buf, "Not paired") == 0);
    wn_wifi_text(true, false, 0, buf, sizeof(buf));
    CHECK(strcmp(buf, "Paired") == 0);
    wn_wifi_text(true, true, 59, buf, sizeof(buf));
    CHECK(strcmp(buf, "Paired \xE2\x80\xA2 synced just now") == 0);
    wn_wifi_text(true, true, 12 * 60 + 5, buf, sizeof(buf));
    CHECK(strcmp(buf, "Paired \xE2\x80\xA2 synced 12 min ago") == 0);
    wn_wifi_text(true, true, 3599, buf, sizeof(buf));
    CHECK(strcmp(buf, "Paired \xE2\x80\xA2 synced 59 min ago") == 0);
    wn_wifi_text(true, true, 7300, buf, sizeof(buf));
    CHECK(strcmp(buf, "Paired \xE2\x80\xA2 synced 2 h ago") == 0);
    wn_wifi_text(true, true, 4000000u, buf, sizeof(buf));
    CHECK(strcmp(buf, "Paired") == 0);
    wn_wifi_text(true, true, 359999, buf, sizeof(buf));
    CHECK(strlen(buf) < WN_TEXT_MAX - 1); /* the longest fits */
    wn_storage_text(0, buf, sizeof(buf));
    CHECK(strcmp(buf, "0 KB free") == 0);
    wn_storage_text(812 * 1024ul + 100, buf, sizeof(buf));
    CHECK(strcmp(buf, "812 KB free") == 0);
    wn_storage_text(1024 * 1024ul + 512 * 1024ul, buf, sizeof(buf));
    CHECK(strcmp(buf, "1.5 MB free") == 0);
    /* About's battery line: no gauge on this board, so "about", from the voltage; never a number while charging */
    CHECK(wn_battery_percent(4200) == 100 && wn_battery_percent(4150) == 100 && wn_battery_percent(4149) == 90);
    CHECK(wn_battery_percent(3750) == 50 && wn_battery_percent(3579) == 0 && wn_battery_percent(0) == 0);
    for (int mv = 3000; mv < 4400; mv++) {
        CHECK(wn_battery_percent(mv + 1) >= wn_battery_percent(mv));
        CHECK(wn_battery_percent(mv) >= 0 && wn_battery_percent(mv) <= 100);
    }
    wn_battery_text(true, true, false, 3920, buf, sizeof(buf));
    CHECK(strcmp(buf, "3.92 V") == 0);
    wn_battery_text(true, true, false, 3824, buf, sizeof(buf));
    CHECK(strcmp(buf, "3.82 V") == 0);
    wn_battery_text(true, true, false, 3825, buf, sizeof(buf));
    CHECK(strcmp(buf, "3.83 V") == 0);
    wn_battery_text(true, true, true, 4120, buf, sizeof(buf));
    CHECK(strcmp(buf, "Charging 4.12 V") == 0);
    wn_battery_text(true, false, false, 0, buf, sizeof(buf));
    CHECK(strcmp(buf, "Battery present") == 0);
    wn_battery_text(false, true, false, 3900, buf, sizeof(buf));
    CHECK(strcmp(buf, "No battery") == 0);
    wn_battery_text(true, true, false, 4200, buf, sizeof(buf));
    CHECK(strcmp(buf, "4.20 V") == 0 && strlen(buf) < WN_TEXT_MAX - 1);
    CHECK(strchr(buf, '%') == NULL);
}

static void test_latch(void)
{
    wn_latch_t l = {0};

    CHECK(!wn_latch_tick(&l, 100, 7) && !wn_latch_stop(&l));
    /* a tap on Capture starts it; it stays on by itself */
    wn_latch_start(&l, 1000, 7);
    CHECK(l.on && wn_latch_tick(&l, 1020, 7) && wn_latch_tick(&l, 20000, 7));
    CHECK(wn_capture_want(false, false, l.on));
    /* a tap anywhere (or BOOT) stops it, once */
    CHECK(wn_latch_stop(&l) && !l.on && !wn_latch_stop(&l));
    CHECK(!wn_latch_tick(&l, 20020, 7) && !wn_capture_want(false, false, l.on));
    /* never longer than 30 s */
    wn_latch_start(&l, 5000, 7);
    CHECK(wn_latch_tick(&l, 34999, 7) && !wn_latch_tick(&l, 35000, 7) && !l.on);
    /* the capture refused (no storage, no mic): the latch lets go, so the next tap is a fresh start */
    wn_latch_start(&l, 40000, 7);
    CHECK(wn_latch_tick(&l, 40020, 7) && !wn_latch_tick(&l, 40040, 8) && !l.on);
    /* the clock wrapping round does not end it early */
    wn_latch_start(&l, 0xFFFFFF00u, 9);
    CHECK(wn_latch_tick(&l, 0x00000100u, 9) && !wn_latch_tick(&l, 0xFFFFFF00u + 30000u, 9));
    /* the one "record": BOOT, a still hold, or the latch; nothing = stop */
    CHECK(wn_capture_want(true, false, false) && wn_capture_want(false, true, false) && wn_capture_want(false, false, true));
    CHECK(!wn_capture_want(false, false, false));
    CHECK(WN_LATCH_MAX_MS == 30000);
}

/* A whole touch as main.c runs it: does it record? (hold-to-talk only for a still touch where a hold records) */
static bool touch_records(wn_screen_t scr, bool on_row, int x1, int y1, uint32_t ms)
{
    wn_touch_t t;
    bool want = false;

    wn_touch_begin(&t, 205, 450, 0);
    for (uint32_t at = 20; at <= ms; at += 20) {
        wn_touch_move(&t, 205 + (x1 - 205) * (int)at / (int)ms, 450 + (y1 - 450) * (int)at / (int)ms, at, W, H);
        want = want || (wn_hold_records(scr, on_row, false) && wn_touch_may_hold(&t) && at >= WN_HOLD_MS);
    }
    return want;
}

static void test_capture_against_gestures(void)
{
    CHECK(!touch_records(WN_SCR_HOME, false, 205, 450, 1000)); /* 0.6.3: a still hold on home never records */
    CHECK(!touch_records(WN_SCR_HOME, false, 215, 440, 1000)); /* nor a trembling one */
    CHECK(!touch_records(WN_SCR_HOME, false, 205, 450, 280));  /* a tap */
    CHECK(!touch_records(WN_SCR_HOME, false, 205, 330, 200));  /* the swipe up: never a capture */
    CHECK(!touch_records(WN_SCR_HOME, false, 205, 330, 1000)); /* even when she keeps the finger down after it */
    CHECK(!touch_records(WN_SCR_HOME, false, 100, 450, 250));  /* a swipe left */
    CHECK(!touch_records(WN_SCR_HOME, true, 205, 450, 1000));  /* a long press on a row button is its tap */
    CHECK(!touch_records(WN_SCR_SETTINGS, false, 205, 450, 1000));
    CHECK(!touch_records(WN_SCR_CARDS, false, 205, 450, 1000));
    CHECK(!touch_records(WN_SCR_SUN, false, 205, 450, 1000));
    CHECK(!touch_records(WN_SCR_DAY, false, 205, 450, 1000));
}

static void test_pwr(void)
{
    wn_pwr_t p = {0};

    /* first call only primes (even if bit 3 is set from powering on); never counted */
    CHECK(!wn_pwr_status(&p, WN_PWR_SHORT) && p.primed && p.taps == 0);
    CHECK(wn_pwr_status(&p, WN_PWR_SHORT) && p.taps == 1);
    CHECK(!wn_pwr_status(&p, 0x00) && p.taps == 1);
    CHECK(!wn_pwr_status(&p, 0xF7) && p.taps == 1);
    CHECK(wn_pwr_status(&p, 0xFF) && p.taps == 2);
    CHECK(WN_PWR_SHORT == 0x08u && WN_PWR_IRQ_EN1 == 0x41 && WN_PWR_IRQ_ST1 == 0x49 && WN_PWR_POLL_MS == 100u);
}

/* 0.6.4: the record button. Down after 2 equal reads (20..40 ms), up only after WN_BTN_RELEASE_READS "released"
 * reads in a row; a shorter "released" in the middle of a hold is bridged and counted. */
static void test_btn(void)
{
    wn_btn_t b = {0};

    CHECK(WN_BTN_PRESS_READS == 2 && WN_BTN_RELEASE_READS >= 2 && WN_BTN_RELEASE_READS <= 5); /* <= 100 ms at 20 ms */
    /* held through boot: it never records until it has been seen released (two reads) */
    for (int i = 0; i < 50; i++) {
        CHECK(!wn_btn_step(&b, true));
    }
    CHECK(!wn_btn_step(&b, false) && !b.armed);
    CHECK(!wn_btn_step(&b, true) && !b.armed); /* one released read was a bounce */
    CHECK(!wn_btn_step(&b, false) && !wn_btn_step(&b, false) && b.armed);
    /* a press: the second equal read */
    CHECK(!wn_btn_step(&b, true));
    CHECK(wn_btn_step(&b, true) && b.blips == 0);
    /* one read of noise while up is not a press */
    wn_btn_t idle = {.armed = true};
    CHECK(!wn_btn_step(&idle, true) && !wn_btn_step(&idle, false) && !wn_btn_step(&idle, true) && !wn_btn_step(&idle, false));
    CHECK(idle.blips == 0);
    /* mid-hold "released" reads shorter than the release time: bridged, the hold goes on, each one is counted */
    for (int gap = 1; gap < WN_BTN_RELEASE_READS; gap++) {
        wn_btn_t h = {.armed = true};
        wn_btn_step(&h, true);
        CHECK(wn_btn_step(&h, true));
        for (int i = 0; i < gap; i++) {
            CHECK(wn_btn_step(&h, false)); /* still held */
        }
        CHECK(wn_btn_step(&h, true) && h.blips == gap);
        CHECK(wn_btn_step(&h, true) && h.blips == gap);
        CHECK(wn_btn_step(&h, false) && wn_btn_step(&h, true) && h.blips == gap + 1);
    }
    /* a real release: WN_BTN_RELEASE_READS in a row, and its own reads are not blips */
    wn_btn_t r = {.armed = true};
    wn_btn_step(&r, true);
    wn_btn_step(&r, true);
    for (int i = 1; i < WN_BTN_RELEASE_READS; i++) {
        CHECK(wn_btn_step(&r, false));
    }
    CHECK(!wn_btn_step(&r, false) && r.blips == 0);
    CHECK(!wn_btn_step(&r, false) && !wn_btn_step(&r, false));
    /* the blips of the last hold stay readable until the next press clears them */
    wn_btn_t k = {.armed = true};
    wn_btn_step(&k, true);
    wn_btn_step(&k, true);
    wn_btn_step(&k, false);
    wn_btn_step(&k, true);
    for (int i = 0; i < WN_BTN_RELEASE_READS; i++) {
        wn_btn_step(&k, false);
    }
    CHECK(!k.held && k.blips == 1);
    wn_btn_step(&k, true);
    CHECK(wn_btn_step(&k, true) && k.blips == 0);
    /* the count stops at 255 */
    wn_btn_t s = {.armed = true};
    wn_btn_step(&s, true);
    wn_btn_step(&s, true);
    for (int i = 0; i < 1000; i++) {
        wn_btn_step(&s, false);
        CHECK(wn_btn_step(&s, true));
    }
    CHECK(s.blips == 255);
    /* any sequence: the state only changes after its run of equal reads, and held needs armed */
    uint32_t x = 12345;
    wn_btn_t f = {0};
    int run_up = 0, run_down = 0;
    bool was = false;
    for (int i = 0; i < 20000; i++) {
        x = x * 1664525u + 1013904223u;
        bool raw = ((x >> 16) % 5) < 2 ? !was : was; /* mostly agrees with the state, sometimes flips */
        run_down = raw ? run_down + 1 : 0;
        run_up = raw ? 0 : run_up + 1;
        bool now = wn_btn_step(&f, raw);
        if (now && !was) {
            CHECK(run_down >= WN_BTN_PRESS_READS && f.armed);
        }
        if (!now && was) {
            CHECK(run_up >= WN_BTN_RELEASE_READS);
        }
        was = now;
    }
}

/* 0.6.7: dark boot target (night, day, invalid clock) and ramp steps (0..target, monotonic). */
static void test_boot_ramp(void)
{
    CHECK(WATCH_BASICS == 1);
    /* valid clock, night, night face on: always night_bright regardless of saved brightness */
    CHECK(wn_boot_bright_target(true, true, true, 100, 10) == 10);
    CHECK(wn_boot_bright_target(true, true, true, 40, 10) == 10);
    /* valid clock, night, night face off: matches set_backlight (saved brightness, no jump) */
    CHECK(wn_boot_bright_target(true, true, false, 40, 10) == 40);
    CHECK(wn_boot_bright_target(true, true, false, 60, 10) == 60);
    CHECK(wn_boot_bright_target(true, true, false, 80, 10) == 80);
    CHECK(wn_boot_bright_target(true, true, false, 100, 10) == 100);
    /* valid clock, day: her saved brightness regardless of night face setting */
    CHECK(wn_boot_bright_target(true, false, true, 40, 10) == 40);
    CHECK(wn_boot_bright_target(true, false, true, 60, 10) == 60);
    CHECK(wn_boot_bright_target(true, false, true, 80, 10) == 80);
    CHECK(wn_boot_bright_target(true, false, true, 100, 10) == 100);
    CHECK(wn_boot_bright_target(true, false, false, 80, 10) == 80);
    /* invalid clock: treated as day, never above 60% */
    CHECK(wn_boot_bright_target(false, false, true, 40, 10) == 40);
    CHECK(wn_boot_bright_target(false, false, true, 60, 10) == 60);
    CHECK(wn_boot_bright_target(false, false, true, 80, 10) == 60);
    CHECK(wn_boot_bright_target(false, false, true, 100, 10) == 60);
    CHECK(wn_boot_bright_target(false, true, true, 100, 10) == 60);  /* invalid clock ignores is_night */
    CHECK(wn_boot_bright_target(false, true, false, 100, 10) == 60);

    /* ramp steps: step 0 = 0, last step = target, monotonic */
    static const int targets[] = {0, 10, 40, 60, 80, 100};
    for (size_t t = 0; t < sizeof(targets) / sizeof(targets[0]); t++) {
        int target = targets[t];
        int n = WN_BOOT_RAMP_STEPS;
        int prev = wn_ramp_step(0, n, target);
        CHECK(prev == 0);
        for (int i = 1; i <= n; i++) {
            int cur = wn_ramp_step(i, n, target);
            CHECK(cur >= prev && cur <= target);
            prev = cur;
        }
        CHECK(prev == target);
        CHECK(wn_ramp_step(-1, n, target) == 0);
        CHECK(wn_ramp_step(n + 5, n, target) == target);
    }
    CHECK(wn_ramp_step(1, 0, 60) == 60);
    CHECK(wn_ramp_step(0, 0, 60) == 0);
    /* 0.6.7 (lead's mutant): the ramp is linear, so the first step is dim and the middle is half (no jump up front). */
    CHECK(wn_ramp_step(1, 10, 60) == 6);
    CHECK(wn_ramp_step(5, 10, 60) == 30);
    CHECK(wn_ramp_step(9, 10, 10) == 9);

    /* 0.6.7: panel brightness percent (off, night, dim, invalid clock cap, clock becomes valid -> real level). */
    CHECK(wn_backlight_percent(true, false, true, false, 100, 20, 10) == 0);
    CHECK(wn_backlight_percent(true, true, false, true, 100, 20, 10) == 0);
    CHECK(wn_backlight_percent(false, false, true, true, 100, 20, 10) == 10);   /* night ceiling */
    CHECK(wn_backlight_percent(false, true, true, true, 100, 20, 10) == 10);    /* night ceiling over dim */
    CHECK(wn_backlight_percent(false, true, true, false, 100, 20, 10) == 20);   /* dim */
    CHECK(wn_backlight_percent(false, true, false, false, 100, 20, 10) == 20);  /* dim with invalid clock */
    CHECK(wn_backlight_percent(false, false, false, false, 100, 20, 10) == 60); /* invalid clock capped at 60 */
    CHECK(wn_backlight_percent(false, false, false, false, 80, 20, 10) == 60);
    CHECK(wn_backlight_percent(false, false, false, false, 60, 20, 10) == 60);
    CHECK(wn_backlight_percent(false, false, false, false, 40, 20, 10) == 40);
    CHECK(wn_backlight_percent(false, false, true, false, 100, 20, 10) == 100); /* clock valid -> her real level */
    CHECK(wn_backlight_percent(false, false, true, false, 80, 20, 10) == 80);
    CHECK(wn_backlight_percent(false, false, true, false, 40, 20, 10) == 40);

    /* 0.6.7: hold is a test ONLY when simulated press was injecting at start AND physical BOOT was never pressed. */
    CHECK(wn_hold_is_test(true, false));
    CHECK(!wn_hold_is_test(true, true));
    CHECK(!wn_hold_is_test(false, true));
    CHECK(!wn_hold_is_test(false, false));
}

static void test_clock_grace(void)
{
    wn_clock_t c = {0};

    wn_clock_step(&c, false, false);
    CHECK(!c.valid && !c.night);
    wn_clock_step(&c, true, true);
    for (int i = 0; i < 2; i++) {
        wn_clock_step(&c, false, false);
        CHECK(c.valid && c.night);
        CHECK(wn_backlight_percent(false, false, c.valid, c.night, 100, 20, 10) == 10);
    }
    wn_clock_step(&c, true, false);
    CHECK(c.valid && !c.night && c.misses == 0);
    for (int i = 0; i < 3; i++) {
        wn_clock_step(&c, false, false);
        CHECK(c.valid && !c.night);
        CHECK(wn_backlight_percent(false, false, c.valid, c.night, 100, 20, 10) == 100);
    }
    wn_clock_step(&c, false, false);
    CHECK(!c.valid && !c.night);
    CHECK(wn_backlight_percent(false, false, c.valid, c.night, 100, 20, 10) == 60);
    wn_clock_step(&c, true, true);
    CHECK(c.valid && c.night);
}

int main(void)
{
    test_clock_grace();
    test_boot_ramp();
    test_btn();
    test_touch();
    test_back();
    test_row();
    test_grow();
    test_settings();
    test_latch();
    test_capture_against_gestures();
    test_pwr();
    printf("test_nav: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures == 0 ? 0 : 1;
}
