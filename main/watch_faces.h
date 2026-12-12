#pragma once

/* Pure code for 0.5.2's two faces, CREW MOONS and DAY ARC (j1-sheet.png, A and B): the Mac's CREW and DAY lines,
 * their stale rules, where the moons sit on their ring and which one a tap lands on, where the core rides the day's
 * arc, and the short texts. No ESP-IDF or LVGL headers: this file also builds on the host (tests/test_faces.c).
 *
 *   WATCH1 CREW v=1 at=<utc epoch> a=<ID>:<w|r|n>,<ID>:<w|r|n>,...
 *   WATCH1 DAY v=1 at=<utc epoch> rise=<0..1439> set=<0..1439> wins=<0..99>
 *
 * Every field must be there, exactly once (any order). IDs are [A-Z0-9-]{1,12}, each once, at most 12 (an empty
 * list is allowed: nobody). The answers are "WATCH1 CREWOK" / "WATCH1 CREWERR bad" and "WATCH1 DAYOK" /
 * "WATCH1 DAYERR bad" (main/link.c). Both are kept in RAM only. The faces are public: names and a state, no detail. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WF_CREW_MAX 12
#define WF_ID_MAX 12
#define WF_LINE_MAX 360               /* the longest CREW or DAY line taken */
#define WF_CREW_STALE_S (30 * 60)     /* older than this: every moon dim, with the small stale dot */
#define WF_NAME_SHOW 10               /* a moon's name label: at most this many characters */
#define WF_MOON_SIZE 14               /* a moon's disc */
#define WF_MOON_HIT 22                /* a tap this near a moon's centre is on it (a 44 px target) */
#define WF_LABEL_GAP 3                /* between a moon and its name */
#define WF_DOTS 24                    /* the day arc's dots */
#define WF_TAP_SHOW_MS 3000u          /* a tapped moon's line stays this long */
#define WF_PULSE_MS 2000u             /* "needs her": one soft pulse of the ring round the moon */
#define WF_WINS_MAX 99
#define WF_TEXT_MAX 40                /* room for any of the texts below */

#define WF_COLOR_LIT 0xF0A050u        /* a moon that is working */
#define WF_COLOR_DIM 0x5A4A40u        /* resting */

typedef enum { WF_REST = 0, WF_WORK, WF_NEEDS } wf_state_t;

typedef struct {
    char id[WF_ID_MAX + 1];
    uint8_t state; /* wf_state_t */
} wf_moon_t;

typedef struct {
    bool have;  /* a CREW line was taken */
    uint8_t n;  /* 0..WF_CREW_MAX */
    int64_t at; /* when the Mac made it (UTC epoch) */
    wf_moon_t moon[WF_CREW_MAX];
} wf_crew_t;

typedef struct {
    bool have;
    int64_t at;    /* UTC epoch */
    uint16_t rise; /* local minutes of the day, rise < set */
    uint16_t set;
    uint8_t wins;
} wf_day_t;

typedef enum {
    WF_NONE = 0, /* not that line */
    WF_OK,
    WF_BAD,      /* that line, but malformed, out of bounds or incomplete: *out is all zero */
} wf_kind_t;

/* Trailing CR/LF/spaces are ignored. Always fills *out (zero unless WF_OK). */
wf_kind_t wf_crew_parse(const char *line, wf_crew_t *out);
wf_kind_t wf_day_parse(const char *line, wf_day_t *out);

/* ---- the crew ---- */
/* Stale when the watch's clock is not valid, or `at` is more than 30 min from now (either way). */
bool wf_crew_stale(bool now_valid, int64_t now_utc, int64_t at);
/* How many moons are lit (working). 0 when stale or when there is no data: never fake activity. */
int wf_crew_lit(const wf_crew_t *crew, bool stale);
/* The moon as it is shown: every moon rests while the data is stale. */
wf_state_t wf_moon_shown(const wf_moon_t *moon, bool stale);
/* "4 of the crew working for you" / "The crew is resting"; the small dot alone when stale; "" without data. */
size_t wf_crew_text(const wf_crew_t *crew, bool stale, char *out, size_t cap);
/* A tapped moon's one line: "ULTRON <dot> working" / "resting" / "needs you"; only the name when stale. */
size_t wf_moon_text(const wf_moon_t *moon, bool stale, char *out, size_t cap);
/* The name beside a lit moon: the ID, at most WF_NAME_SHOW characters. */
size_t wf_moon_name(const wf_moon_t *moon, char *out, size_t cap);
/* The opacity (40..200) of the ring round a moon that needs her, from the clock. */
int wf_pulse_opa(uint32_t ms);

typedef struct {
    int ring_cx, ring_cy, ring_r;  /* the orbit; the core sits in its middle */
    int sun_scale;                 /* the core (of 256) */
    int text_cx, time_y, date_y;   /* the time and the date, centred on text_cx */
    int line_y, line_w;            /* "4 of the crew ...": centred on text_cx in a box this wide (it may wrap) */
    int tap_cx, tap_y;             /* a tapped moon's line, under the ring */
    int label_min_x, label_max_x;  /* the names stay between these */
} wf_crew_geo_t;

const wf_crew_geo_t *wf_crew_geo(bool landscape);
/* Moon i of n: its centre. The first is at the top, the rest follow clockwise, evenly. false = no such moon. */
bool wf_moon_pos(bool landscape, int n, int i, int *x, int *y);
/* Which of the n moons a tap at (x, y) is on (the nearest within WF_MOON_HIT), or -1. */
int wf_moon_hit(bool landscape, int n, int x, int y);
/* The top-left corner of moon i's name (text_w x text_h): above a moon of the upper half, below one of the lower,
 * centred on it but kept between the geometry's label bounds. */
bool wf_label_pos(bool landscape, int n, int i, int text_w, int text_h, int *x, int *y);

/* ---- the day ---- */
typedef enum { WF_SUN_BEFORE = 0, WF_SUN_UP, WF_SUN_AFTER } wf_phase_t;

/* Stale when the watch's clock is not valid or its local day is not the local day the line was made on.
 * now_local = the RTC's local epoch; off_min = local - UTC in minutes. */
bool wf_day_stale(bool now_valid, int64_t now_local, int64_t at_utc, int off_min);
/* Where the sun is at now_min (local minutes of the day). *permille = how far along the arc (0..1000) while up. */
wf_phase_t wf_day_phase(int now_min, int rise, int set, int *permille);
/* "SUNSET IN 2H 11M" while the sun is up, "SUNRISE IN 9H 4M" before it and after it (tomorrow's, taken as today's
 * time); under an hour "SUNSET IN 11M". */
size_t wf_until_text(int now_min, int rise, int set, char *out, size_t cap);
/* "3 wins today" / "1 win today"; "" for 0 (the star is drawn beside it). */
size_t wf_wins_text(unsigned wins, char *out, size_t cap);
/* 0..1439 as "7:12" / "16:52" (the watch's clock is 24-hour). */
size_t wf_min_text(int min, char *out, size_t cap);

typedef struct {
    int x0, x1;            /* the arc's two ends on the horizon: sunrise left, sunset right */
    int horizon_y;
    int height;            /* the arc's top above the horizon */
    int line_x, line_w;    /* the horizon's rule */
    int sun_scale;         /* the core riding the arc (of 256) */
    int ends_y;            /* the two small times under the arc's ends */
    int time_y, wins_y, until_y; /* centred across the picture */
    int sunk_dx, sunk_cy;  /* the sun is down: the core sits under the horizon, this far inside the arc's end */
    int idle_cx, idle_cy;  /* no data: the core centred */
} wf_day_geo_t;

const wf_day_geo_t *wf_day_geo(bool landscape);
/* A point of the arc, permille 0 (sunrise end) .. 1000 (sunset end). */
void wf_arc_point(bool landscape, int permille, int *x, int *y);
/* Dot i of WF_DOTS: evenly along the arc, none on its very ends. */
bool wf_arc_dot(bool landscape, int i, int *x, int *y);
/* The core's centre: on the arc while the sun is up; under the horizon by the sunrise end before it, by the sunset
 * end after it; centred when there is no data. */
void wf_day_core(bool landscape, bool have, wf_phase_t phase, int permille, int *x, int *y);
