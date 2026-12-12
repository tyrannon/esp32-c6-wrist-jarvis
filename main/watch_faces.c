#include "watch_faces.h"

#include <stdio.h>
#include <string.h>

#include "watch_sun.h" /* ws_sin1000 */

#define BULLET "\xE2\x80\xA2" /* the font has no middle dot */

/* ---- the two lines ---- */

/* Is this line `prefix` followed by a space or the line's end (not another word that starts the same)? */
static bool has_prefix(const char *line, const char *prefix)
{
    size_t n = strlen(prefix);

    if (line == NULL || strncmp(line, prefix, n) != 0) {
        return false;
    }
    return line[n] == ' ' || line[n] == '\0' || line[n] == '\r' || line[n] == '\n';
}

/* The line without its prefix and without trailing CR/LF/spaces. false = too long. */
static bool copy_fields(const char *line, size_t prefix_len, char buf[WF_LINE_MAX + 1])
{
    size_t n = strlen(line);

    if (n > WF_LINE_MAX) {
        return false;
    }
    memcpy(buf, line + prefix_len, n - prefix_len + 1);
    n -= prefix_len;
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    return true;
}

/* The next " key=value" at *p. false = malformed. On true, *p is after it. */
static bool next_field(char **p, const char **key, size_t *key_len, const char **val, size_t *val_len)
{
    char *s = *p;

    if (*s != ' ') {
        return false;
    }
    s++;
    char *end = strchr(s, ' ');
    size_t len = end != NULL ? (size_t)(end - s) : strlen(s);
    char *eq = memchr(s, '=', len);

    if (eq == NULL || eq == s) {
        return false;
    }
    *key = s;
    *key_len = (size_t)(eq - s);
    *val = eq + 1;
    *val_len = len - *key_len - 1;
    *p = s + len;
    return true;
}

static int key_index(const char *key, size_t key_len, const char *const *keys, int count)
{
    for (int k = 0; k < count; k++) {
        if (strlen(keys[k]) == key_len && memcmp(keys[k], key, key_len) == 0) {
            return k;
        }
    }
    return -1;
}

/* 1..max_digits decimal digits and nothing else. */
static bool parse_number(const char *s, size_t len, size_t max_digits, int64_t *out)
{
    int64_t v = 0;

    if (len == 0 || len > max_digits) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
}

static bool id_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
}

/* "<ID>:<w|r|n>,<ID>:<w|r|n>,..." (or nothing at all). */
static bool parse_moons(const char *s, size_t len, wf_crew_t *out)
{
    size_t i = 0;

    out->n = 0;
    if (len == 0) {
        return true;
    }
    for (;;) {
        size_t start = i;

        while (i < len && id_char(s[i])) {
            i++;
        }
        size_t id_len = i - start;
        if (id_len < 1 || id_len > WF_ID_MAX || out->n >= WF_CREW_MAX || i + 1 >= len || s[i] != ':') {
            return false;
        }
        wf_moon_t *m = &out->moon[out->n];
        char st = s[i + 1];

        memcpy(m->id, s + start, id_len);
        m->id[id_len] = '\0';
        if (st == 'w') {
            m->state = WF_WORK;
        } else if (st == 'r') {
            m->state = WF_REST;
        } else if (st == 'n') {
            m->state = WF_NEEDS;
        } else {
            return false;
        }
        for (int k = 0; k < out->n; k++) {
            if (strcmp(out->moon[k].id, m->id) == 0) {
                return false; /* the same name twice */
            }
        }
        out->n++;
        i += 2;
        if (i == len) {
            return true;
        }
        if (s[i] != ',') {
            return false;
        }
        i++; /* and an entry must follow */
    }
}

wf_kind_t wf_crew_parse(const char *line, wf_crew_t *out)
{
    static const char prefix[] = "WATCH1 CREW";
    static const char *const keys[3] = {"v", "at", "a"};
    char buf[WF_LINE_MAX + 1];
    char *p = buf;
    unsigned seen = 0;
    bool ok = true;

    memset(out, 0, sizeof(*out));
    if (!has_prefix(line, prefix)) {
        return WF_NONE;
    }
    ok = copy_fields(line, sizeof(prefix) - 1, buf);
    while (ok && *p != '\0') {
        const char *key, *val;
        size_t key_len, val_len;
        int64_t num = 0;

        ok = next_field(&p, &key, &key_len, &val, &val_len);
        if (!ok) {
            break;
        }
        int k = key_index(key, key_len, keys, 3);
        if (k < 0 || (seen & (1u << k)) != 0) {
            ok = false; /* not one of ours, or given twice */
            break;
        }
        seen |= 1u << k;
        if (k == 0) {
            ok = val_len == 1 && val[0] == '1';
        } else if (k == 1) {
            ok = parse_number(val, val_len, 10, &num) && num >= 1;
            out->at = num;
        } else {
            ok = parse_moons(val, val_len, out);
        }
    }
    if (!ok || seen != 7u) {
        memset(out, 0, sizeof(*out)); /* nothing half-taken */
        return WF_BAD;
    }
    out->have = true;
    return WF_OK;
}

wf_kind_t wf_day_parse(const char *line, wf_day_t *out)
{
    static const char prefix[] = "WATCH1 DAY";
    static const char *const keys[5] = {"v", "at", "rise", "set", "wins"};
    char buf[WF_LINE_MAX + 1];
    char *p = buf;
    unsigned seen = 0;
    bool ok = true;

    memset(out, 0, sizeof(*out));
    if (!has_prefix(line, prefix)) {
        return WF_NONE;
    }
    ok = copy_fields(line, sizeof(prefix) - 1, buf);
    while (ok && *p != '\0') {
        const char *key, *val;
        size_t key_len, val_len;
        int64_t num = 0;

        ok = next_field(&p, &key, &key_len, &val, &val_len);
        if (!ok) {
            break;
        }
        int k = key_index(key, key_len, keys, 5);
        if (k < 0 || (seen & (1u << k)) != 0) {
            ok = false;
            break;
        }
        seen |= 1u << k;
        switch (k) {
        case 0:
            ok = val_len == 1 && val[0] == '1';
            break;
        case 1:
            ok = parse_number(val, val_len, 10, &num) && num >= 1;
            out->at = num;
            break;
        case 2:
            ok = parse_number(val, val_len, 4, &num) && num <= 1439;
            out->rise = (uint16_t)num;
            break;
        case 3:
            ok = parse_number(val, val_len, 4, &num) && num <= 1439;
            out->set = (uint16_t)num;
            break;
        default:
            ok = parse_number(val, val_len, 2, &num) && num <= WF_WINS_MAX;
            out->wins = (uint8_t)num;
            break;
        }
    }
    if (!ok || seen != 31u || out->rise >= out->set) { /* a day has its sunrise before its sunset */
        memset(out, 0, sizeof(*out));
        return WF_BAD;
    }
    out->have = true;
    return WF_OK;
}

/* ---- the crew ---- */

bool wf_crew_stale(bool now_valid, int64_t now_utc, int64_t at)
{
    if (!now_valid) {
        return true;
    }
    int64_t age = now_utc - at;

    return age > WF_CREW_STALE_S || age < -(int64_t)WF_CREW_STALE_S;
}

wf_state_t wf_moon_shown(const wf_moon_t *moon, bool stale)
{
    if (moon == NULL || stale || moon->state > WF_NEEDS) {
        return WF_REST;
    }
    return (wf_state_t)moon->state;
}

int wf_crew_lit(const wf_crew_t *crew, bool stale)
{
    int lit = 0;

    if (crew == NULL || !crew->have || stale) {
        return 0;
    }
    for (int i = 0; i < crew->n && i < WF_CREW_MAX; i++) {
        if (crew->moon[i].state == WF_WORK) {
            lit++;
        }
    }
    return lit;
}

/* snprintf that never leaves half a text: "" when it does not fit. */
static size_t fit(char *out, size_t cap, int n)
{
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n;
}

size_t wf_crew_text(const wf_crew_t *crew, bool stale, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (crew == NULL || !crew->have) {
        return 0;
    }
    if (stale) {
        return fit(out, cap, snprintf(out, cap, "%s", BULLET));
    }
    int lit = wf_crew_lit(crew, false);

    if (lit == 0) {
        return fit(out, cap, snprintf(out, cap, "The crew is resting"));
    }
    return fit(out, cap, snprintf(out, cap, "%d of the crew working for you", lit));
}

size_t wf_moon_name(const wf_moon_t *moon, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (moon == NULL) {
        return 0;
    }
    return fit(out, cap, snprintf(out, cap, "%.*s", WF_NAME_SHOW, moon->id));
}

size_t wf_moon_text(const wf_moon_t *moon, bool stale, char *out, size_t cap)
{
    static const char *const words[3] = {"resting", "working", "needs you"};

    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (moon == NULL || moon->state > WF_NEEDS) {
        return 0;
    }
    if (stale) {
        return fit(out, cap, snprintf(out, cap, "%.*s", WF_ID_MAX, moon->id)); /* who it is; not what it did then */
    }
    return fit(out, cap, snprintf(out, cap, "%.*s %s %s", WF_ID_MAX, moon->id, BULLET, words[moon->state]));
}

int wf_pulse_opa(uint32_t ms)
{
    int s = ws_sin1000((int)((ms % WF_PULSE_MS) * 360u / WF_PULSE_MS)); /* -1000..1000 */

    return 120 + 80 * s / 1000;
}

const wf_crew_geo_t *wf_crew_geo(bool landscape)
{
    static const wf_crew_geo_t portrait = { /* the ring on top, the time, the date and the line under it */
        .ring_cx = 205, .ring_cy = 165, .ring_r = 125, .sun_scale = 216,
        .text_cx = 205, .time_y = 322, .date_y = 386, .line_y = 422, .line_w = 380,
        .tap_cx = 205, .tap_y = 458,
        .label_min_x = 8, .label_max_x = 402,
    };
    static const wf_crew_geo_t sideways = { /* j1-sheet.png A: the ring left, the time and the line right */
        .ring_cx = 160, .ring_cy = 196, .ring_r = 138, .sun_scale = 256,
        .text_cx = 405, .time_y = 112, .date_y = 176, .line_y = 226, .line_w = 178,
        .tap_cx = 251, .tap_y = 378,
        .label_min_x = 8, .label_max_x = 308,
    };

    return landscape ? &sideways : &portrait;
}

/* 1000 * sin of an angle in tenths of a degree: watch_sun.c's whole degrees, with a straight line between. */
static int sin1000_tenths(int tenths)
{
    int deg = tenths / 10;
    int part = tenths % 10;

    return (ws_sin1000(deg) * (10 - part) + ws_sin1000(deg + 1) * part) / 10;
}

bool wf_moon_pos(bool landscape, int n, int i, int *x, int *y)
{
    const wf_crew_geo_t *g = wf_crew_geo(landscape);

    if (n < 1 || n > WF_CREW_MAX || i < 0 || i >= n) {
        return false;
    }
    int tenths = i * 3600 / n; /* from the top, clockwise, in tenths of a degree (eleven moons are 32.7 apart) */
    int sx = g->ring_r * sin1000_tenths(tenths);
    int cy = g->ring_r * sin1000_tenths(tenths + 900);

    *x = g->ring_cx + (sx + (sx >= 0 ? 500 : -500)) / 1000;
    *y = g->ring_cy - (cy + (cy >= 0 ? 500 : -500)) / 1000;
    return true;
}

int wf_moon_hit(bool landscape, int n, int x, int y)
{
    int best = -1;
    int best_d = WF_MOON_HIT * WF_MOON_HIT + 1;

    for (int i = 0; i < n && i < WF_CREW_MAX; i++) {
        int mx, my;

        if (!wf_moon_pos(landscape, n, i, &mx, &my)) {
            return -1;
        }
        int d = (x - mx) * (x - mx) + (y - my) * (y - my);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

bool wf_label_pos(bool landscape, int n, int i, int text_w, int text_h, int *x, int *y)
{
    const wf_crew_geo_t *g = wf_crew_geo(landscape);
    int mx, my;

    if (!wf_moon_pos(landscape, n, i, &mx, &my)) {
        return false;
    }
    int lx = mx - text_w / 2;

    if (lx > g->label_max_x - text_w) {
        lx = g->label_max_x - text_w;
    }
    if (lx < g->label_min_x) {
        lx = g->label_min_x;
    }
    *x = lx;
    *y = my <= g->ring_cy ? my - WF_MOON_SIZE / 2 - WF_LABEL_GAP - text_h : my + WF_MOON_SIZE / 2 + WF_LABEL_GAP;
    return true;
}

/* ---- the day ---- */

static int64_t floor_day(int64_t seconds)
{
    return seconds >= 0 ? seconds / 86400 : -((86399 - seconds) / 86400);
}

bool wf_day_stale(bool now_valid, int64_t now_local, int64_t at_utc, int off_min)
{
    if (!now_valid) {
        return true;
    }
    return floor_day(now_local) != floor_day(at_utc + (int64_t)off_min * 60);
}

wf_phase_t wf_day_phase(int now_min, int rise, int set, int *permille)
{
    *permille = 0;
    if (set <= rise || now_min < rise) {
        return WF_SUN_BEFORE;
    }
    if (now_min >= set) {
        *permille = 1000;
        return WF_SUN_AFTER;
    }
    *permille = (now_min - rise) * 1000 / (set - rise);
    return WF_SUN_UP;
}

size_t wf_until_text(int now_min, int rise, int set, char *out, size_t cap)
{
    int permille;
    wf_phase_t phase;
    int left;

    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (now_min < 0 || now_min > 1439 || rise < 0 || set > 1439 || rise >= set) {
        return 0;
    }
    phase = wf_day_phase(now_min, rise, set, &permille);
    if (phase == WF_SUN_UP) {
        left = set - now_min;
    } else if (phase == WF_SUN_BEFORE) {
        left = rise - now_min;
    } else {
        left = rise + 1440 - now_min;
    }
    const char *what = phase == WF_SUN_UP ? "SUNSET" : "SUNRISE";

    if (left < 60) {
        return fit(out, cap, snprintf(out, cap, "%s IN %dM", what, left));
    }
    return fit(out, cap, snprintf(out, cap, "%s IN %dH %dM", what, left / 60, left % 60));
}

size_t wf_wins_text(unsigned wins, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (wins == 0 || wins > WF_WINS_MAX) {
        return 0;
    }
    return fit(out, cap, snprintf(out, cap, wins == 1 ? "%u win today" : "%u wins today", wins));
}

size_t wf_min_text(int min, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (min < 0 || min > 1439) {
        return 0;
    }
    return fit(out, cap, snprintf(out, cap, "%d:%02d", min / 60, min % 60));
}

const wf_day_geo_t *wf_day_geo(bool landscape)
{
    static const wf_day_geo_t portrait = {
        .x0 = 50, .x1 = 360, .horizon_y = 212, .height = 122,
        .line_x = 30, .line_w = 350, .sun_scale = 145,
        .ends_y = 220, .time_y = 252, .wins_y = 330, .until_y = 404,
        .sunk_dx = 14, .sunk_cy = 290,
        .idle_cx = 205, .idle_cy = 140,
    };
    static const wf_day_geo_t sideways = { /* j1-sheet.png B */
        .x0 = 58, .x1 = 444, .horizon_y = 190, .height = 106,
        .line_x = 40, .line_w = 422, .sun_scale = 145,
        .ends_y = 198, .time_y = 214, .wins_y = 292, .until_y = 344,
        .sunk_dx = 14, .sunk_cy = 266,
        .idle_cx = 251, .idle_cy = 118,
    };

    return landscape ? &sideways : &portrait;
}

void wf_arc_point(bool landscape, int permille, int *x, int *y)
{
    const wf_day_geo_t *g = wf_day_geo(landscape);

    if (permille < 0) {
        permille = 0;
    }
    if (permille > 1000) {
        permille = 1000;
    }
    *x = g->x0 + ((g->x1 - g->x0) * permille + 500) / 1000;
    *y = g->horizon_y - (g->height * 4 * permille * (1000 - permille) + 500000) / 1000000; /* a parabola */
}

bool wf_arc_dot(bool landscape, int i, int *x, int *y)
{
    if (i < 0 || i >= WF_DOTS) {
        return false;
    }
    wf_arc_point(landscape, (2 * i + 1) * 1000 / (2 * WF_DOTS), x, y);
    return true;
}

void wf_day_core(bool landscape, bool have, wf_phase_t phase, int permille, int *x, int *y)
{
    const wf_day_geo_t *g = wf_day_geo(landscape);

    if (!have) {
        *x = g->idle_cx;
        *y = g->idle_cy;
    } else if (phase == WF_SUN_UP) {
        wf_arc_point(landscape, permille, x, y);
    } else {
        *x = phase == WF_SUN_BEFORE ? g->x0 + g->sunk_dx : g->x1 - g->sunk_dx;
        *y = g->sunk_cy;
    }
}
