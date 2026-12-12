/* Host tests for 0.5.2: the Mac's CREW and DAY lines (bounds, bad ids, too many, missing or doubled fields, the line
 * path they share with the cable and the Wi-Fi session), their stale rules, where the moons sit (evenly, inside the
 * screen upright and sideways), which moon a tap is on, the day arc's maths (before sunrise, during, after sunset),
 * the "in Xh Ym" text and the other short texts, and the faces' cycle. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "watch_cards.h"
#include "watch_faces.h"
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

#define BULLET "\xE2\x80\xA2"

static bool all_zero(const void *p, size_t n)
{
    const unsigned char *b = p;

    for (size_t i = 0; i < n; i++) {
        if (b[i] != 0) {
            return false;
        }
    }
    return true;
}

static wf_kind_t crew(const char *line, wf_crew_t *out)
{
    wf_kind_t kind;

    memset(out, 0xA5, sizeof(*out));
    kind = wf_crew_parse(line, out);
    if (kind != WF_OK) {
        CHECK(all_zero(out, sizeof(*out))); /* nothing half-taken */
    }
    return kind;
}

static wf_kind_t day(const char *line, wf_day_t *out)
{
    wf_kind_t kind;

    memset(out, 0xA5, sizeof(*out));
    kind = wf_day_parse(line, out);
    if (kind != WF_OK) {
        CHECK(all_zero(out, sizeof(*out)));
    }
    return kind;
}

static void test_crew_parse(void)
{
    wf_crew_t c;
    wp_cmd_t proto;
    wg_glance_t glance;
    wc_cmd_t card;
    char line[600];

    CHECK(crew("WATCH1 CREW v=1 at=1796400000 a=JARVIS:w,ULTRON:r,MOCHI:n,8B:w", &c) == WF_OK);
    CHECK(c.have && c.n == 4 && c.at == 1796400000);
    CHECK(strcmp(c.moon[0].id, "JARVIS") == 0 && c.moon[0].state == WF_WORK);
    CHECK(strcmp(c.moon[1].id, "ULTRON") == 0 && c.moon[1].state == WF_REST);
    CHECK(strcmp(c.moon[2].id, "MOCHI") == 0 && c.moon[2].state == WF_NEEDS);
    CHECK(strcmp(c.moon[3].id, "8B") == 0 && c.moon[3].state == WF_WORK);
    /* any order, trailing CR/LF/spaces, nobody at all */
    CHECK(crew("WATCH1 CREW a=A-1:r at=5 v=1\r\n", &c) == WF_OK && c.n == 1 && c.at == 5 && strcmp(c.moon[0].id, "A-1") == 0);
    CHECK(crew("WATCH1 CREW v=1 at=1796400000 a=  ", &c) == WF_OK && c.have && c.n == 0);
    /* the longest id, and twelve of them: taken, and within the line's limit */
    CHECK(crew("WATCH1 CREW v=1 at=1 a=ABCDEFGHIJKL:w", &c) == WF_OK && strlen(c.moon[0].id) == 12);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=ABCDEFGHIJKLM:w", &c) == WF_BAD); /* 13 */
    size_t n = (size_t)snprintf(line, sizeof(line), "WATCH1 CREW v=1 at=9999999999 a=");
    for (int i = 0; i < 12; i++) {
        n += (size_t)snprintf(line + n, sizeof(line) - n, "%sAGENT-%05d%c:%c", i ? "," : "", i, 'A' + i, "wrn"[i % 3]);
    }
    CHECK(n <= WF_LINE_MAX && WF_LINE_MAX <= WATCH_LINE_MAX);
    CHECK(crew(line, &c) == WF_OK && c.n == 12 && c.moon[11].state == WF_NEEDS && strlen(c.moon[11].id) == 12);
    /* the line path: not a 0.2.0 line, not a glance, not a card line; taken over Wi-Fi too */
    CHECK(watch_proto_parse(line, &proto) == WP_NONE && wg_parse(line, &glance) == WG_NONE);
    CHECK(wc_parse(line, &card) == WC_NONE && wwl_net_route(line) == WWL_NET_HANDLE);
    /* thirteen: too many */
    snprintf(line + n, sizeof(line) - n, ",EXTRA:w");
    CHECK(crew(line, &c) == WF_BAD);
    /* too long a line */
    memset(line, 0, sizeof(line));
    n = (size_t)snprintf(line, sizeof(line), "WATCH1 CREW v=1 at=1 a=A:w");
    memset(line + n, ' ', WF_LINE_MAX + 1 - n);
    CHECK(strlen(line) == WF_LINE_MAX + 1 && crew(line, &c) == WF_BAD);
    line[WF_LINE_MAX] = '\0';
    CHECK(crew(line, &c) == WF_OK && c.n == 1);

    /* bad ids */
    CHECK(crew("WATCH1 CREW v=1 at=1 a=jarvis:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=JAR_VIS:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=JAR VIS:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=J\xC3\x84R:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:w,A:r", &c) == WF_BAD); /* the same name twice */
    /* bad states and bad lists */
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:x", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:W", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:ww", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:w,", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=,A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:w,,B:r", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:w;B:r", &c) == WF_BAD);
    /* bad or missing fields */
    CHECK(crew("WATCH1 CREW", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW at=1 a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=2 at=1 a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=0 a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=-5 a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=12345678901 a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1x a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:w a=B:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 a=A:w x=1", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1  at=1 a=A:w", &c) == WF_BAD);
    CHECK(crew("WATCH1 CREW v=1 at=1 =A:w", &c) == WF_BAD);
    /* not this line */
    CHECK(crew("WATCH1 CREWOK", &c) == WF_NONE && crew("WATCH1 CREWS v=1 at=1 a=A:w", &c) == WF_NONE);
    CHECK(crew("WATCH1 DAY v=1 at=1 rise=1 set=2 wins=0", &c) == WF_NONE && crew("WATCH1 STATUS", &c) == WF_NONE);
    CHECK(crew("", &c) == WF_NONE && crew(NULL, &c) == WF_NONE && crew("watch1 crew v=1 at=1 a=A:w", &c) == WF_NONE);
}

static void test_day_parse(void)
{
    wf_day_t d;
    wp_cmd_t proto;
    wg_glance_t glance;
    wc_cmd_t card;
    const char *good = "WATCH1 DAY v=1 at=1796400000 rise=432 set=1012 wins=3";

    CHECK(day(good, &d) == WF_OK && d.have && d.at == 1796400000 && d.rise == 432 && d.set == 1012 && d.wins == 3);
    CHECK(watch_proto_parse(good, &proto) == WP_NONE && wg_parse(good, &glance) == WG_NONE);
    CHECK(wc_parse(good, &card) == WC_NONE && wwl_net_route(good) == WWL_NET_HANDLE);
    CHECK(day("WATCH1 DAY wins=99 set=1439 rise=0 at=9999999999 v=1 \r\n", &d) == WF_OK && d.rise == 0 && d.set == 1439 && d.wins == 99);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=0 set=1 wins=0", &d) == WF_OK && d.wins == 0);
    /* bounds */
    CHECK(day("WATCH1 DAY v=1 at=1 rise=1440 set=1441 wins=0", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=400 set=1440 wins=0", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=400 set=1000 wins=100", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=-1 set=1000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=400 set=10000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=0 rise=400 set=1000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=12345678901 rise=400 set=1000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=7:12 set=1000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise= set=1000 wins=1", &d) == WF_BAD);
    /* sunrise is before sunset */
    CHECK(day("WATCH1 DAY v=1 at=1 rise=1000 set=400 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=700 set=700 wins=1", &d) == WF_BAD);
    /* missing, doubled, unknown */
    CHECK(day("WATCH1 DAY", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=400 set=1000", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY at=1 rise=400 set=1000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=3 at=1 rise=400 set=1000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=400 rise=401 set=1000 wins=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=400 set=1000 wins=1 moon=1", &d) == WF_BAD);
    CHECK(day("WATCH1 DAY v=1 at=1 rise=400 set=1000 wins=1 junk", &d) == WF_BAD);
    /* not this line */
    CHECK(day("WATCH1 DAYOK", &d) == WF_NONE && day("WATCH1 DAYS v=1", &d) == WF_NONE && day(NULL, &d) == WF_NONE);
    CHECK(day("WATCH1 CREW v=1 at=1 a=A:w", &d) == WF_NONE && day("WARDEN1 DAY v=1", &d) == WF_NONE);
    /* too long */
    char line[WF_LINE_MAX + 8];
    size_t n = (size_t)snprintf(line, sizeof(line), "%s", good);
    memset(line + n, ' ', WF_LINE_MAX + 1 - n);
    line[WF_LINE_MAX + 1] = '\0';
    CHECK(day(line, &d) == WF_BAD);
    line[WF_LINE_MAX] = '\0';
    CHECK(day(line, &d) == WF_OK && d.wins == 3);
}

static void test_crew_state(void)
{
    wf_crew_t c, none;
    char buf[WF_TEXT_MAX];
    const int64_t at = 1796400000;

    /* stale: older than 30 min, either way, or no clock */
    CHECK(!wf_crew_stale(true, at, at) && !wf_crew_stale(true, at + 1800, at) && wf_crew_stale(true, at + 1801, at));
    CHECK(!wf_crew_stale(true, at - 1800, at) && wf_crew_stale(true, at - 1801, at));
    CHECK(wf_crew_stale(false, at, at) && wf_crew_stale(true, at, 0));

    CHECK(wf_crew_parse("WATCH1 CREW v=1 at=1796400000 a=JARVIS:w,ULTRON:r,MOCHI:n,8B:w,ROCKLOBSTER-1:w", &c) == WF_BAD);
    CHECK(wf_crew_parse("WATCH1 CREW v=1 at=1796400000 a=JARVIS:w,ULTRON:r,MOCHI:n,8B:w,ROCKLOBSTER1:w", &c) == WF_OK);
    memset(&none, 0, sizeof(none));
    CHECK(wf_crew_lit(&c, false) == 3 && wf_crew_lit(&c, true) == 0 && wf_crew_lit(&none, false) == 0 && wf_crew_lit(NULL, false) == 0);
    /* stale: every moon is shown resting (never fake activity, never a stale "needs you") */
    for (int i = 0; i < c.n; i++) {
        CHECK(wf_moon_shown(&c.moon[i], true) == WF_REST);
        CHECK(wf_moon_shown(&c.moon[i], false) == (wf_state_t)c.moon[i].state);
    }
    CHECK(wf_moon_shown(NULL, false) == WF_REST);

    CHECK(wf_crew_text(&c, false, buf, sizeof(buf)) > 0 && strcmp(buf, "3 of the crew working for you") == 0);
    CHECK(wf_crew_text(&c, true, buf, sizeof(buf)) > 0 && strcmp(buf, BULLET) == 0);
    CHECK(wf_crew_text(&none, false, buf, sizeof(buf)) == 0 && buf[0] == '\0');
    CHECK(wf_crew_text(&c, false, buf, 8) == 0 && buf[0] == '\0'); /* never half a text */
    wf_crew_t rest;
    CHECK(wf_crew_parse("WATCH1 CREW v=1 at=1 a=A:r,B:n", &rest) == WF_OK);
    CHECK(wf_crew_text(&rest, false, buf, sizeof(buf)) > 0 && strcmp(buf, "The crew is resting") == 0);
    CHECK(wf_crew_parse("WATCH1 CREW v=1 at=1 a=", &rest) == WF_OK);
    CHECK(wf_crew_text(&rest, false, buf, sizeof(buf)) > 0 && strcmp(buf, "The crew is resting") == 0);
    /* twelve working: the longest line still fits */
    char line[400];
    size_t n = (size_t)snprintf(line, sizeof(line), "WATCH1 CREW v=1 at=1 a=");
    for (int i = 0; i < 12; i++) {
        n += (size_t)snprintf(line + n, sizeof(line) - n, "%sM%d:w", i ? "," : "", i);
    }
    CHECK(wf_crew_parse(line, &rest) == WF_OK && wf_crew_lit(&rest, false) == 12);
    CHECK(strcmp((wf_crew_text(&rest, false, buf, sizeof(buf)), buf), "12 of the crew working for you") == 0);

    /* a tapped moon's one line */
    CHECK(strcmp((wf_moon_text(&c.moon[0], false, buf, sizeof(buf)), buf), "JARVIS " BULLET " working") == 0);
    CHECK(strcmp((wf_moon_text(&c.moon[1], false, buf, sizeof(buf)), buf), "ULTRON " BULLET " resting") == 0);
    CHECK(strcmp((wf_moon_text(&c.moon[2], false, buf, sizeof(buf)), buf), "MOCHI " BULLET " needs you") == 0);
    CHECK(strcmp((wf_moon_text(&c.moon[4], false, buf, sizeof(buf)), buf), "ROCKLOBSTER1 " BULLET " working") == 0);
    CHECK(strcmp((wf_moon_text(&c.moon[2], true, buf, sizeof(buf)), buf), "MOCHI") == 0); /* stale: who, not what */
    CHECK(wf_moon_text(NULL, false, buf, sizeof(buf)) == 0 && buf[0] == '\0');
    CHECK(wf_moon_text(&c.moon[0], false, buf, 5) == 0 && buf[0] == '\0');
    /* the name beside a lit moon: at most 10 characters */
    CHECK(strcmp((wf_moon_name(&c.moon[0], buf, sizeof(buf)), buf), "JARVIS") == 0);
    CHECK(strcmp((wf_moon_name(&c.moon[4], buf, sizeof(buf)), buf), "ROCKLOBSTE") == 0 && strlen(buf) == WF_NAME_SHOW);
    CHECK(strcmp((wf_moon_name(&c.moon[3], buf, sizeof(buf)), buf), "8B") == 0);
    /* the pulse: soft, never off, never full */
    int lo = 255, hi = 0;
    for (uint32_t ms = 0; ms < 3 * WF_PULSE_MS; ms += 7) {
        int opa = wf_pulse_opa(ms);
        lo = opa < lo ? opa : lo;
        hi = opa > hi ? opa : hi;
    }
    CHECK(lo >= 40 && lo <= 45 && hi <= 200 && hi >= 195);
    CHECK(wf_pulse_opa(0) == wf_pulse_opa(WF_PULSE_MS) && wf_pulse_opa(0xFFFFFFFFu) >= 40);
    /* the colours: lit is warm, brighter than dim */
    CHECK(WF_COLOR_LIT == 0xF0A050 && WF_COLOR_DIM == 0x5A4A40);
}

static int isqrt(int v)
{
    int r = 0;

    while ((r + 1) * (r + 1) <= v) {
        r++;
    }
    return r;
}

static void test_moons(void)
{
    for (int land = 0; land < 2; land++) {
        int w = land ? 502 : 410;
        int h = land ? 410 : 502;
        const wf_crew_geo_t *g = wf_crew_geo(land);

        /* the ring and the core inside it are on the picture; the core fits inside the ring with room for the moons */
        CHECK(g->ring_cx - g->ring_r - WF_MOON_HIT >= -8 && g->ring_cx + g->ring_r + WF_MOON_SIZE / 2 <= w);
        CHECK(g->ring_cy - g->ring_r - WF_MOON_SIZE / 2 - WF_LABEL_GAP - 17 >= 0);
        CHECK(g->ring_cy + g->ring_r + WF_MOON_SIZE / 2 + WF_LABEL_GAP + 17 <= h);
        CHECK(75 * g->sun_scale / 256 + WF_MOON_SIZE / 2 + 30 <= g->ring_r);
        /* the texts are on the picture and do not sit on the ring's moons */
        CHECK(g->text_cx - g->line_w / 2 >= 0 && g->text_cx + g->line_w / 2 <= w);
        CHECK(g->time_y + 54 <= g->date_y && g->date_y + 24 <= g->line_y && g->tap_y + 24 <= h);
        if (land) {
            CHECK(g->text_cx - g->line_w / 2 >= g->ring_cx + g->ring_r + WF_MOON_SIZE / 2);
            CHECK(g->label_max_x <= g->text_cx - g->line_w / 2 && g->line_y + 2 * 24 <= g->tap_y);
            CHECK(g->tap_y >= g->ring_cy + g->ring_r + WF_MOON_SIZE / 2); /* "under the ring" */
        } else {
            CHECK(g->time_y >= g->ring_cy + g->ring_r + WF_MOON_SIZE / 2 + WF_LABEL_GAP + 17);
            CHECK(g->line_y + 24 <= g->tap_y);
        }
        for (int n = 1; n <= WF_CREW_MAX; n++) {
            int px[WF_CREW_MAX], py[WF_CREW_MAX];
            int min_gap = 1 << 30, max_gap = 0;

            for (int i = 0; i < n; i++) {
                CHECK(wf_moon_pos(land, n, i, &px[i], &py[i]));
                /* on the ring (within a pixel), the whole disc on the picture */
                int dx = px[i] - g->ring_cx, dy = py[i] - g->ring_cy;
                int d2 = dx * dx + dy * dy;
                CHECK(d2 >= (g->ring_r - 1) * (g->ring_r - 1) && d2 <= (g->ring_r + 1) * (g->ring_r + 1));
                CHECK(px[i] - WF_MOON_SIZE / 2 >= 0 && px[i] + WF_MOON_SIZE / 2 < w);
                CHECK(py[i] - WF_MOON_SIZE / 2 >= 0 && py[i] + WF_MOON_SIZE / 2 < h);
                /* a tap on its centre, and anywhere 20 px from it, is on it; 24 px away is not */
                CHECK(wf_moon_hit(land, n, px[i], py[i]) == i);
                CHECK(wf_moon_hit(land, n, px[i] + 20, py[i]) == i && wf_moon_hit(land, n, px[i], py[i] - 20) == i);
                CHECK(wf_moon_hit(land, n, px[i] - 15, py[i] + 15) == i);
                if (n == 1) {
                    CHECK(wf_moon_hit(land, n, px[i] + 24, py[i]) == -1 && wf_moon_hit(land, n, px[i], py[i] + 23) == -1);
                }
                /* its name (up to 10 characters, about 100 x 17) is on the picture, clear of its own moon, and
                 * sideways clear of the time's column */
                for (int tw = 10; tw <= 100; tw += 30) {
                    int lx, ly;
                    CHECK(wf_label_pos(land, n, i, tw, 17, &lx, &ly));
                    CHECK(lx >= g->label_min_x && lx + tw <= g->label_max_x && g->label_min_x >= 0 && g->label_max_x <= w);
                    CHECK(ly >= 0 && ly + 17 <= h);
                    CHECK(ly + 17 <= py[i] - WF_MOON_SIZE / 2 || ly >= py[i] + WF_MOON_SIZE / 2);
                    CHECK((py[i] <= g->ring_cy) == (ly < py[i])); /* above in the upper half, below in the lower */
                }
            }
            CHECK(px[0] == g->ring_cx && py[0] == g->ring_cy - g->ring_r); /* the first at the top */
            /* evenly: every neighbour the same distance away (within 2 px of rounding), clockwise */
            for (int i = 0; i < n && n > 1; i++) {
                int k = (i + 1) % n;
                int gap = isqrt((px[k] - px[i]) * (px[k] - px[i]) + (py[k] - py[i]) * (py[k] - py[i]));
                min_gap = gap < min_gap ? gap : min_gap;
                max_gap = gap > max_gap ? gap : max_gap;
                int cross = (px[i] - g->ring_cx) * (py[k] - g->ring_cy) - (py[i] - g->ring_cy) * (px[k] - g->ring_cx);
                CHECK(n == 2 || cross > 0); /* clockwise on a screen (y down) */
            }
            if (n > 1) {
                CHECK(max_gap - min_gap <= 2);
                CHECK(min_gap > 2 * WF_MOON_HIT); /* the 44 px targets never overlap, also with twelve */
            }
            CHECK(!wf_moon_pos(land, n, n, &px[0], &py[0]) && !wf_moon_pos(land, n, -1, &px[0], &py[0]));
        }
        int x, y;
        CHECK(!wf_moon_pos(land, 0, 0, &x, &y) && !wf_moon_pos(land, WF_CREW_MAX + 1, 0, &x, &y));
        CHECK(wf_moon_hit(land, 0, g->ring_cx, g->ring_cy - g->ring_r) == -1);
        CHECK(wf_moon_hit(land, WF_CREW_MAX + 1, g->ring_cx, g->ring_cy - g->ring_r) == -1);
        /* the core, the time and the corners are not moons: a tap there turns the page */
        for (int n = 1; n <= WF_CREW_MAX; n++) {
            CHECK(wf_moon_hit(land, n, g->ring_cx, g->ring_cy) == -1);
            CHECK(wf_moon_hit(land, n, g->text_cx, g->time_y + 27) == -1);
            CHECK(wf_moon_hit(land, n, w - 1, h - 1) == -1 && wf_moon_hit(land, n, -50, -50) == -1);
        }
        /* every pixel: a hit is the nearest moon and within the target; a miss is far from all */
        for (int yy = 0; yy < h; yy += 3) {
            for (int xx = 0; xx < w; xx += 3) {
                int hit = wf_moon_hit(land, 12, xx, yy);
                int near = 0;
                for (int i = 0; i < 12; i++) {
                    int mx, my;
                    wf_moon_pos(land, 12, i, &mx, &my);
                    if ((xx - mx) * (xx - mx) + (yy - my) * (yy - my) <= WF_MOON_HIT * WF_MOON_HIT) {
                        near++;
                        if (hit != i) {
                            s_failures++;
                        }
                    }
                }
                if (near > 1 || (near == 0) != (hit == -1)) {
                    s_failures++;
                }
            }
        }
        s_checks++;
    }
}

static void test_day_math(void)
{
    int p;
    char buf[WF_TEXT_MAX];
    const int rise = 432, set = 1012; /* 7:12 and 16:52 */

    /* before sunrise / during / after sunset */
    CHECK(wf_day_phase(0, rise, set, &p) == WF_SUN_BEFORE && p == 0);
    CHECK(wf_day_phase(rise - 1, rise, set, &p) == WF_SUN_BEFORE && p == 0);
    CHECK(wf_day_phase(rise, rise, set, &p) == WF_SUN_UP && p == 0);
    CHECK(wf_day_phase((rise + set) / 2, rise, set, &p) == WF_SUN_UP && p == 500);
    CHECK(wf_day_phase(set - 1, rise, set, &p) == WF_SUN_UP && p > 990 && p < 1000);
    CHECK(wf_day_phase(set, rise, set, &p) == WF_SUN_AFTER && p == 1000);
    CHECK(wf_day_phase(1439, rise, set, &p) == WF_SUN_AFTER && p == 1000);
    CHECK(wf_day_phase(600, 700, 700, &p) == WF_SUN_BEFORE && wf_day_phase(600, 0, 0, &p) == WF_SUN_BEFORE); /* no day */
    int last = -1;
    for (int m = rise; m < set; m++) {
        CHECK(wf_day_phase(m, rise, set, &p) == WF_SUN_UP && p >= last && p >= 0 && p < 1000);
        last = p;
    }

    /* "in Xh Ym" */
    CHECK(strcmp((wf_until_text(881, rise, set, buf, sizeof(buf)), buf), "SUNSET IN 2H 11M") == 0); /* 14:41 */
    CHECK(strcmp((wf_until_text(rise, rise, set, buf, sizeof(buf)), buf), "SUNSET IN 9H 40M") == 0);
    CHECK(strcmp((wf_until_text(set - 60, rise, set, buf, sizeof(buf)), buf), "SUNSET IN 1H 0M") == 0);
    CHECK(strcmp((wf_until_text(set - 59, rise, set, buf, sizeof(buf)), buf), "SUNSET IN 59M") == 0);
    CHECK(strcmp((wf_until_text(set - 1, rise, set, buf, sizeof(buf)), buf), "SUNSET IN 1M") == 0);
    CHECK(strcmp((wf_until_text(set, rise, set, buf, sizeof(buf)), buf), "SUNRISE IN 14H 20M") == 0);
    CHECK(strcmp((wf_until_text(1439, rise, set, buf, sizeof(buf)), buf), "SUNRISE IN 7H 13M") == 0);
    CHECK(strcmp((wf_until_text(0, rise, set, buf, sizeof(buf)), buf), "SUNRISE IN 7H 12M") == 0);
    CHECK(strcmp((wf_until_text(rise - 5, rise, set, buf, sizeof(buf)), buf), "SUNRISE IN 5M") == 0);
    CHECK(wf_until_text(-1, rise, set, buf, sizeof(buf)) == 0 && buf[0] == '\0');
    CHECK(wf_until_text(1440, rise, set, buf, sizeof(buf)) == 0 && wf_until_text(600, set, rise, buf, sizeof(buf)) == 0);
    CHECK(wf_until_text(881, rise, set, buf, 10) == 0 && buf[0] == '\0');
    for (int m = 0; m < 1440; m++) { /* every minute of the longest and the shortest day: a text that fits */
        CHECK(wf_until_text(m, 0, 1439, buf, sizeof(buf)) > 0 && strlen(buf) < WF_TEXT_MAX);
        CHECK(wf_until_text(m, 719, 720, buf, sizeof(buf)) > 0);
    }

    /* the other texts */
    CHECK(strcmp((wf_wins_text(3, buf, sizeof(buf)), buf), "3 wins today") == 0);
    CHECK(strcmp((wf_wins_text(1, buf, sizeof(buf)), buf), "1 win today") == 0);
    CHECK(strcmp((wf_wins_text(99, buf, sizeof(buf)), buf), "99 wins today") == 0);
    CHECK(wf_wins_text(0, buf, sizeof(buf)) == 0 && buf[0] == '\0' && wf_wins_text(100, buf, sizeof(buf)) == 0);
    CHECK(strcmp((wf_min_text(432, buf, sizeof(buf)), buf), "7:12") == 0);
    CHECK(strcmp((wf_min_text(1012, buf, sizeof(buf)), buf), "16:52") == 0);
    CHECK(strcmp((wf_min_text(0, buf, sizeof(buf)), buf), "0:00") == 0 && wf_min_text(1440, buf, sizeof(buf)) == 0);

    /* stale after a local-day change. 2026-12-04 00:00:00 UTC = 1796342400. */
    const int64_t day0 = 1796342400;
    CHECK(day0 % 86400 == 0);
    CHECK(!wf_day_stale(true, day0 + 100, day0 + 50, 0) && !wf_day_stale(true, day0 + 86399, day0, 0));
    CHECK(wf_day_stale(true, day0 + 86400, day0 + 86399, 0) && wf_day_stale(true, day0 - 1, day0, 0));
    CHECK(wf_day_stale(false, day0 + 100, day0 + 50, 0));
    /* UTC-8: made at 07:30 UTC = 23:30 local the day before; local midnight is 08:00 UTC */
    CHECK(!wf_day_stale(true, day0 - 86400 + 23 * 3600 + 1800, day0 + 7 * 3600 + 1800, -480));
    CHECK(wf_day_stale(true, day0 + 5, day0 + 7 * 3600 + 1800, -480));
    CHECK(!wf_day_stale(true, day0 + 5, day0 + 8 * 3600 + 5, -480));
    /* UTC+9: made at 16:00 UTC = 01:00 local the next day */
    CHECK(!wf_day_stale(true, day0 + 86400 + 3600 + 60, day0 + 16 * 3600, 540));
    CHECK(wf_day_stale(true, day0 + 86399, day0 + 16 * 3600, 540));
    CHECK(wf_day_stale(true, day0, 0, 0)); /* no line yet */
}

static void test_day_arc(void)
{
    for (int land = 0; land < 2; land++) {
        int w = land ? 502 : 410;
        int h = land ? 410 : 502;
        const wf_day_geo_t *g = wf_day_geo(land);
        int core_r = 75 * g->sun_scale / 256 + 3; /* with its breath */
        int x, y, lx = -1;

        /* the arc: from the horizon at the sunrise end (left) over its top to the horizon at the sunset end */
        wf_arc_point(land, 0, &x, &y);
        CHECK(x == g->x0 && y == g->horizon_y);
        wf_arc_point(land, 1000, &x, &y);
        CHECK(x == g->x1 && y == g->horizon_y);
        wf_arc_point(land, 500, &x, &y);
        CHECK(x == (g->x0 + g->x1) / 2 && y == g->horizon_y - g->height);
        wf_arc_point(land, -50, &x, &y);
        CHECK(x == g->x0 && y == g->horizon_y);
        wf_arc_point(land, 5000, &x, &y);
        CHECK(x == g->x1 && y == g->horizon_y);
        CHECK(g->x0 < g->x1 && g->x1 - g->x0 >= w * 3 / 5 && g->horizon_y < h / 2 + 10); /* across the upper part */
        for (int p = 0; p <= 1000; p++) {
            int ax, ay, bx, by;
            wf_arc_point(land, p, &ax, &ay);
            wf_arc_point(land, 1000 - p, &bx, &by);
            CHECK(ax >= lx && ay <= g->horizon_y && ay >= g->horizon_y - g->height);
            CHECK(ay == by && abs((ax - g->x0) - (g->x1 - bx)) <= 1); /* the same on both sides */
            /* the core riding it stays on the picture */
            CHECK(ax - core_r >= 0 && ax + core_r <= w && ay - core_r >= 0);
            lx = ax;
        }
        /* the dots: 24, left to right, evenly across, none on the very ends, all on the picture above the horizon */
        lx = g->x0;
        for (int i = 0; i < WF_DOTS; i++) {
            CHECK(wf_arc_dot(land, i, &x, &y));
            CHECK(x > lx && x < g->x1 && y < g->horizon_y && y >= g->horizon_y - g->height && y >= 0);
            if (i > 0) {
                CHECK(abs((x - lx) - (g->x1 - g->x0) / WF_DOTS) <= 1);
            }
            lx = x;
        }
        CHECK(WF_DOTS == 24 && !wf_arc_dot(land, -1, &x, &y) && !wf_arc_dot(land, WF_DOTS, &x, &y));

        /* the core: on the arc while the sun is up, */
        int ax, ay;
        wf_arc_point(land, 300, &ax, &ay);
        wf_day_core(land, true, WF_SUN_UP, 300, &x, &y);
        CHECK(x == ax && y == ay && y < g->horizon_y);
        /* under the horizon by the sunrise end before it, by the sunset end after it: the whole core below the
         * line and below the small times, on the picture, clear of the big time in the middle */
        wf_day_core(land, true, WF_SUN_BEFORE, 0, &x, &y);
        CHECK(x < w / 2 && y - core_r > g->horizon_y && y - core_r >= g->ends_y + 17 && y + core_r <= h && x - core_r >= 0);
        CHECK(x + core_r <= w / 2 - 90);
        int bx = x, by = y;
        wf_day_core(land, true, WF_SUN_AFTER, 1000, &x, &y);
        CHECK(x > w / 2 && y == by && x + core_r <= w && x - core_r >= w / 2 + 90 && w - x == bx + (w - g->x1 - g->x0));
        /* centred without data, above the time */
        wf_day_core(land, false, WF_SUN_UP, 300, &x, &y);
        CHECK(x == w / 2 && x == g->idle_cx && y == g->idle_cy && y + core_r <= g->time_y && y - core_r >= 0);
        wf_day_core(land, false, WF_SUN_AFTER, 1000, &bx, &by);
        CHECK(bx == x && by == y);

        /* the texts: the horizon's rule and the two small times on the picture; the time, the wins and the
         * countdown one under the other, under the horizon */
        CHECK(g->line_x >= 0 && g->line_x + g->line_w <= w && g->line_x <= g->x0 && g->line_x + g->line_w >= g->x1);
        CHECK(g->x0 - 24 >= 0 && g->x1 + 24 <= w && g->ends_y > g->horizon_y);
        CHECK(g->time_y > g->horizon_y && g->time_y + 54 <= g->wins_y && g->wins_y + 24 <= g->until_y && g->until_y + 17 <= h);
    }
}

static void test_cycle(void)
{
    /* home -> big sun -> glance -> crew moons -> day arc -> home, each a tap */
    static const ws_face_t want[] = {WS_FACE_SUN, WS_FACE_GLANCE, WS_FACE_CREW, WS_FACE_DAY, WS_FACE_HOME};
    ws_face_t f = WS_FACE_HOME;

    for (int i = 0; i < 5; i++) {
        f = ws_face_next(f);
        CHECK(f == want[i]);
    }
    CHECK(WS_FACE_COUNT == 5);
    for (int land = 0; land < 2; land++) {
        int w = land ? 502 : 410;
        int h = land ? 410 : 502;
        const wl_home_t *hg = wl_home(land);

        for (int face = WS_FACE_SUN; face < WS_FACE_COUNT; face++) {
            /* taps only on every face but home: a hold never records there, a tap anywhere turns the page */
            CHECK(!ws_hold_records((ws_face_t)face));
            CHECK(ws_tap_turns((ws_face_t)face, 0, 0, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
            CHECK(ws_tap_turns((ws_face_t)face, w - 1, h - 1, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
            CHECK(!ws_tap_turns((ws_face_t)face, w, 0, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
            CHECK(!ws_tap_turns((ws_face_t)face, 0, h, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
        }
        /* home is as it was: only the core turns the page, a hold records */
        CHECK(ws_hold_records(WS_FACE_HOME));
        CHECK(ws_tap_turns(WS_FACE_HOME, hg->core_cx, hg->core_cy, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
        CHECK(!ws_tap_turns(WS_FACE_HOME, 2, 2, w, h, hg->core_cx, hg->core_cy, WL_CORE_SIZE));
    }
}

int main(void)
{
    test_crew_parse();
    test_day_parse();
    test_crew_state();
    test_moons();
    test_day_math();
    test_day_arc();
    test_cycle();
    printf("test_faces: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures == 0 ? 0 : 1;
}
