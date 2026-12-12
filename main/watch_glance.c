#include "watch_glance.h"

#include <stdio.h>
#include <string.h>

#include "watch_cards.h" /* wc_b64_decode */

#define PREFIX "WATCH1 GLANCE"
#define PREFIX_LEN (sizeof(PREFIX) - 1)
#define B64_MAX (4 * ((WG_TEXT_MAX + 2) / 3)) /* 64 */

enum { K_V = 0, K_AT, K_NEXT, K_WX, K_ROOM, K_NEEDS, K_NOTE, K_COUNT };

static const char *const KEYS[K_COUNT] = {"v", "at", "next", "wx", "room", "needs", "note"};

/* One code point at p (NUL-terminated text). Returns its length in bytes, or 0 when it is not well-formed. */
static int utf8_next(const unsigned char *p, uint32_t *cp)
{
    static const uint32_t least[4] = {0, 0x80, 0x800, 0x10000};
    unsigned c = p[0];
    int more;

    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if ((c & 0xE0) == 0xC0) {
        more = 1;
        *cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        more = 2;
        *cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        more = 3;
        *cp = c & 0x07;
    } else {
        return 0;
    }
    for (int i = 1; i <= more; i++) {
        if ((p[i] & 0xC0) != 0x80) { /* also the text's end */
            return 0;
        }
        *cp = (*cp << 6) | (p[i] & 0x3F);
    }
    if (*cp < least[more] || *cp > 0x10FFFF || (*cp >= 0xD800 && *cp <= 0xDFFF)) {
        return 0;
    }
    return more + 1;
}

bool wg_text_ok(const char *text)
{
    const unsigned char *p = (const unsigned char *)text;

    if (text == NULL) {
        return false;
    }
    while (*p != 0) {
        uint32_t cp;
        int n = utf8_next(p, &cp);

        if (n == 0 || cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) {
            return false;
        }
        p += n;
    }
    return true;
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

static bool parse_text(const char *s, size_t len, char out[WG_TEXT_MAX + 1])
{
    char b64[B64_MAX + 1];
    uint8_t raw[WG_TEXT_MAX];
    int n;

    out[0] = '\0';
    if (len == 0) {
        return true; /* an empty field: that line is simply not shown */
    }
    if (len > B64_MAX) {
        return false;
    }
    memcpy(b64, s, len);
    b64[len] = '\0';
    n = wc_b64_decode(b64, raw, sizeof(raw));
    if (n < 1 || memchr(raw, 0, (size_t)n) != NULL) {
        return false;
    }
    memcpy(out, raw, (size_t)n);
    out[n] = '\0';
    return wg_text_ok(out);
}

static bool parse_fields(char *p, wg_glance_t *out)
{
    unsigned seen = 0;

    while (*p != '\0') {
        if (*p != ' ') {
            return false;
        }
        p++;
        char *end = strchr(p, ' ');
        size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
        char *eq = memchr(p, '=', len);
        int key = -1;
        int64_t num = 0;

        if (eq == NULL) {
            return false;
        }
        for (int k = 0; k < K_COUNT; k++) {
            if (strlen(KEYS[k]) == (size_t)(eq - p) && memcmp(KEYS[k], p, (size_t)(eq - p)) == 0) {
                key = k;
            }
        }
        if (key < 0 || (seen & (1u << key)) != 0) {
            return false; /* not one of ours, or given twice */
        }
        seen |= 1u << key;
        const char *val = eq + 1;
        size_t val_len = len - (size_t)(val - p);
        bool ok;

        switch (key) {
        case K_V:
            ok = val_len == 1 && val[0] == '1';
            break;
        case K_AT:
            ok = parse_number(val, val_len, 10, &num) && num >= 1;
            out->at = num;
            break;
        case K_NEEDS:
            ok = parse_number(val, val_len, 2, &num) && num <= WG_NEEDS_MAX;
            out->needs = (uint8_t)num;
            break;
        case K_NEXT:
            ok = parse_text(val, val_len, out->next);
            break;
        case K_WX:
            ok = parse_text(val, val_len, out->wx);
            break;
        case K_ROOM:
            ok = parse_text(val, val_len, out->room);
            break;
        default:
            ok = parse_text(val, val_len, out->note);
            break;
        }
        if (!ok) {
            return false;
        }
        p += len;
    }
    return seen == (1u << K_COUNT) - 1u; /* every field, also the empty ones */
}

wg_kind_t wg_parse(const char *line, wg_glance_t *out)
{
    char buf[WG_LINE_MAX + 1];
    size_t n;

    memset(out, 0, sizeof(*out));
    if (line == NULL || strncmp(line, PREFIX, PREFIX_LEN) != 0) {
        return WG_NONE;
    }
    char after = line[PREFIX_LEN];
    if (after != ' ' && after != '\0' && after != '\r' && after != '\n') {
        return WG_NONE; /* another word that starts the same */
    }
    n = strlen(line);
    if (n > WG_LINE_MAX) {
        return WG_BAD;
    }
    memcpy(buf, line, n + 1);
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    if (n < PREFIX_LEN || !parse_fields(buf + PREFIX_LEN, out)) {
        memset(out, 0, sizeof(*out)); /* nothing half-taken */
        return WG_BAD;
    }
    out->ver = 1;
    out->have = true;
    return WG_OK;
}

static bool field_ok(const char *field)
{
    return memchr(field, 0, WG_TEXT_MAX + 1) != NULL && wg_text_ok(field);
}

bool wg_valid(const wg_glance_t *g)
{
    return g != NULL && g->ver == 1 && g->have && g->needs <= WG_NEEDS_MAX && g->at >= 1 &&
           g->at <= 9999999999LL && field_ok(g->next) && field_ok(g->wx) && field_ok(g->room) && field_ok(g->note);
}

bool wg_stale(bool now_valid, int64_t now_utc, int64_t at)
{
    if (!now_valid) {
        return true;
    }
    int64_t age = now_utc - at;

    return age > WG_STALE_S || age < -(int64_t)WG_STALE_S;
}

size_t wg_show_text(const char *in, char *out, size_t cap)
{
    const unsigned char *p = (const unsigned char *)in;
    size_t len = 0;

    if (cap == 0) {
        return 0;
    }
    while (in != NULL && *p != 0) {
        uint32_t cp;
        int n = utf8_next(p, &cp);
        const char *put = NULL;
        char one[2] = {0, 0};

        if (n == 0) {
            break; /* not well-formed from here on: show what came before, nothing made up */
        }
        p += n;
        if (cp >= 0x20 && cp < 0x7F) {
            one[0] = (char)cp;
            put = one;
        } else if (cp == 0xB0) {
            put = "\xC2\xB0"; /* the degree sign */
        } else if (cp == 0x2022 || cp == 0xB7) {
            put = "\xE2\x80\xA2"; /* the bullet (the font has no middle dot) */
        } else if (cp == 0x2013 || cp == 0x2014 || cp == 0x2212 || cp == 0x2010 || cp == 0x2011) {
            put = "-";
        } else if (cp == 0x2018 || cp == 0x2019) {
            put = "'";
        } else if (cp == 0x201C || cp == 0x201D) {
            put = "\"";
        } else if (cp == 0x2026) {
            put = "...";
        } else if (cp == 0xA0) {
            put = " ";
        }
        if (put == NULL) {
            continue;
        }
        size_t put_len = strlen(put);
        if (len + put_len >= cap) {
            break;
        }
        memcpy(out + len, put, put_len);
        len += put_len;
    }
    while (len > 0 && out[len - 1] == ' ') {
        len--; /* a heart at the end leaves no loose space */
    }
    out[len] = '\0';
    return len;
}

size_t wg_needs_text(unsigned needs, char *out, size_t cap)
{
    int n;

    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (needs == 0 || needs > WG_NEEDS_MAX) {
        return 0;
    }
    n = snprintf(out, cap, needs == 1 ? "%u thing needs you" : "%u things need you", needs);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n;
}
