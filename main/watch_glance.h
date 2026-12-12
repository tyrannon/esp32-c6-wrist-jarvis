#pragma once

/* Pure code for the Calm glance (0.5.1): the Mac's GLANCE line, the stale rule, and the text as the watch's font
 * can show it. No ESP-IDF or LVGL headers: this file also builds on the host (tests/test_glance.c).
 *
 *   WATCH1 GLANCE v=1 at=<utc epoch> next=<b64> wx=<b64> room=<b64> needs=<0..99> note=<b64>
 *
 * Each b64 field is UTF-8 text, at most 48 bytes decoded; an empty field is allowed. Every field must be there,
 * exactly once (any order). The answer is "WATCH1 GLANCEOK" (main/link.c). The watch shows what it was given and
 * nothing more. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WG_TEXT_MAX 48               /* decoded bytes in one text field */
#define WG_LINE_MAX 360              /* the longest GLANCE line taken (every field full is about 330) */
#define WG_NEEDS_MAX 99
#define WG_STALE_S (3 * 60 * 60)     /* older than this: shown dim, with the small stale dot */
#define WG_SHOW_MAX 80               /* room for one field as the font shows it (wg_show_text) */

typedef struct {
    uint8_t ver;  /* 1 */
    bool have;    /* a GLANCE line was taken */
    uint8_t needs;
    int64_t at;   /* when the Mac made it (UTC epoch) */
    char next[WG_TEXT_MAX + 1];
    char wx[WG_TEXT_MAX + 1];
    char room[WG_TEXT_MAX + 1];
    char note[WG_TEXT_MAX + 1];
} wg_glance_t;

typedef enum {
    WG_NONE = 0, /* not a GLANCE line */
    WG_OK,
    WG_BAD,      /* a GLANCE line that is malformed, out of bounds or incomplete: *out is all zero */
} wg_kind_t;

/* Trailing CR/LF/spaces are ignored. Always fills *out (zero unless WG_OK). */
wg_kind_t wg_parse(const char *line, wg_glance_t *out);

/* Well-formed UTF-8 with no control characters. */
bool wg_text_ok(const char *text);
/* What wg_parse made, or a copy of it read back from flash: still whole and in bounds? */
bool wg_valid(const wg_glance_t *g);

/* The payload is stale when the watch's clock is not valid, or `at` is more than 3 h from now (either way: a clock
 * that is wrong must not make old lines look fresh). */
bool wg_stale(bool now_valid, int64_t now_utc, int64_t at);

/* The text as the watch's font can draw it (ASCII, the degree sign and the bullet): dashes, curly quotes, the
 * middle dot and the ellipsis become their plain forms; anything else it cannot draw is left out. Never longer
 * than cap - 1; returns the length. */
size_t wg_show_text(const char *in, char *out, size_t cap);
/* "" for 0, "1 thing needs you", "2 things need you". Returns the length. */
size_t wg_needs_text(unsigned needs, char *out, size_t cap);
