#include "watch_proto.h"

#include <stdio.h>
#include <string.h>

/* Skips one or more spaces; NULL when there is none. */
static const char *skip_spaces(const char *p)
{
    if (*p != ' ') {
        return NULL;
    }
    while (*p == ' ') {
        p++;
    }
    return p;
}

/* A decimal integer, optional leading '-', at most 18 digits. Returns the first char after it, or NULL. */
static const char *parse_i64(const char *s, int64_t *out)
{
    const char *p = s;
    bool neg = false;
    int64_t v = 0;
    int digits = 0;

    if (*p == '-') {
        neg = true;
        p++;
    }
    while (*p >= '0' && *p <= '9') {
        if (++digits > 18) {
            return NULL;
        }
        v = v * 10 + (*p - '0');
        p++;
    }
    if (digits == 0) {
        return NULL;
    }
    *out = neg ? -v : v;
    return p;
}

static const char *parse_hex8(const char *s, uint32_t *out)
{
    uint32_t v = 0;

    for (int i = 0; i < 8; i++) {
        char c = s[i];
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
    *out = v;
    return s + 8;
}

/* The rest of the line after `word`, when the line starts with it as a whole word; else NULL. */
static const char *after_word(const char *line, const char *word)
{
    size_t n = strlen(word);

    if (strncmp(line, word, n) != 0 || (line[n] != '\0' && line[n] != ' ')) {
        return NULL;
    }
    return line + n;
}

static wp_kind_t parse_time(const char *rest, wp_cmd_t *out)
{
    int64_t epoch = 0;
    int64_t off = 0;
    const char *p = skip_spaces(rest);

    if (p == NULL || (p = parse_i64(p, &epoch)) == NULL || (p = skip_spaces(p)) == NULL ||
        (p = parse_i64(p, &off)) == NULL || *p != '\0') {
        return WP_TIME_BAD;
    }
    if (epoch < WATCH_CLIP_T_MIN || epoch > WATCH_CLIP_T_MAX || off < -WATCH_OFFSET_MAX_MIN ||
        off > WATCH_OFFSET_MAX_MIN) {
        return WP_TIME_BAD;
    }
    out->epoch = epoch;
    out->off_min = (int)off;
    return WP_TIME;
}

static wp_kind_t parse_clipack(const char *rest, wp_cmd_t *out)
{
    int64_t id = 0;
    uint32_t crc = 0;
    const char *p = skip_spaces(rest);

    if (p == NULL || *p == '-' || (p = parse_i64(p, &id)) == NULL || (p = skip_spaces(p)) == NULL ||
        (p = parse_hex8(p, &crc)) == NULL || *p != '\0') {
        return WP_CLIPACK_BAD;
    }
    if (id < 1 || id > 0xFFFFFFFFLL) {
        return WP_CLIPACK_BAD;
    }
    out->id = (uint32_t)id;
    out->crc = crc;
    return WP_CLIPACK;
}

/* "ms=<n>" and nothing else, n within lo..hi. */
static bool parse_test_ms(const char *rest, uint32_t lo, uint32_t hi, uint32_t *ms_out)
{
    int64_t ms = 0;
    const char *p = skip_spaces(rest);

    if (p == NULL || strncmp(p, "ms=", 3) != 0 || p[3] == '-' || (p = parse_i64(p + 3, &ms)) == NULL || *p != '\0') {
        return false;
    }
    if (ms < (int64_t)lo || ms > (int64_t)hi) {
        return false;
    }
    *ms_out = (uint32_t)ms;
    return true;
}

static wp_kind_t parse_test(const char *rest, wp_cmd_t *out)
{
    const char *p = skip_spaces(rest);

    if (p == NULL) {
        return WP_TEST_BAD;
    }
    if (strcmp(p, "STATE") == 0) {
        return WP_TEST_STATE;
    }
    if (strcmp(p, "PLAY") == 0) {
        return WP_TEST_PLAY;
    }
    if (strncmp(p, "PRESS", 5) == 0 && (p[5] == ' ' || p[5] == '\0')) {
        return parse_test_ms(p + 5, WATCH_TEST_PRESS_MIN_MS, WATCH_TEST_PRESS_MAX_MS, &out->press_ms) ? WP_TEST_PRESS
                                                                                                       : WP_TEST_BAD;
    }
    if (strncmp(p, "ASK", 3) == 0 && (p[3] == ' ' || p[3] == '\0')) {
        return parse_test_ms(p + 3, WATCH_TEST_ASK_MIN_MS, WATCH_TEST_ASK_MAX_MS, &out->press_ms) ? WP_TEST_ASK
                                                                                                   : WP_TEST_BAD;
    }
    return WP_TEST_BAD;
}

wp_kind_t watch_proto_parse(const char *line, wp_cmd_t *out)
{
    char buf[WATCH_LINE_MAX + 1];
    const char *rest;
    size_t n;

    memset(out, 0, sizeof(*out));
    if (line == NULL || (n = strlen(line)) > WATCH_LINE_MAX) {
        return WP_NONE;
    }
    memcpy(buf, line, n + 1);
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    if ((rest = after_word(buf, "WATCH1 TIME")) != NULL) {
        out->kind = parse_time(rest, out);
    } else if ((rest = after_word(buf, "WATCH1 STATUS")) != NULL) {
        out->kind = *rest == '\0' ? WP_STATUS : WP_NONE;
    } else if ((rest = after_word(buf, "WATCH1 SYNC")) != NULL) {
        out->kind = *rest == '\0' ? WP_SYNC : WP_NONE;
    } else if ((rest = after_word(buf, "WATCH1 TEST")) != NULL) {
        out->kind = parse_test(rest, out);
    } else if ((rest = after_word(buf, "WARDEN1 CLIPACK")) != NULL) {
        out->kind = parse_clipack(rest, out);
    }
    return out->kind;
}

bool watch_proto_ack_matches(const wp_cmd_t *cmd, uint32_t id, uint32_t crc)
{
    return cmd != NULL && cmd->kind == WP_CLIPACK && cmd->id == id && cmd->crc == crc;
}

int watch_proto_begin(char *buf, size_t len, const watch_clip_hdr_t *h)
{
    char t[24];

    if (h->t < 0) {
        snprintf(t, sizeof(t), "-");
    } else {
        snprintf(t, sizeof(t), "%lld", (long long)h->t);
    }
    int n = snprintf(buf, len, "WARDEN1 CLIP BEGIN id=%lu rate=%d samples=%lu bytes=%lu boot=%lu crc=%08lx t=%s off=%d",
                     (unsigned long)h->id, WATCH_CLIP_RATE, (unsigned long)h->samples, (unsigned long)(h->samples / 2),
                     (unsigned long)h->boot, (unsigned long)h->crc, t, (int)h->off);
    if (n > 0 && (size_t)n < len && (h->flags & WATCH_CLIP_F_ASK) != 0) { /* 0.6.8: only an ask says so */
        n += snprintf(buf + n, len - (size_t)n, " ask=1 voice=%d", (h->flags & WATCH_CLIP_F_VOICE) != 0 ? 1 : 0);
    }
    return n;
}

int watch_proto_end(char *buf, size_t len, uint32_t id, uint32_t crc)
{
    return snprintf(buf, len, "WARDEN1 CLIP END id=%lu crc=%08lx", (unsigned long)id, (unsigned long)crc);
}

int watch_proto_status(char *buf, size_t len, unsigned clips, unsigned long free_bytes, bool bat, int vbat_mv,
                       bool rtc_valid, const char *fw)
{
    char vbat[12];

    if (vbat_mv < 0) {
        snprintf(vbat, sizeof(vbat), "-");
    } else {
        snprintf(vbat, sizeof(vbat), "%d", vbat_mv);
    }
    return snprintf(buf, len, "WATCH1 STATUS clips=%u free=%lu bat=%d vbat=%s rtc=%s fw=%s", clips, free_bytes,
                    bat ? 1 : 0, vbat, rtc_valid ? "valid" : "invalid", fw);
}

int watch_proto_hold(char *buf, size_t len, const watch_hold_t *h)
{
    return snprintf(buf, len,
                    "hold n=%lu end=%s wait=%lu listen=%lu reads=%lu smp=%lu kept=%lu rmax=%lu err=%ld retry=%u "
                    "peak=%u blips=%u radio=%u up=%lu test=%u",
                    (unsigned long)h->seq, watch_hold_end_name(h->end), (unsigned long)h->wait_ms,
                    (unsigned long)h->listen_ms, (unsigned long)h->reads, (unsigned long)h->samples,
                    (unsigned long)h->kept, (unsigned long)h->read_max_ms, (long)h->err, (unsigned)h->retries,
                    (unsigned)h->peak, (unsigned)h->blips, (unsigned)h->radio, (unsigned long)h->up_ms,
                    h->test ? 1u : 0u);
}

const char *watch_proto_reset_word(int reason)
{
    static const char *const words[] = {
        "unknown",    /* 0: ESP_RST_UNKNOWN */
        "poweron",    /* 1: ESP_RST_POWERON */
        "ext",        /* 2: ESP_RST_EXT */
        "sw",         /* 3: ESP_RST_SW */
        "panic",      /* 4: ESP_RST_PANIC */
        "int_wdt",    /* 5: ESP_RST_INT_WDT */
        "task_wdt",   /* 6: ESP_RST_TASK_WDT */
        "wdt",        /* 7: ESP_RST_WDT */
        "deepsleep",  /* 8: ESP_RST_DEEPSLEEP */
        "brownout",   /* 9: ESP_RST_BROWNOUT */
        "sdio",       /* 10: ESP_RST_SDIO */
        "usb",        /* 11: ESP_RST_USB */
        "jtag",       /* 12: ESP_RST_JTAG */
        "efuse",      /* 13: ESP_RST_EFUSE */
        "pwr_glitch", /* 14: ESP_RST_PWR_GLITCH */
        "cpu_lockup", /* 15: ESP_RST_CPU_LOCKUP */
    };

    if (reason < 0 || reason >= (int)(sizeof(words) / sizeof(words[0]))) {
        return "unknown";
    }
    return words[reason];
}
