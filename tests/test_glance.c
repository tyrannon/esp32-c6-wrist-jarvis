/* Host tests for 0.5.1: the Mac's GLANCE line (bounds, bad base64, too long, missing fields, a full-size line that
 * still fits the line path), the stale rule, the text the font can show, the orientation setting (the NVS value ->
 * the rotation), how a touch follows the turned picture (LVGL's transform against esp_lvgl_port's flush), the "Turn
 * screen" chooser, and the touch zones of every screen, upright and sideways. */
#include <stdio.h>
#include <string.h>

#include "watch_cards.h"
#include "watch_glance.h"
#include "watch_layout.h"
#include "watch_proto.h"
#include "watch_sun.h"
#include "watch_wifiline.h"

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

static void b64(const void *data, size_t n, char *out)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *p = data;
    size_t o = 0;

    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)p[i] << 16 | (i + 1 < n ? (unsigned)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[o++] = abc[v >> 18];
        out[o++] = abc[(v >> 12) & 63];
        out[o++] = i + 1 < n ? abc[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? abc[v & 63] : '=';
    }
    out[o] = '\0';
}

/* A GLANCE line from plain text fields (NULL = leave that field out altogether). */
static void make_line(char *line, size_t cap, const char *at, const char *next, const char *wx, const char *room,
                      const char *needs, const char *note)
{
    char enc[4][200];
    const char *text[4] = {next, wx, room, note};
    static const char *const key[4] = {"next", "wx", "room", "note"};
    size_t n = (size_t)snprintf(line, cap, "WATCH1 GLANCE v=1");

    for (int i = 0; i < 4; i++) {
        if (text[i] != NULL) {
            b64(text[i], strlen(text[i]), enc[i]);
        }
    }
    if (at != NULL) {
        n += (size_t)snprintf(line + n, cap - n, " at=%s", at);
    }
    for (int i = 0; i < 3; i++) {
        if (text[i] != NULL) {
            n += (size_t)snprintf(line + n, cap - n, " %s=%s", key[i], enc[i]);
        }
    }
    if (needs != NULL) {
        n += (size_t)snprintf(line + n, cap - n, " needs=%s", needs);
    }
    if (note != NULL) {
        snprintf(line + n, cap - n, " note=%s", enc[3]);
    }
}

static bool all_zero(const wg_glance_t *g)
{
    static const wg_glance_t zero;

    return memcmp(g, &zero, sizeof(zero)) == 0;
}

#define BAD(line_text)                                 \
    do {                                               \
        memset(&g, 0xAA, sizeof(g));                   \
        CHECK(wg_parse((line_text), &g) == WG_BAD);    \
        CHECK(all_zero(&g)); /* nothing half-taken */  \
    } while (0)

static void test_parse(void)
{
    char line[800];
    char big[49 + 1];
    wg_glance_t g;
    wp_cmd_t proto;

    /* a whole line, as the Mac sends it */
    make_line(line, sizeof(line), "1796400000", "Next: busy 10:30-11:00", "52\xC2\xB0 light rain", "Room 71\xC2\xB0", "2",
              "Kitties fed? I'll remind you at 5:30");
    CHECK(wg_parse(line, &g) == WG_OK);
    CHECK(g.have && g.ver == 1 && g.at == 1796400000LL && g.needs == 2);
    CHECK(strcmp(g.next, "Next: busy 10:30-11:00") == 0 && strcmp(g.wx, "52\xC2\xB0 light rain") == 0);
    CHECK(strcmp(g.room, "Room 71\xC2\xB0") == 0 && strcmp(g.note, "Kitties fed? I'll remind you at 5:30") == 0);
    CHECK(wg_valid(&g));
    /* it is not one of the older lines, and Wi-Fi hands it to the one line handler as the cable does */
    CHECK(watch_proto_parse(line, &proto) == WP_NONE);
    CHECK(wwl_net_route(line) == WWL_NET_HANDLE);
    /* CR/LF and spaces at the end are ignored */
    strcat(line, " \r\n");
    CHECK(wg_parse(line, &g) == WG_OK && g.needs == 2);

    /* the fields in any order */
    CHECK(wg_parse("WATCH1 GLANCE note=aGk= needs=7 room= wx= next= at=5 v=1", &g) == WG_OK);
    CHECK(g.at == 5 && g.needs == 7 && strcmp(g.note, "hi") == 0 && g.next[0] == '\0');

    /* empty text fields are allowed (those lines are simply not shown) */
    CHECK(wg_parse("WATCH1 GLANCE v=1 at=1796400000 next= wx= room= needs=0 note=", &g) == WG_OK);
    CHECK(g.have && g.needs == 0 && g.next[0] == '\0' && g.wx[0] == '\0' && g.room[0] == '\0' && g.note[0] == '\0');
    CHECK(wg_valid(&g));
    CHECK(wg_parse("WATCH1 GLANCE v=1 at=1 next= wx= room= needs=99 note=", &g) == WG_OK && g.needs == 99 && g.at == 1);

    /* every field at its most: 4 x 48 bytes. The line is about 330 bytes: it fits the line path (360) */
    memset(big, 'm', 48);
    big[48] = '\0';
    make_line(line, sizeof(line), "9999999999", big, big, big, "99", big);
    CHECK(strlen(line) > 300 && strlen(line) <= WG_LINE_MAX);
    CHECK(WATCH_LINE_MAX >= 360 && WG_LINE_MAX <= WATCH_LINE_MAX); /* the cable's and the session's limit takes it */
    CHECK(wg_parse(line, &g) == WG_OK);
    CHECK(strlen(g.next) == 48 && strlen(g.wx) == 48 && strlen(g.room) == 48 && strlen(g.note) == 48);
    CHECK(strcmp(g.note, big) == 0 && g.needs == 99 && g.at == 9999999999LL && wg_valid(&g));
    CHECK(watch_proto_parse(line, &proto) == WP_NONE && wwl_net_route(line) == WWL_NET_HANDLE);
    /* padded to exactly 360 bytes: still taken; 361: refused */
    while (strlen(line) < WG_LINE_MAX) {
        strcat(line, " ");
    }
    CHECK(strlen(line) == 360 && wg_parse(line, &g) == WG_OK);
    strcat(line, " ");
    BAD(line);

    /* 49 bytes in one field: too long, each field */
    memset(big, 'm', 49);
    big[49] = '\0';
    make_line(line, sizeof(line), "5", big, "a", "b", "1", "c");
    BAD(line);
    make_line(line, sizeof(line), "5", "a", big, "b", "1", "c");
    BAD(line);
    make_line(line, sizeof(line), "5", "a", "b", big, "1", "c");
    BAD(line);
    make_line(line, sizeof(line), "5", "a", "b", "c", "1", big);
    BAD(line);

    /* bad base64 */
    BAD("WATCH1 GLANCE v=1 at=5 next=aGk wx= room= needs=0 note=");      /* not a multiple of 4 */
    BAD("WATCH1 GLANCE v=1 at=5 next=a*k= wx= room= needs=0 note=");     /* a wrong character */
    BAD("WATCH1 GLANCE v=1 at=5 next=aGk=aGk= wx= room= needs=0 note="); /* data after the padding */
    BAD("WATCH1 GLANCE v=1 at=5 next==== wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at=5 next=aGl= wx= room= needs=0 note=");     /* stray bits under the padding */

    /* text that is not text: a NUL, a control character, broken UTF-8 */
    BAD("WATCH1 GLANCE v=1 at=5 next=YQBi wx= room= needs=0 note="); /* "a\0b" */
    BAD("WATCH1 GLANCE v=1 at=5 next=YQpi wx= room= needs=0 note="); /* "a\nb" */
    BAD("WATCH1 GLANCE v=1 at=5 next=YRti wx= room= needs=0 note="); /* an escape */
    BAD("WATCH1 GLANCE v=1 at=5 next=/2E= wx= room= needs=0 note="); /* 0xFF */
    BAD("WATCH1 GLANCE v=1 at=5 next=wg== wx= room= needs=0 note="); /* half a character */
    BAD("WATCH1 GLANCE v=1 at=5 next=wIA= wx= room= needs=0 note="); /* an overlong NUL */

    /* a missing field, each of them */
    make_line(line, sizeof(line), NULL, "a", "b", "c", "1", "d");
    BAD(line);
    make_line(line, sizeof(line), "5", NULL, "b", "c", "1", "d");
    BAD(line);
    make_line(line, sizeof(line), "5", "a", NULL, "c", "1", "d");
    BAD(line);
    make_line(line, sizeof(line), "5", "a", "b", NULL, "1", "d");
    BAD(line);
    make_line(line, sizeof(line), "5", "a", "b", "c", NULL, "d");
    BAD(line);
    make_line(line, sizeof(line), "5", "a", "b", "c", "1", NULL);
    BAD(line);
    BAD("WATCH1 GLANCE at=5 next= wx= room= needs=0 note="); /* no version */
    BAD("WATCH1 GLANCE");
    BAD("WATCH1 GLANCE ");
    BAD("WATCH1 GLANCE\r\n");

    /* out of bounds, twice, unknown, malformed */
    BAD("WATCH1 GLANCE v=2 at=5 next= wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at=0 next= wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at=-5 next= wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at=12345678901 next= wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at=5x next= wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at= next= wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at=5 next= wx= room= needs=100 note=");
    BAD("WATCH1 GLANCE v=1 at=5 next= wx= room= needs=-1 note=");
    BAD("WATCH1 GLANCE v=1 at=5 next= wx= room= needs= note=");
    BAD("WATCH1 GLANCE v=1 at=5 next= wx= room= needs=two note=");
    BAD("WATCH1 GLANCE v=1 at=5 next= wx= room= needs=0 note= note=");
    BAD("WATCH1 GLANCE v=1 at=5 at=6 next= wx= room= needs=0 note=");
    BAD("WATCH1 GLANCE v=1 at=5 next= wx= room= needs=0 note= more=aGk=");
    BAD("WATCH1 GLANCE v=1 at=5 next= wx= room= needs=0 note= junk");
    BAD("WATCH1 GLANCE v=1  at=5 next= wx= room= needs=0 note="); /* two spaces */
    BAD("WATCH1 GLANCE v=1 at=5 NEXT= wx= room= needs=0 note=");

    /* not a GLANCE line at all */
    memset(&g, 0xAA, sizeof(g));
    CHECK(wg_parse("WATCH1 STATUS", &g) == WG_NONE && all_zero(&g));
    CHECK(wg_parse("WATCH1 GLANCEOK", &g) == WG_NONE);
    CHECK(wg_parse("WATCH1 GLANCES v=1", &g) == WG_NONE);
    CHECK(wg_parse("watch1 glance v=1", &g) == WG_NONE);
    CHECK(wg_parse(" WATCH1 GLANCE v=1", &g) == WG_NONE);
    CHECK(wg_parse("", &g) == WG_NONE && wg_parse(NULL, &g) == WG_NONE);

    /* a copy read back from flash is checked again before it is shown */
    CHECK(wg_parse("WATCH1 GLANCE v=1 at=5 next=aGk= wx= room= needs=3 note=", &g) == WG_OK && wg_valid(&g));
    wg_glance_t t = g;
    t.needs = 100;
    CHECK(!wg_valid(&t));
    t = g;
    t.ver = 0;
    CHECK(!wg_valid(&t));
    t = g;
    t.have = false;
    CHECK(!wg_valid(&t));
    t = g;
    t.at = 0;
    CHECK(!wg_valid(&t));
    t = g;
    memset(t.wx, 'x', sizeof(t.wx)); /* no end */
    CHECK(!wg_valid(&t));
    t = g;
    t.note[0] = '\n';
    CHECK(!wg_valid(&t));
    memset(&t, 0, sizeof(t));
    CHECK(!wg_valid(&t) && !wg_valid(NULL));
    memset(&t, 0xFF, sizeof(t));
    CHECK(!wg_valid(&t));
}

static void test_stale(void)
{
    const int64_t at = 1796400000LL;

    CHECK(WG_STALE_S == 10800);
    CHECK(!wg_stale(true, at, at));
    CHECK(!wg_stale(true, at + 60, at));
    CHECK(!wg_stale(true, at + 10800, at)); /* exactly 3 h: not yet */
    CHECK(wg_stale(true, at + 10801, at));  /* older than 3 h */
    CHECK(wg_stale(true, at + 86400, at));
    /* a clock that is not valid cannot say it is fresh */
    CHECK(wg_stale(false, at, at) && wg_stale(false, at + 60, at));
    /* a payload "from the future" by more than 3 h means a clock is wrong: not shown as fresh */
    CHECK(!wg_stale(true, at - 60, at) && !wg_stale(true, at - 10800, at));
    CHECK(wg_stale(true, at - 10801, at));
    /* nothing ever given */
    CHECK(wg_stale(true, at, 0));
}

static void test_show(void)
{
    char out[WG_SHOW_MAX];
    char small[8];

    CHECK(wg_show_text("52\xC2\xB0 \xC2\xB7 light rain", out, sizeof(out)) == strlen(out));
    CHECK(strcmp(out, "52\xC2\xB0 \xE2\x80\xA2 light rain") == 0); /* the middle dot is drawn as the bullet */
    wg_show_text("busy 10:30\xE2\x80\x93" "11:00", out, sizeof(out));
    CHECK(strcmp(out, "busy 10:30-11:00") == 0); /* an en dash */
    wg_show_text("I\xE2\x80\x99ll remind you at 5:30 \xE2\x99\xA1", out, sizeof(out));
    CHECK(strcmp(out, "I'll remind you at 5:30") == 0); /* a curly quote; the heart (not in the font) is left out */
    wg_show_text("wait\xE2\x80\xA6 \xE2\x80\x9Cok\xE2\x80\x9D \xF0\x9F\x90\x88", out, sizeof(out));
    CHECK(strcmp(out, "wait... \"ok\"") == 0);
    wg_show_text("", out, sizeof(out));
    CHECK(out[0] == '\0');
    wg_show_text(NULL, out, sizeof(out));
    CHECK(out[0] == '\0');
    /* never past its buffer, never half a character */
    CHECK(wg_show_text("abcdefghijkl", small, sizeof(small)) == 7 && strcmp(small, "abcdefg") == 0);
    CHECK(wg_show_text("abcdef\xC2\xB0", small, sizeof(small)) == 6 && strcmp(small, "abcdef") == 0);
    /* 48 bytes of the worst case (middle dots: 2 bytes in, 3 out) fit the screen's buffer */
    char dots[49];
    for (int i = 0; i < 48; i += 2) {
        dots[i] = '\xC2';
        dots[i + 1] = '\xB7';
    }
    dots[48] = '\0';
    CHECK(wg_show_text(dots, out, sizeof(out)) == 72);
    CHECK(wg_text_ok("plain") && wg_text_ok("") && wg_text_ok("52\xC2\xB0") && !wg_text_ok(NULL));
    CHECK(!wg_text_ok("a\tb") && !wg_text_ok("a\x7F") && !wg_text_ok("\xC2\x85") && !wg_text_ok("\xED\xA0\x80"));

    /* the needs-you count */
    CHECK(wg_needs_text(0, out, sizeof(out)) == 0 && out[0] == '\0');
    wg_needs_text(1, out, sizeof(out));
    CHECK(strcmp(out, "1 thing needs you") == 0);
    wg_needs_text(2, out, sizeof(out));
    CHECK(strcmp(out, "2 things need you") == 0);
    wg_needs_text(99, out, sizeof(out));
    CHECK(strcmp(out, "99 things need you") == 0);
    CHECK(wg_needs_text(100, out, sizeof(out)) == 0 && out[0] == '\0');
}

static void test_orientation(void)
{
    int w, h, x, y, px, py;

    /* the NVS value -> the rotation; never saved, or anything else, is "as today" */
    CHECK(wl_rot_from_saved(0) == WL_ROT_UP && wl_rot_from_saved(1) == WL_ROT_LEFT);
    CHECK(wl_rot_from_saved(2) == WL_ROT_DOWN && wl_rot_from_saved(3) == WL_ROT_RIGHT);
    CHECK(wl_rot_from_saved(4) == WL_ROT_UP && wl_rot_from_saved(-1) == WL_ROT_UP && wl_rot_from_saved(255) == WL_ROT_UP);
    CHECK(WL_ROT_UP == 0 && WL_ROT_LEFT == 1 && WL_ROT_DOWN == 2 && WL_ROT_RIGHT == 3); /* LVGL's 0 / 90 / 180 / 270 */
    CHECK(!wl_landscape(WL_ROT_UP) && wl_landscape(WL_ROT_LEFT) && !wl_landscape(WL_ROT_DOWN) && wl_landscape(WL_ROT_RIGHT));
    wl_screen_size(WL_ROT_UP, &w, &h);
    CHECK(w == 410 && h == 502);
    wl_screen_size(WL_ROT_DOWN, &w, &h);
    CHECK(w == 410 && h == 502);
    wl_screen_size(WL_ROT_LEFT, &w, &h);
    CHECK(w == 502 && h == 410);
    wl_screen_size(WL_ROT_RIGHT, &w, &h);
    CHECK(w == 502 && h == 410);
    CHECK(strcmp(wl_rot_name(WL_ROT_UP), "Up") == 0 && strcmp(wl_rot_name(WL_ROT_LEFT), "Left") == 0);
    CHECK(strcmp(wl_rot_name(WL_ROT_DOWN), "Down") == 0 && strcmp(wl_rot_name(WL_ROT_RIGHT), "Right") == 0);

    /* where the picture's top-left corner lands on the panel: Left = the picture's top along the panel's left edge */
    wl_to_phys(WL_ROT_UP, 0, 0, &px, &py);
    CHECK(px == 0 && py == 0);
    wl_to_phys(WL_ROT_LEFT, 0, 0, &px, &py);
    CHECK(px == 0 && py == 501);
    wl_to_phys(WL_ROT_LEFT, 501, 0, &px, &py);
    CHECK(px == 0 && py == 0);
    wl_to_phys(WL_ROT_DOWN, 0, 0, &px, &py);
    CHECK(px == 409 && py == 501);
    wl_to_phys(WL_ROT_RIGHT, 0, 0, &px, &py);
    CHECK(px == 409 && py == 0);
    wl_to_phys(WL_ROT_RIGHT, 501, 0, &px, &py);
    CHECK(px == 409 && py == 501);
    /* LVGL's touch transform, by hand (lv_display_rotate_point): 90: x = 502 - py - 1, y = px */
    wl_to_logical(WL_ROT_LEFT, 10, 20, &x, &y);
    CHECK(x == 481 && y == 10);
    wl_to_logical(WL_ROT_DOWN, 10, 20, &x, &y);
    CHECK(x == 399 && y == 481);
    wl_to_logical(WL_ROT_RIGHT, 10, 20, &x, &y);
    CHECK(x == 20 && y == 399);

    /* touch follows the picture: every pixel she sees, touched on the panel, is that pixel again, all four ways */
    for (int rot = 0; rot < WL_ROT_COUNT; rot++) {
        unsigned wrong = 0, off = 0;

        wl_screen_size((wl_rot_t)rot, &w, &h);
        for (int ly = 0; ly < h; ly++) {
            for (int lx = 0; lx < w; lx++) {
                wl_to_phys((wl_rot_t)rot, lx, ly, &px, &py);
                off += px < 0 || py < 0 || px >= WL_PHYS_W || py >= WL_PHYS_H;
                wl_to_logical((wl_rot_t)rot, px, py, &x, &y);
                wrong += x != lx || y != ly;
            }
        }
        CHECK(wrong == 0 && off == 0);
    }
}

static void test_turn(void)
{
    int w, h, cx, cy, px, py;
    wl_rot_t pick;

    /* on the panel itself: the top third is Up, the bottom third Down, the middle Left | Right */
    CHECK(wl_turn_pick_phys(205, 0) == WL_ROT_UP && wl_turn_pick_phys(0, 166) == WL_ROT_UP);
    CHECK(wl_turn_pick_phys(409, 501) == WL_ROT_DOWN && wl_turn_pick_phys(0, 335) == WL_ROT_DOWN);
    CHECK(wl_turn_pick_phys(0, 167) == WL_ROT_LEFT && wl_turn_pick_phys(204, 334) == WL_ROT_LEFT);
    CHECK(wl_turn_pick_phys(205, 167) == WL_ROT_RIGHT && wl_turn_pick_phys(409, 334) == WL_ROT_RIGHT);
    /* four big buttons: each at least 160 px each way, and together they are the whole screen */
    unsigned area[WL_ROT_COUNT] = {0};
    for (py = 0; py < WL_PHYS_H; py++) {
        for (px = 0; px < WL_PHYS_W; px++) {
            area[wl_turn_pick_phys(px, py)]++;
        }
    }
    CHECK(area[WL_ROT_UP] == 410u * 167u && area[WL_ROT_DOWN] == 410u * 167u);
    CHECK(area[WL_ROT_LEFT] == 205u * 168u && area[WL_ROT_RIGHT] == 205u * 168u);

    /* whatever the picture's orientation now, a button stays at the same edge of the watch, its word sits on it,
     * and a tap on the word picks it */
    for (int now = 0; now < WL_ROT_COUNT; now++) {
        wl_screen_size((wl_rot_t)now, &w, &h);
        for (int b = 0; b < WL_ROT_COUNT; b++) {
            wl_turn_label_pos((wl_rot_t)now, (wl_rot_t)b, &cx, &cy);
            CHECK(cx >= 40 && cy >= 40 && cx < w - 40 && cy < h - 40); /* room for the word */
            CHECK(wl_turn_pick((wl_rot_t)now, cx, cy, &pick) && pick == (wl_rot_t)b);
            wl_to_phys((wl_rot_t)now, cx, cy, &px, &py);
            CHECK(wl_turn_pick_phys(px, py) == (wl_rot_t)b);
        }
        /* the title in the middle is clear of every word */
        for (int b = 0; b < WL_ROT_COUNT; b++) {
            wl_turn_label_pos((wl_rot_t)now, (wl_rot_t)b, &cx, &cy);
            int dx = cx - w / 2, dy = cy - h / 2;
            CHECK(dx * dx + dy * dy >= 100 * 100);
        }
        /* off the screen is no tap */
        CHECK(!wl_turn_pick((wl_rot_t)now, -1, 5, &pick) && !wl_turn_pick((wl_rot_t)now, w, 5, &pick));
        CHECK(!wl_turn_pick((wl_rot_t)now, 5, h, &pick) && !wl_turn_pick((wl_rot_t)now, 5, -1, &pick));
    }
    /* sideways with the top at the panel's left: the panel's top edge is the picture's right edge, so "Up" (back to
     * today's way) is the right third of the picture */
    CHECK(wl_turn_pick(WL_ROT_LEFT, 480, 205, &pick) && pick == WL_ROT_UP);
    CHECK(wl_turn_pick(WL_ROT_LEFT, 20, 205, &pick) && pick == WL_ROT_DOWN);
    CHECK(wl_turn_pick(WL_ROT_LEFT, 251, 20, &pick) && pick == WL_ROT_LEFT);
    CHECK(wl_turn_pick(WL_ROT_LEFT, 251, 390, &pick) && pick == WL_ROT_RIGHT);
    CHECK(wl_turn_pick(WL_ROT_RIGHT, 20, 205, &pick) && pick == WL_ROT_UP);
    CHECK(wl_turn_pick(WL_ROT_DOWN, 205, 480, &pick) && pick == WL_ROT_UP);
    CHECK(wl_turn_pick(WL_ROT_UP, 205, 20, &pick) && pick == WL_ROT_UP);
}

/* Home's three tap zones over the whole picture: counted, never overlapping, never off the picture. */
static void home_zones(bool land, int w, int h, unsigned *core, unsigned *cards, unsigned *turn, unsigned *overlap)
{
    *core = *cards = *turn = *overlap = 0;
    for (int y = -2; y < h + 2; y++) {
        for (int x = -2; x < w + 2; x++) {
            bool a = wl_home_core_zone(land, x, y, w, h);
            bool b = wl_home_cards_zone(land, x, y, w, h);
            bool c = wl_home_turn_zone(land, x, y, w, h);
            bool out = x < 0 || y < 0 || x >= w || y >= h;

            *core += a;
            *cards += b;
            *turn += c;
            *overlap += (a + b + c > 1) || (out && (a || b || c));
        }
    }
}

static void test_home_zones(void)
{
    unsigned core, cards, turn, overlap;
    const wl_home_t *p = wl_home(false);
    const wl_home_t *l = wl_home(true);

    /* upright: exactly as 0.5.0 (the core 130..279 x 66..215, the Cards button the right half from 402 down) */
    CHECK(p->core_cx == 205 && p->core_cy == 141 && p->band_top == 402 && p->time_y == 258 && p->date_y == 326);
    CHECK(p->brand_y == 22 && p->battery_y == 357 && p->wait_y == 378 && p->cap_title_y == 300 && p->cap_sub_y == 346);
    CHECK(p->capture_cx == 205 - 70 && p->cards_cx == 205 + 67 && p->band_label_y == 423 && p->band_rule_w == 262);
    CHECK(wl_home_core_zone(false, 130, 66, 410, 502) && wl_home_core_zone(false, 279, 215, 410, 502));
    CHECK(!wl_home_core_zone(false, 129, 141, 410, 502) && !wl_home_core_zone(false, 205, 216, 410, 502));
    CHECK(wl_home_cards_zone(false, 300, 440, 410, 502) && !wl_home_cards_zone(false, 100, 440, 410, 502));
    CHECK(wl_home_cards_zone(false, 205, 402, 410, 502) && !wl_home_cards_zone(false, 300, 401, 410, 502));
    for (int y = 0; y < 502; y++) {
        for (int x = 0; x < 410; x++) {
            if (wl_home_core_zone(false, x, y, 410, 502) != ws_tap_turns(WS_FACE_HOME, x, y, 410, 502, 205, 141, 150) ||
                wl_home_cards_zone(false, x, y, 410, 502) != wc_home_cards_zone(x, y, 410, 502, 402)) {
                CHECK(false);
                return;
            }
        }
    }
    /* the battery arc's corner (top-right): a big zone, right of the core, down to the core's foot */
    CHECK(wl_home_turn_zone(false, 409, 0, 410, 502) && wl_home_turn_zone(false, 280, 215, 410, 502));
    CHECK(wl_home_turn_zone(false, 281, 44, 410, 502)); /* the Wi-Fi glyph is in it */
    CHECK(!wl_home_turn_zone(false, 279, 100, 410, 502) && !wl_home_turn_zone(false, 300, 216, 410, 502));
    CHECK(!wl_home_turn_zone(false, 205, 20, 410, 502) && !wl_home_turn_zone(false, 205, 280, 410, 502));
    home_zones(false, 410, 502, &core, &cards, &turn, &overlap);
    CHECK(core == 150u * 150u && cards == 205u * 100u && turn == 130u * 216u && overlap == 0);

    /* sideways (l1-face.png): the core left, the time right, Capture | Cards halves under the rule */
    CHECK(l->core_cx == 128 && l->core_cy == 185 && l->text_cx > 251 && l->band_top == 313);
    CHECK(l->capture_cx < 251 && l->cards_cx > 251 && l->band_label_y > l->band_top);
    CHECK(wl_home_core_zone(true, 128, 185, 502, 410) && wl_home_core_zone(true, 53, 110, 502, 410));
    CHECK(wl_home_core_zone(true, 202, 259, 502, 410) && !wl_home_core_zone(true, 203, 185, 502, 410));
    CHECK(!wl_home_core_zone(true, 347, 175, 502, 410)); /* the time does not turn the page */
    CHECK(wl_home_cards_zone(true, 363, 349, 502, 410) && wl_home_cards_zone(true, 251, 313, 502, 410));
    CHECK(wl_home_cards_zone(true, 501, 409, 502, 410));
    CHECK(!wl_home_cards_zone(true, 139, 349, 502, 410) && !wl_home_cards_zone(true, 363, 312, 502, 410));
    /* the battery arc's corner sideways: the left half above the core */
    CHECK(wl_home_turn_zone(true, 0, 0, 502, 410) && wl_home_turn_zone(true, 128, 100, 502, 410));
    CHECK(wl_home_turn_zone(true, 250, 109, 502, 410));
    CHECK(!wl_home_turn_zone(true, 251, 50, 502, 410) && !wl_home_turn_zone(true, 128, 110, 502, 410));
    CHECK(!wl_home_turn_zone(true, 347, 175, 502, 410) && !wl_home_turn_zone(true, 363, 349, 502, 410));
    home_zones(true, 502, 410, &core, &cards, &turn, &overlap);
    CHECK(core == 150u * 150u && cards == 251u * 97u && turn == 251u * 110u && overlap == 0);
    /* both ways the core's square, its arc (184 px) and the listening rings (to 128 px) are on the picture */
    CHECK(p->core_cx - 128 >= 0 && p->core_cx + 128 <= 410 && p->core_cy - 128 >= 0);
    CHECK(l->core_cx - 128 >= 0 && l->core_cy - 128 >= 0 && l->core_cy + 128 <= l->band_top);
}

static void test_card_zones(void)
{
    const wl_card_t *p = wl_card(false);
    const wl_card_t *l = wl_card(true);
    unsigned differ = 0;

    /* upright: watch_cards.c's zones, to the pixel (0.3.0's), and 0.5.0's places */
    for (int y = -1; y <= 502; y++) {
        for (int x = -1; x <= 410; x++) {
            differ += wl_tap_card(false, false, x, y, 410, 502) != wc_tap_front(x, y, 410, 502);
            differ += wl_tap_card(false, true, x, y, 410, 502) != wc_tap_back(x, y, 410, 502);
        }
    }
    CHECK(differ == 0);
    CHECK(p->sun_cy == 98 && p->sun_scale == 120 && p->word_cy == 255 && p->flip_y == 398 && p->pills);
    CHECK(p->back_top == 150 && p->back_bottom == 345 && p->button_y == 360 && p->again_x == 46 && p->good_x == 214);

    /* sideways, the front (l2-card.png): the top 25% goes home, anywhere else flips */
    CHECK(wl_tap_card(true, false, 251, 0, 502, 410) == WC_TAP_HOME);
    CHECK(wl_tap_card(true, false, 0, 101, 502, 410) == WC_TAP_HOME);
    CHECK(wl_tap_card(true, false, 251, 102, 502, 410) == WC_TAP_FLIP);
    CHECK(wl_tap_card(true, false, 251, 205, 502, 410) == WC_TAP_FLIP);
    CHECK(wl_tap_card(true, false, 501, 409, 502, 410) == WC_TAP_FLIP);
    /* sideways, the back (l3-card-back.png): Again | Good are the halves of the bottom 30% */
    CHECK(wl_tap_card(true, true, 251, 50, 502, 410) == WC_TAP_HOME);
    CHECK(wl_tap_card(true, true, 251, 150, 502, 410) == WC_TAP_NONE);
    CHECK(wl_tap_card(true, true, 100, 286, 502, 410) == WC_TAP_NONE);
    CHECK(wl_tap_card(true, true, 0, 287, 502, 410) == WC_TAP_AGAIN);
    CHECK(wl_tap_card(true, true, 250, 409, 502, 410) == WC_TAP_AGAIN);
    CHECK(wl_tap_card(true, true, 251, 287, 502, 410) == WC_TAP_GOOD);
    CHECK(wl_tap_card(true, true, 501, 409, 502, 410) == WC_TAP_GOOD);
    /* off the picture is no tap */
    CHECK(wl_tap_card(true, true, -1, 300, 502, 410) == WC_TAP_NONE && wl_tap_card(true, true, 502, 300, 502, 410) == WC_TAP_NONE);
    CHECK(wl_tap_card(true, false, 10, 410, 502, 410) == WC_TAP_NONE && wl_tap_card(true, false, 10, -1, 502, 410) == WC_TAP_NONE);
    /* big targets: each button is 251 x 123, the home band 502 x 102 */
    unsigned again = 0, good = 0, home = 0;
    for (int y = 0; y < 410; y++) {
        for (int x = 0; x < 502; x++) {
            wc_tap_t t = wl_tap_card(true, true, x, y, 502, 410);
            again += t == WC_TAP_AGAIN;
            good += t == WC_TAP_GOOD;
            home += t == WC_TAP_HOME;
        }
    }
    CHECK(again == 251u * 123u && good == 251u * 123u && home == 502u * 102u);
    /* the words sit on their buttons, and the small core inside the home band */
    CHECK(!l->pills && l->sun_cy < 102 && l->word_cy > 102 && l->back_top < l->back_bottom && l->back_bottom <= 313);
    CHECK(wl_tap_card(true, true, l->again_x + 75, l->button_y + 34, 502, 410) == WC_TAP_AGAIN);
    CHECK(wl_tap_card(true, true, l->good_x + 75, l->button_y + 34, 502, 410) == WC_TAP_GOOD);
    CHECK(l->button_y + 68 <= 410 && l->again_x >= 0 && l->good_x + 150 <= 502);
    CHECK(wc_tap_back(p->again_x + 75, p->button_y + 34, 410, 502) == WC_TAP_AGAIN);
    CHECK(wc_tap_back(p->good_x + 75, p->button_y + 34, 410, 502) == WC_TAP_GOOD);
}

static void test_face_layouts(void)
{
    /* the big sun and the glance: a tap anywhere turns the page, both ways */
    for (int land = 0; land < 2; land++) {
        int w = land ? 502 : 410, h = land ? 410 : 502;
        const wl_home_t *hg = wl_home(land);
        const wl_sun_t *sg = wl_sun(land);
        const wl_glance_t *gg = wl_glance(land);

        for (int f = WS_FACE_SUN; f <= WS_FACE_GLANCE; f++) {
            CHECK(ws_tap_turns((ws_face_t)f, 0, 0, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
            CHECK(ws_tap_turns((ws_face_t)f, w - 1, h - 1, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
            CHECK(!ws_tap_turns((ws_face_t)f, w, h - 1, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
            CHECK(!ws_tap_turns((ws_face_t)f, 0, h, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
        }
        /* the big sun: its disc (radius about 170 of the 180 px half-image) stays on the picture at the breath's
         * and the drift's most, centred across, and the small time is under it, on the picture */
        int reach = 170 * WS_SCALE_MAX / 256 + WS_DRIFT_PX;
        CHECK(sg->cx == w / 2 && sg->cy - reach >= 0 && sg->cx - reach >= 0 && sg->cx + reach <= w);
        CHECK(sg->cy + reach <= sg->time_y + WS_DRIFT_PX && sg->time_y + 34 + WS_DRIFT_PX <= h);
        /* the glance: every line and both rules are on the picture, the lines top to bottom without overlap */
        CHECK(gg->sun_cy - 30 >= 0 && gg->time_y > gg->sun_cy - 30 && gg->date_y >= gg->time_y + 54);
        CHECK(gg->rule1_x >= 0 && gg->rule1_x + gg->rule1_w <= w && gg->rule2_x + gg->rule2_w <= w);
        for (int i = 0; i < WL_LINE_COUNT; i++) {
            const wl_line_t *ln = &gg->line[i];
            CHECK(ln->icon_x >= 0 && ln->text_x >= ln->icon_x + 20 && ln->text_x + ln->text_w <= w - 10);
            CHECK(ln->rows >= 1 && ln->y >= 0 && ln->y + ln->rows * 24 <= h);
            for (int k = 0; k < i; k++) {
                const wl_line_t *up = &gg->line[k];
                bool same_column = up->text_x == ln->text_x;
                CHECK(!same_column || up->y + up->rows * 24 <= ln->y);
            }
        }
        CHECK(gg->stale_x >= 0 && gg->stale_x < w && gg->stale_y >= 0 && gg->stale_y < h);
    }
    CHECK(wl_sun(false)->cy == 502 / 2 - 20 && wl_sun(false)->time_y == 430); /* upright: as 0.5.0 */
    CHECK(!wl_glance(false)->text_left && wl_glance(false)->split_h == 0);
    CHECK(wl_glance(true)->text_left && wl_glance(true)->split_h > 0);
}

int main(void)
{
    test_parse();
    test_stale();
    test_show();
    test_orientation();
    test_turn();
    test_home_zones();
    test_card_zones();
    test_face_layouts();
    printf("test_glance: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures == 0 ? 0 : 1;
}
