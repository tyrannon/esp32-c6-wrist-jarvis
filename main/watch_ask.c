#include "watch_ask.h"

#include <stdio.h>
#include <string.h>

/* now has passed t (wrap-safe). */
static bool reached(uint32_t now, uint32_t t)
{
    return (int32_t)(now - t) >= 0;
}

/* ---- the gesture ---- */

void wa_gest_init(wa_gest_t *g)
{
    memset(g, 0, sizeof(*g));
}

bool wa_gest_step(wa_gest_t *g, const wa_gin_t *in, uint32_t now)
{
    bool down = in->real || in->sim;

    switch (g->phase) {
    case WA_G_IDLE:
        if (down && in->ok) {
            g->phase = WA_G_ARMING;
            g->down_at = now;
            g->sim_start = in->sim && !in->real;
            g->real_seen = in->real;
        }
        break;
    case WA_G_ARMING:
        g->real_seen = g->real_seen || in->real;
        if (!down) {
            g->phase = WA_G_IDLE; /* let go before WA_HOLD_MS: nothing happened */
        } else if (!in->ok) {
            g->phase = WA_G_SPENT; /* still down, but home is not what it was: this touch is nobody's now */
        } else if ((uint32_t)(now - g->down_at) >= WA_HOLD_MS) {
            g->phase = WA_G_ASKING;
            g->ask_at = now;
        }
        break;
    case WA_G_ASKING:
        g->real_seen = g->real_seen || in->real;
        if (!down) {
            g->phase = WA_G_IDLE;
        } else if ((uint32_t)(now - g->ask_at) >= WA_ASK_MAX_MS) {
            g->phase = WA_G_SPENT;
        }
        break;
    default: /* WA_G_SPENT */
        if (!down) {
            g->phase = WA_G_IDLE;
        }
        break;
    }
    return g->phase == WA_G_ASKING;
}

bool wa_gest_test(const wa_gest_t *g)
{
    return g->sim_start && !g->real_seen;
}

bool wa_gest_owns_touch(const wa_gest_t *g)
{
    return g->phase != WA_G_IDLE;
}

/* ---- the gates ---- */

bool wa_voice_flag(bool voice_on, bool night, bool quiet)
{
    return voice_on && !night && !quiet;
}

bool wa_play_ok(const wa_gate_t *g)
{
    if (g->mic_open || g->hold_on) {
        return false; /* never beside the microphone; a new hold stops it at once */
    }
    if (g->test) {
        return true;
    }
    return g->voice_on && g->voice_clip && !g->night && !g->quiet;
}

/* ---- the ask's id ---- */

void wa_ask_id(uint32_t boot, uint32_t id, uint32_t crc, char out[WA_ID_MAX + 1])
{
    char stem[48];

    /* tools/watch/watch_sync.py _ask_id_from_path: the spool file is "<boot>-<id>-<crc:08x>.wcp"; its stem, with
     * anything outside [A-Za-z0-9-] made '-', stripped of '-' at both ends, cut to 16 characters. Ours has no such
     * characters and starts and ends with a digit, so the only thing left to do is the cut. */
    snprintf(stem, sizeof(stem), "%lu-%lu-%08lx", (unsigned long)boot, (unsigned long)id, (unsigned long)crc);
    strncpy(out, stem, WA_ID_MAX);
    out[WA_ID_MAX] = '\0';
}

/* ---- the Mac's lines ---- */

/* The rest of the line after `word` when it starts with it as a whole word (then a space or the end); else NULL. */
static const char *after_word(const char *line, const char *word)
{
    size_t n = strlen(word);

    if (strncmp(line, word, n) != 0 || (line[n] != ' ' && line[n] != '\0')) {
        return NULL;
    }
    return line + n;
}

/* " id=<1..16 of [A-Za-z0-9-]>" -> the rest after the id (at its space or the end), or NULL. */
static const char *take_id(const char *p, char id[WA_ID_MAX + 1])
{
    size_t n = 0;

    if (strncmp(p, " id=", 4) != 0) {
        return NULL;
    }
    p += 4;
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-') {
        if (n >= WA_ID_MAX) {
            return NULL;
        }
        id[n++] = *p++;
    }
    if (n == 0) {
        return NULL;
    }
    id[n] = '\0';
    return p;
}

/* " <key>=<[1-9][0-9]*, at most 9 digits>" -> the rest, or NULL. */
static const char *take_count(const char *p, const char *key, uint32_t *out)
{
    size_t k = strlen(key);
    uint32_t v = 0;
    int digits = 0;

    if (p[0] != ' ' || strncmp(p + 1, key, k) != 0 || p[1 + k] != '=') {
        return NULL;
    }
    p += 2 + k;
    if (*p < '1' || *p > '9') {
        return NULL;
    }
    while (*p >= '0' && *p <= '9') {
        if (++digits > 9) {
            return NULL;
        }
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
    }
    *out = v;
    return p;
}

/* " crc=<exactly 8 lower-case hex>" -> the rest, or NULL. */
static const char *take_crc(const char *p, uint32_t *out)
{
    uint32_t v = 0;

    if (strncmp(p, " crc=", 5) != 0) {
        return NULL;
    }
    p += 5;
    for (int i = 0; i < 8; i++) {
        char c = p[i];
        uint32_t d;
        if (c >= '0' && c <= '9') {
            d = (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = (uint32_t)(c - 'a' + 10);
        } else {
            return NULL;
        }
        v = (v << 4) | d;
    }
    *out = v;
    return p + 8;
}

static wa_line_t parse_ans(const char *rest, wa_msg_t *out)
{
    size_t n;

    rest = take_id(rest, out->id);
    if (rest == NULL || strncmp(rest, " text=", 6) != 0) {
        return WA_L_BAD;
    }
    rest += 6;
    n = strlen(rest);
    if (n == 0 || n > WA_TEXT_MAX) {
        return WA_L_BAD;
    }
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)rest[i] < 32u || (unsigned char)rest[i] > 126u) {
            return WA_L_BAD; /* the Mac sends printable ASCII only */
        }
    }
    memcpy(out->text, rest, n + 1);
    return WA_L_ANS;
}

static wa_line_t parse_aud(const char *rest, wa_msg_t *out)
{
    rest = take_id(rest, out->id);
    if (rest == NULL || (rest = take_count(rest, "n", &out->n)) == NULL ||
        (rest = take_count(rest, "of", &out->of)) == NULL || (rest = take_crc(rest, &out->crc)) == NULL ||
        rest[0] != ' ') {
        return WA_L_BAD;
    }
    rest++;
    out->b64 = rest;
    out->b64_len = strlen(rest);
    if (out->n > out->of || out->of > WA_AUD_MAX_RECORDS || out->b64_len == 0 || out->b64_len > WA_AUD_B64_MAX ||
        out->b64_len % 4 != 0) {
        return WA_L_BAD;
    }
    for (size_t i = 0; i < out->b64_len; i++) {
        char c = rest[i];
        bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
        if (!alpha && c != '=') {
            return WA_L_BAD;
        }
    }
    return WA_L_AUD;
}

static wa_line_t parse_audend(const char *rest, wa_msg_t *out)
{
    rest = take_id(rest, out->id);
    if (rest == NULL || (rest = take_count(rest, "n", &out->n)) == NULL ||
        (rest = take_count(rest, "smp", &out->smp)) == NULL || (rest = take_crc(rest, &out->crc)) == NULL ||
        *rest != '\0' || out->n > WA_AUD_MAX_RECORDS) {
        return WA_L_BAD;
    }
    return WA_L_AUDEND;
}

wa_line_t wa_parse(const char *line, wa_msg_t *out)
{
    const char *rest;

    memset(out, 0, sizeof(*out));
    out->kind = WA_L_NONE;
    if (line == NULL) {
        return out->kind;
    }
    if ((rest = after_word(line, "WATCH1 ANS")) != NULL) {
        out->kind = parse_ans(rest, out);
    } else if ((rest = after_word(line, "WATCH1 AUDEND")) != NULL) {
        out->kind = parse_audend(rest, out);
    } else if ((rest = after_word(line, "WATCH1 AUD")) != NULL) {
        out->kind = parse_aud(rest, out);
    }
    if (out->kind == WA_L_BAD) { /* nothing half-read is ever used */
        memset(out, 0, sizeof(*out));
        out->kind = WA_L_BAD;
    }
    return out->kind;
}

/* ---- the answer on screen ---- */

unsigned wa_wrap(const char *text, unsigned cols, unsigned max_lines, char *out, size_t cap)
{
    unsigned lines = 0; /* lines started */
    size_t o = 0;
    size_t cur = 0;     /* characters on the line being built */
    bool cut = false;
    const char *p = text;

    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (text == NULL || cols < 8 || max_lines == 0) {
        return 0;
    }
    while (*p != '\0' && !cut) {
        while (*p == ' ') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *w = p;
        while (*p != '\0' && *p != ' ') {
            p++;
        }
        size_t wl = (size_t)(p - w);
        while (wl > 0) {
            if (lines > 0 && cur + 1 + wl <= cols) { /* after a space, on the same line */
                if (o + wl + 5 > cap) {
                    cut = true;
                    break;
                }
                out[o++] = ' ';
                memcpy(out + o, w, wl);
                o += wl;
                cur += 1 + wl;
                wl = 0;
                break;
            }
            /* a new line (the first costs nothing); a word longer than a whole line is cut at the line's end */
            size_t take = wl > cols ? cols : wl;
            if ((lines > 0 && lines >= max_lines) || o + take + 5 > cap) {
                cut = true;
                break;
            }
            if (lines > 0) {
                out[o++] = '\n';
            }
            memcpy(out + o, w, take);
            o += take;
            cur = take;
            lines++;
            w += take;
            wl -= take;
        }
    }
    if (cut && lines > 0) { /* "..." closes the last line, inside cols */
        size_t start = o;
        while (start > 0 && out[start - 1] != '\n') {
            start--;
        }
        while (o - start + 3 > cols && o > start) {
            o--;
        }
        while (o > start && out[o - 1] == ' ') {
            o--;
        }
        memcpy(out + o, "...", 3);
        o += 3;
    }
    out[o] = '\0';
    return lines;
}

/* ---- the session ---- */

void wa_sess_init(wa_sess_t *s)
{
    memset(s, 0, sizeof(*s));
}

static void forget_ask(wa_sess_t *s)
{
    s->id[0] = '\0';
    s->voice = false;
    s->acked = false;
    s->window = false;
    s->aud_until = 0;
    s->aud_first_until = 0;
    s->aud_seen = false;
    s->card_until = 0;
}

void wa_sess_hold_start(wa_sess_t *s, uint32_t now, bool test)
{
    memset(s, 0, sizeof(*s));
    s->phase = WA_HOLDING;
    s->since = now;
    s->test = test;
}

void wa_sess_hold_end(wa_sess_t *s, uint32_t now)
{
    if (s->phase == WA_HOLDING && !s->released) {
        s->released = true;
        s->since = now;
    }
}

wa_settle_t wa_sess_settle(wa_sess_t *s, uint32_t now, bool cap_busy, bool clip_saved, const char *id, bool voice)
{
    if (s->phase != WA_HOLDING || !s->released) {
        return WA_SETTLE_WAIT;
    }
    if (cap_busy && (uint32_t)(now - s->since) < WA_SETTLE_MAX_MS) {
        return WA_SETTLE_WAIT;
    }
    if (!cap_busy && clip_saved && !s->test && id != NULL && id[0] != '\0') {
        s->phase = WA_THINKING;
        s->since = now;
        s->released = false;
        strncpy(s->id, id, WA_ID_MAX);
        s->id[WA_ID_MAX] = '\0';
        s->voice = voice;
        return WA_SETTLE_THINK;
    }
    s->phase = WA_IDLE;
    s->since = now;
    s->released = false;
    forget_ask(s);
    return WA_SETTLE_NONE;
}

static bool is_awaited(const wa_sess_t *s, const char *id)
{
    return id != NULL && s->id[0] != '\0' && strcmp(s->id, id) == 0;
}

void wa_sess_acked(wa_sess_t *s, const char *id)
{
    if (s->phase == WA_THINKING && is_awaited(s, id)) {
        s->acked = true;
    }
}

void wa_sess_sync_end(wa_sess_t *s, uint32_t now)
{
    if (s->phase == WA_THINKING && s->acked && !s->window) {
        s->window = true;
        s->window_at = now;
    }
}

bool wa_sess_ans(wa_sess_t *s, uint32_t now, const char *id)
{
    if (s->phase != WA_THINKING || !is_awaited(s, id)) {
        return false;
    }
    s->phase = WA_ANSWER;
    s->since = now;
    s->window = false;
    s->aud_until = now + WA_AUD_WAIT_MS;
    s->aud_first_until = now + WA_AUD_FIRST_MS;
    s->aud_seen = false;
    s->card_until = now + WA_CARD_MS;
    s->noans = false;
    return true;
}

bool wa_sess_aud_expected(const wa_sess_t *s, uint32_t now)
{
    if (!(s->phase == WA_ANSWER || s->phase == WA_PLAYING) || !s->voice) {
        return false;
    }
    return s->aud_seen ? !reached(now, s->aud_until + 1u) : !reached(now, s->aud_first_until);
}

bool wa_sess_aud_open(const wa_sess_t *s, uint32_t now, const char *id)
{
    return is_awaited(s, id) && wa_sess_aud_expected(s, now);
}

bool wa_sess_aud_accept(wa_sess_t *s, uint32_t now, const char *id, bool stopped, bool ended, bool take)
{
    if (stopped || ended || !take || !wa_sess_aud_open(s, now, id)) {
        return false;
    }
    wa_sess_aud_note(s);
    return true;
}

void wa_sess_aud_note(wa_sess_t *s)
{
    if (s->phase == WA_ANSWER || s->phase == WA_PLAYING) {
        s->aud_seen = true;
    }
}

bool wa_test_play_ok(wa_phase_t phase, bool stream_open, bool playing)
{
    return phase == WA_IDLE && !stream_open && !playing;
}

void wa_sess_play(wa_sess_t *s, uint32_t now, bool playing)
{
    if (playing && s->phase == WA_ANSWER) {
        s->phase = WA_PLAYING;
        s->since = now;
    } else if (!playing && s->phase == WA_PLAYING) {
        s->phase = WA_ANSWER;
        s->since = now;
    }
}

static void to_idle(wa_sess_t *s, uint32_t now)
{
    s->phase = WA_IDLE;
    s->since = now;
    forget_ask(s);
}

void wa_sess_dismiss(wa_sess_t *s, uint32_t now)
{
    if (s->phase == WA_ANSWER || s->phase == WA_PLAYING) {
        to_idle(s, now);
    }
    s->noans = false;
}

static bool think_expired(const wa_sess_t *s, uint32_t now, bool link_busy)
{
    uint32_t elapsed = now - s->since;

    if (s->window) {
        return (uint32_t)(now - s->window_at) >= WA_ANS_WAIT_MS;
    }
    return elapsed >= WA_THINK_MAX_MS || (!link_busy && elapsed >= WA_NOSYNC_MS);
}

void wa_sess_tick(wa_sess_t *s, uint32_t now, bool link_busy)
{
    switch (s->phase) {
    case WA_THINKING:
        if (think_expired(s, now, link_busy)) {
            to_idle(s, now);
            s->noans = true;
            s->noans_until = now + WA_NOANS_MS;
        }
        break;
    case WA_ANSWER:
        if (reached(now, s->card_until)) {
            to_idle(s, now);
        }
        break;
    case WA_IDLE:
        if (s->noans && reached(now, s->noans_until)) {
            s->noans = false;
        }
        break;
    default:
        break;
    }
}

uint32_t wa_sess_keep_open_ms(const wa_sess_t *s, uint32_t now)
{
    uint32_t until = 0;

    if (s->phase == WA_THINKING && s->window) {
        until = s->window_at + WA_ANS_WAIT_MS;
    } else if (wa_sess_aud_expected(s, now)) {
        until = s->aud_seen ? s->aud_until : s->aud_first_until;
    }
    if (until == 0 || reached(now, until)) {
        return 0;
    }
    return (uint32_t)(until - now) + 1000u; /* a second's slack: the tick, not the socket, ends the wait */
}

wa_view_t wa_sess_view(const wa_sess_t *s)
{
    switch (s->phase) {
    case WA_THINKING:
        return WA_V_THINK;
    case WA_ANSWER:
    case WA_PLAYING:
        return WA_V_ANSWER;
    case WA_IDLE:
        return s->noans ? WA_V_NOANS : WA_V_NONE;
    default:
        return WA_V_NONE;
    }
}

const char *wa_phase_word(wa_phase_t phase)
{
    static const char *const words[] = {"idle", "holding", "thinking", "answer", "playing"};

    return (unsigned)phase < sizeof(words) / sizeof(words[0]) ? words[phase] : "idle";
}
