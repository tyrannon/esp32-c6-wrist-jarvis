#include "watch_cards.h"

#include <stdio.h>
#include <string.h>

#include "watch_clip.h"

#define LINE_MAX_LEN 200
#define LV_MAGIC 0x19
#define LV_CF_A8 0x0E

/* ---- names ---- */

bool wc_id_ok(const char *id)
{
    size_t n = 0;

    if (id == NULL) {
        return false;
    }
    for (; id[n] != '\0'; n++) {
        char c = id[n];
        if (n >= WC_ID_MAX || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return n >= 1;
}

bool wc_deck_name_ok(const char *name)
{
    if (name == NULL || name[0] != 'D') {
        return false;
    }
    for (int i = 1; i < WC_NAME_LEN; i++) {
        if (name[i] < '0' || name[i] > '9') {
            return false;
        }
    }
    return name[WC_NAME_LEN] == '\0';
}

int wc_part_index(char part)
{
    return part == 'w' ? 0 : (part == 'r' ? 1 : (part == 'm' ? 2 : -1));
}

bool wc_part_ok(char part)
{
    return wc_part_index(part) >= 0;
}

/* ---- images ---- */

uint32_t wc_a4_bytes(unsigned w, unsigned h)
{
    return (uint32_t)((w + 1) / 2) * h;
}

void wc_a4_reset(wc_a4_t *s, unsigned w)
{
    s->w = (uint16_t)w;
    s->x = 0;
}

size_t wc_a4_expand(wc_a4_t *s, const uint8_t *in, size_t n, uint8_t *out)
{
    size_t made = 0;

    if (s->w == 0) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        out[made++] = (uint8_t)((in[i] >> 4) * 17); /* the left pixel */
        s->x++;
        if (s->x < s->w) {
            out[made++] = (uint8_t)((in[i] & 0x0F) * 17);
            s->x++;
        } /* else: an odd width, the low nibble is the row's padding */
        if (s->x >= s->w) {
            s->x = 0;
        }
    }
    return made;
}

void wc_bin_header(uint8_t out[WC_BIN_HEADER_LEN], unsigned w, unsigned h)
{
    out[0] = LV_MAGIC;
    out[1] = LV_CF_A8;
    out[2] = 0; /* flags */
    out[3] = 0;
    out[4] = (uint8_t)(w & 0xFF);
    out[5] = (uint8_t)(w >> 8);
    out[6] = (uint8_t)(h & 0xFF);
    out[7] = (uint8_t)(h >> 8);
    out[8] = out[4]; /* stride = w: one byte per pixel, no padding */
    out[9] = out[5];
    out[10] = 0; /* reserved */
    out[11] = 0;
}

bool wc_bin_header_parse(const uint8_t in[WC_BIN_HEADER_LEN], unsigned *w, unsigned *h)
{
    unsigned iw = (unsigned)in[4] | ((unsigned)in[5] << 8);
    unsigned ih = (unsigned)in[6] | ((unsigned)in[7] << 8);
    unsigned stride = (unsigned)in[8] | ((unsigned)in[9] << 8);

    if (in[0] != LV_MAGIC || in[1] != LV_CF_A8 || in[2] != 0 || in[3] != 0 || in[10] != 0 || in[11] != 0) {
        return false;
    }
    if (iw < 1 || iw > WC_IMG_MAX_W || ih < 1 || ih > WC_IMG_MAX_H || stride != iw) {
        return false;
    }
    *w = iw;
    *h = ih;
    return true;
}

int wc_img_name(char *buf, size_t len, const char *id, char part)
{
    return snprintf(buf, len, "%s_%c.bin", id, part);
}

bool wc_img_name_parse(const char *name, char id[WC_ID_MAX + 1], char *part)
{
    const char *us = name != NULL ? strchr(name, '_') : NULL;
    size_t n;

    if (us == NULL || (n = (size_t)(us - name)) < 1 || n > WC_ID_MAX) {
        return false;
    }
    memcpy(id, name, n);
    id[n] = '\0';
    if (!wc_id_ok(id) || !wc_part_ok(us[1]) || strcmp(us + 2, ".bin") != 0) {
        return false;
    }
    *part = us[1];
    return true;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '+' ? 62 : (c == '/' ? 63 : -1);
}

int wc_b64_decode(const char *in, uint8_t *out, size_t cap)
{
    size_t len = in != NULL ? strlen(in) : 0;
    size_t made = 0;

    if (len == 0 || len % 4 != 0) {
        return -1;
    }
    for (size_t i = 0; i < len; i += 4) {
        bool last = i + 4 == len;
        int pad = 0;
        uint32_t v = 0;

        for (int k = 0; k < 4; k++) {
            char c = in[i + k];
            int d = b64_value(c);
            if (c == '=' && last && k >= 2) {
                pad++;
                d = 0;
            } else if (d < 0 || pad > 0) { /* a wrong char, or data after padding */
                return -1;
            }
            v = (v << 6) | (uint32_t)d;
        }
        if ((pad == 1 && (v & 0xFF) != 0) || (pad == 2 && (v & 0xFFFF) != 0)) {
            return -1; /* stray bits under the padding */
        }
        if (made + (size_t)(3 - pad) > cap) {
            return -1;
        }
        out[made++] = (uint8_t)(v >> 16);
        if (pad < 2) {
            out[made++] = (uint8_t)(v >> 8);
        }
        if (pad < 1) {
            out[made++] = (uint8_t)v;
        }
    }
    return (int)made;
}

/* ---- the Mac's lines ---- */

/* The rest of the line after `word`, when the line starts with it as a whole word; else NULL. */
static const char *after_word(const char *line, const char *word)
{
    size_t n = strlen(word);

    if (strncmp(line, word, n) != 0 || (line[n] != '\0' && line[n] != ' ')) {
        return NULL;
    }
    return line + n;
}

/* One or more spaces, then "<key>=": returns the first char of the value, or NULL. */
static const char *take_key(const char *p, const char *key)
{
    size_t n = strlen(key);

    if (p == NULL || *p != ' ') {
        return NULL;
    }
    while (*p == ' ') {
        p++;
    }
    if (strncmp(p, key, n) != 0 || p[n] != '=') {
        return NULL;
    }
    return p + n + 1;
}

/* Copies the value up to the next space or the end (1..cap-1 chars). Returns the char after it, or NULL. */
static const char *take_word(const char *p, char *buf, size_t cap)
{
    size_t n = 0;

    if (p == NULL) {
        return NULL;
    }
    while (p[n] != '\0' && p[n] != ' ') {
        if (n + 1 >= cap) {
            return NULL;
        }
        buf[n] = p[n];
        n++;
    }
    buf[n] = '\0';
    return n > 0 ? p + n : NULL;
}

/* A plain decimal number of 1..9 digits that ends at a space or the end. */
static const char *take_uint(const char *p, uint32_t *out)
{
    uint32_t v = 0;
    int digits = 0;

    if (p == NULL) {
        return NULL;
    }
    while (*p >= '0' && *p <= '9') {
        if (++digits > 9) {
            return NULL;
        }
        v = v * 10 + (uint32_t)(*p - '0');
        p++;
    }
    if (digits == 0 || (*p != '\0' && *p != ' ')) {
        return NULL;
    }
    *out = v;
    return p;
}

/* Exactly 8 hex digits that end at a space or the end. */
static const char *take_hex8(const char *p, uint32_t *out)
{
    uint32_t v = 0;

    if (p == NULL) {
        return NULL;
    }
    for (int i = 0; i < 8; i++) {
        char c = p[i];
        uint32_t d;
        if (c >= '0' && c <= '9') {
            d = (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = (uint32_t)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            d = (uint32_t)(c - 'A' + 10);
        } else {
            return NULL;
        }
        v = (v << 4) | d;
    }
    if (p[8] != '\0' && p[8] != ' ') {
        return NULL;
    }
    *out = v;
    return p + 8;
}

/* "id=<id> part=<p>": fills out->id / out->part as far as they are good. */
static const char *take_id_part(const char *p, wc_cmd_t *out)
{
    char id[WC_ID_MAX + 2];
    char part[3];

    p = take_word(take_key(p, "id"), id, sizeof(id));
    if (p == NULL || !wc_id_ok(id)) {
        return NULL;
    }
    memcpy(out->id, id, strlen(id) + 1);
    p = take_word(take_key(p, "part"), part, sizeof(part));
    if (p == NULL || part[1] != '\0' || !wc_part_ok(part[0])) {
        return NULL;
    }
    out->part = part[0];
    return p;
}

static bool parse_deck(const char *rest, wc_cmd_t *out)
{
    char name[WC_NAME_LEN + 2];
    uint32_t n = 0;
    const char *p = take_word(take_key(rest, "name"), name, sizeof(name));

    if (p == NULL || !wc_deck_name_ok(name)) {
        return false;
    }
    p = take_uint(take_key(p, "n"), &n);
    if (p == NULL || *p != '\0' || n < 1 || n > WC_MAX_CARDS) {
        return false;
    }
    memcpy(out->name, name, sizeof(out->name));
    out->n = (unsigned)n;
    return true;
}

static bool parse_img(const char *rest, wc_cmd_t *out)
{
    uint32_t w = 0, h = 0, bytes = 0, crc = 0;
    const char *p = take_id_part(rest, out);

    p = take_uint(take_key(p, "w"), &w);
    p = take_uint(take_key(p, "h"), &h);
    p = take_uint(take_key(p, "bytes"), &bytes);
    p = take_hex8(take_key(p, "crc"), &crc);
    if (p == NULL || *p != '\0') {
        return false;
    }
    if (w < 1 || w > WC_IMG_MAX_W || h < 1 || h > WC_IMG_MAX_H || bytes != wc_a4_bytes(w, h)) {
        return false;
    }
    out->w = (unsigned)w;
    out->h = (unsigned)h;
    out->bytes = bytes;
    out->crc = crc;
    return true;
}

static bool parse_imgend(const char *rest, wc_cmd_t *out)
{
    uint32_t crc = 0;
    const char *p = take_hex8(take_key(take_id_part(rest, out), "crc"), &crc);

    if (p == NULL || *p != '\0') {
        return false;
    }
    out->crc = crc;
    return true;
}

static bool parse_data(const char *rest, wc_cmd_t *out)
{
    int n;

    if (*rest != ' ') {
        return false;
    }
    while (*rest == ' ') {
        rest++;
    }
    n = wc_b64_decode(rest, out->data, sizeof(out->data));
    if (n < 1) {
        return false;
    }
    out->data_len = (uint8_t)n;
    return true;
}

static bool parse_did(const char *rest, wc_cmd_t *out)
{
    char id[WC_ID_MAX + 2];
    const char *p;

    if (*rest != ' ') {
        return false;
    }
    while (*rest == ' ') {
        rest++;
    }
    p = take_word(rest, id, sizeof(id));
    if (p == NULL || *p != '\0' || !wc_id_ok(id)) {
        return false;
    }
    memcpy(out->id, id, strlen(id) + 1);
    return true;
}

static bool parse_resack(const char *rest, wc_cmd_t *out)
{
    uint32_t n = 0, crc = 0;
    const char *p = take_hex8(take_key(take_uint(take_key(rest, "n"), &n), "crc"), &crc);

    if (p == NULL || *p != '\0') {
        return false;
    }
    out->n = (unsigned)n;
    out->crc = crc;
    return true;
}

wc_kind_t wc_parse(const char *line, wc_cmd_t *out)
{
    char buf[LINE_MAX_LEN + 1];
    const char *rest;
    wc_kind_t of = WC_NONE;
    bool ok = false;
    size_t n;

    memset(out, 0, sizeof(*out));
    if (line == NULL || (n = strlen(line)) > LINE_MAX_LEN) {
        return WC_NONE;
    }
    memcpy(buf, line, n + 1);
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    if ((rest = after_word(buf, "WATCH1 ID")) != NULL) { /* first: there are hundreds of these */
        of = WC_ID;
        ok = parse_data(rest, out);
    } else if ((rest = after_word(buf, "WATCH1 IMG")) != NULL) {
        of = WC_IMG;
        ok = parse_img(rest, out);
    } else if ((rest = after_word(buf, "WATCH1 IMGEND")) != NULL) {
        of = WC_IMGEND;
        ok = parse_imgend(rest, out);
    } else if ((rest = after_word(buf, "WATCH1 DID")) != NULL) {
        of = WC_DID;
        ok = parse_did(rest, out);
    } else if ((rest = after_word(buf, "WATCH1 DIDEND")) != NULL) {
        of = WC_DIDEND;
        ok = *rest == '\0';
    } else if ((rest = after_word(buf, "WATCH1 DECK BEGIN")) != NULL) {
        of = WC_DECK_BEGIN;
        ok = parse_deck(rest, out);
    } else if ((rest = after_word(buf, "WATCH1 DECK END")) != NULL) {
        of = WC_DECK_END;
        ok = parse_deck(rest, out);
    } else if ((rest = after_word(buf, "WATCH1 RESULTS")) != NULL) {
        of = WC_RESULTS;
        ok = *rest == '\0';
    } else if ((rest = after_word(buf, "WATCH1 RESACK")) != NULL) {
        of = WC_RESACK;
        ok = parse_resack(rest, out);
    }
    out->of = of;
    out->kind = (of == WC_NONE || ok) ? of : WC_BAD;
    return out->kind;
}

/* ---- one image on its way in ---- */

void wc_img_begin(wc_img_t *img, const wc_cmd_t *cmd)
{
    memset(img, 0, sizeof(*img));
    memcpy(img->id, cmd->id, sizeof(img->id));
    img->part = cmd->part;
    img->bytes = cmd->bytes;
    img->crc = cmd->crc;
    img->failed = cmd->kind != WC_IMG;
}

bool wc_img_data(wc_img_t *img, const uint8_t *data, size_t n)
{
    if (img->failed || n > img->bytes - img->got) {
        img->failed = true;
        return false;
    }
    img->crc_run = watch_crc32(img->crc_run, data, n);
    img->got += (uint32_t)n;
    return true;
}

bool wc_img_end_ok(const wc_img_t *img, const wc_cmd_t *end)
{
    return !img->failed && end != NULL && end->kind == WC_IMGEND && strcmp(end->id, img->id) == 0 &&
           end->part == img->part && img->got == img->bytes && img->crc_run == img->crc && end->crc == img->crc;
}

/* ---- is the new deck complete? ---- */

wc_deck_check_t wc_deck_check(unsigned n_announced, const char ids[][WC_ID_MAX + 1], unsigned n_ids,
                              const uint8_t *parts, unsigned *bad_index)
{
    *bad_index = 0;
    if (n_announced < 1 || n_announced > WC_MAX_CARDS || n_ids != n_announced) {
        return WC_DECK_COUNT;
    }
    for (unsigned i = 0; i < n_ids; i++) {
        *bad_index = i;
        if (!wc_id_ok(ids[i])) {
            return WC_DECK_COUNT;
        }
        for (unsigned k = 0; k < i; k++) {
            if (strcmp(ids[i], ids[k]) == 0) {
                return WC_DECK_DUP;
            }
        }
        if ((parts[i] & 7) != 7) {
            return WC_DECK_MISSING;
        }
    }
    *bad_index = 0;
    return WC_DECK_OK;
}

const char *wc_deck_check_text(wc_deck_check_t c)
{
    switch (c) {
    case WC_DECK_OK:
        return "ok";
    case WC_DECK_COUNT:
        return "count";
    case WC_DECK_DUP:
        return "dup";
    default:
        return "missing";
    }
}

/* ---- results ---- */

int wc_res_store_line(char *buf, size_t len, const char *deck, const char *id, bool good, int64_t at)
{
    return snprintf(buf, len, "%s:%s %c %lld", deck, id, good ? 'G' : 'A', (long long)(at > 0 ? at : 0));
}

bool wc_res_store_parse(const char *line, char rid[WC_RID_LEN + 1], bool *good, int64_t *at)
{
    char name[WC_NAME_LEN + 1];
    const char *p;
    size_t n = 0;
    int64_t v = 0;
    int digits = 0;

    if (line == NULL || strlen(line) < WC_NAME_LEN + 2 || line[WC_NAME_LEN] != ':') {
        return false;
    }
    memcpy(name, line, WC_NAME_LEN);
    name[WC_NAME_LEN] = '\0';
    p = line + WC_NAME_LEN + 1;
    while (p[n] != '\0' && p[n] != ' ' && n <= WC_ID_MAX) {
        n++;
    }
    if (!wc_deck_name_ok(name) || n < 1 || n > WC_ID_MAX || p[n] != ' ') {
        return false;
    }
    memcpy(rid, line, WC_NAME_LEN + 1 + n);
    rid[WC_NAME_LEN + 1 + n] = '\0';
    if (!wc_id_ok(rid + WC_NAME_LEN + 1)) {
        return false;
    }
    p += n + 1;
    if ((p[0] != 'A' && p[0] != 'G') || p[1] != ' ') {
        return false;
    }
    *good = p[0] == 'G';
    for (p += 2; *p >= '0' && *p <= '9'; p++) {
        if (++digits > 18) {
            return false;
        }
        v = v * 10 + (*p - '0');
    }
    if (digits == 0 || *p != '\0') {
        return false;
    }
    *at = v;
    return true;
}

int wc_res_wire(char *buf, size_t len, const char *rid, bool good, int64_t at)
{
    return snprintf(buf, len, "rid=%s r=%c at=%lld", rid, good ? 'G' : 'A', (long long)at);
}

uint32_t wc_res_crc_add(uint32_t crc, unsigned index, const char *wire)
{
    if (index > 0) {
        crc = watch_crc32(crc, (const uint8_t *)"\n", 1);
    }
    return watch_crc32(crc, (const uint8_t *)wire, strlen(wire));
}

bool wc_resack_matches(const wc_cmd_t *ack, unsigned n, uint32_t crc)
{
    return ack != NULL && ack->kind == WC_RESACK && ack->n == n && ack->crc == crc;
}

int wc_status_tail(char *buf, size_t len, const char *deck, unsigned left, unsigned results)
{
    return snprintf(buf, len, " deck=%s left=%u results=%u", deck != NULL ? deck : "-", left, results);
}

/* ---- today's order ---- */

static bool bit_get(const uint8_t *bits, unsigned i)
{
    return (bits[i / 8] >> (i % 8)) & 1;
}

static void bit_set(uint8_t *bits, unsigned i)
{
    bits[i / 8] |= (uint8_t)(1u << (i % 8));
}

void wc_session_init(wc_session_t *s, unsigned n)
{
    memset(s, 0, sizeof(*s));
    s->n = (uint8_t)(n > WC_MAX_CARDS ? WC_MAX_CARDS : n);
    s->left = s->n;
}

void wc_session_mark_done(wc_session_t *s, unsigned i)
{
    if (i < s->n && !bit_get(s->done, i)) {
        bit_set(s->done, i);
        s->left--;
    }
}

void wc_session_start(wc_session_t *s)
{
    memset(s->again, 0, sizeof(s->again));
    s->len = 0;
    for (unsigned i = 0; i < s->n; i++) {
        if (!bit_get(s->done, i)) {
            s->q[s->len++] = (uint8_t)i;
        }
    }
}

int wc_session_peek(const wc_session_t *s, unsigned ahead)
{
    return ahead < s->len ? s->q[ahead] : -1;
}

void wc_session_grade(wc_session_t *s, bool good)
{
    if (s->len == 0) {
        return;
    }
    uint8_t card = s->q[0];
    s->len--;
    memmove(&s->q[0], &s->q[1], s->len);
    if (good) {
        wc_session_mark_done(s, card);
        return;
    }
    if (bit_get(s->again, card)) {
        return; /* its one return is used up: out of this session, still left for today */
    }
    bit_set(s->again, card);
    unsigned pos = s->len < WC_REQUEUE_GAP ? s->len : WC_REQUEUE_GAP;
    memmove(&s->q[pos + 1], &s->q[pos], s->len - pos);
    s->q[pos] = card;
    s->len++;
}

/* ---- touch ---- */

static bool inside(int x, int y, int w, int h)
{
    return x >= 0 && y >= 0 && x < w && y < h;
}

wc_tap_t wc_tap_front(int x, int y, int w, int h)
{
    if (!inside(x, y, w, h)) {
        return WC_TAP_NONE;
    }
    return y * 100 < h * 15 ? WC_TAP_HOME : WC_TAP_FLIP;
}

wc_tap_t wc_tap_back(int x, int y, int w, int h)
{
    if (!inside(x, y, w, h)) {
        return WC_TAP_NONE;
    }
    if (y * 100 < h * 15) {
        return WC_TAP_HOME;
    }
    if (y * 100 >= h * 70) {
        return x * 2 < w ? WC_TAP_AGAIN : WC_TAP_GOOD;
    }
    return WC_TAP_NONE;
}

bool wc_home_cards_zone(int x, int y, int w, int h, int band_top)
{
    return inside(x, y, w, h) && y >= band_top && x * 2 >= w;
}

bool wc_is_night(bool rtc_valid, int local_min)
{
    return rtc_valid && (local_min >= 21 * 60 + 30 || local_min < 7 * 60);
}
