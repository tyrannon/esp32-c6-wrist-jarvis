#include "watch_wifiline.h"

#include <stdio.h>
#include <string.h>

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

static bool all_zero(const uint8_t *p, size_t n)
{
    uint8_t any = 0;

    for (size_t i = 0; i < n; i++) {
        any |= p[i];
    }
    return any == 0;
}

/* Exactly 64 lower-case hex digits. */
static bool hex_key(const char *text, uint8_t out[WWL_KEY_BYTES])
{
    for (size_t i = 0; i < WWL_KEY_BYTES; i++) {
        int hi = hex_digit(text[2 * i]);
        int lo = hi < 0 ? -1 : hex_digit(text[2 * i + 1]);
        if (lo < 0) {
            return false;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

/* "<64 hex> <64 hex>", nothing else; all-zero keys refused. */
static bool parse_pair(const char *keys, wwl_cmd_t *out)
{
    if (strlen(keys) != 2 * 2 * WWL_KEY_BYTES + 1 || keys[2 * WWL_KEY_BYTES] != ' ') {
        return false;
    }
    if (!hex_key(keys, out->mac_pub) || !hex_key(keys + 2 * WWL_KEY_BYTES + 1, out->psk)) {
        return false;
    }
    return !all_zero(out->mac_pub, WWL_KEY_BYTES) && !all_zero(out->psk, WWL_KEY_BYTES);
}

/* "<host as hex> <port>": 1..64 printable bytes without a space, a decimal port 1024..65535. */
static bool parse_link(const char *p, wwl_cmd_t *out)
{
    size_t n = 0;
    unsigned long port = 0;
    int digits = 0;

    while (*p != '\0' && *p != ' ') {
        int hi = hex_digit(p[0]);
        int lo = hi < 0 ? -1 : hex_digit(p[1]);
        if (lo < 0 || n >= WWL_HOST_MAX) {
            return false;
        }
        unsigned char c = (unsigned char)((hi << 4) | lo);
        if (c <= 0x20 || c > 0x7E) {
            return false;
        }
        out->host[n++] = (char)c;
        p += 2;
    }
    if (n == 0 || *p != ' ') {
        return false;
    }
    for (p++; *p != '\0'; p++) {
        if (*p < '0' || *p > '9' || ++digits > 5) {
            return false;
        }
        port = port * 10 + (unsigned long)(*p - '0');
    }
    if (digits == 0 || port < WWL_PORT_MIN || port > 65535) {
        return false;
    }
    out->host[n] = '\0';
    out->port = (uint16_t)port;
    return true;
}

static bool is_wifi(const char *line)
{
    static const char head[] = WWL_PREFIX "WIFI";
    size_t n = sizeof(head) - 1;

    return strncmp(line, head, n) == 0 && (line[n] == ' ' || line[n] == '\0');
}

wwl_kind_t wwl_parse(const char *line, wwl_cmd_t *out)
{
    static const char link[] = WWL_PREFIX "WIFI LINK ";
    static const char pair[] = WWL_PREFIX "WIFI PAIR ";

    memset(out, 0, sizeof(*out));
    if (line == NULL || !is_wifi(line)) {
        out->kind = WWL_NOT_WIFI;
    } else if (strncmp(line, link, sizeof(link) - 1) == 0) {
        out->kind = parse_link(line + sizeof(link) - 1, out) ? WWL_LINK : WWL_LINK_BAD;
        if (out->kind == WWL_LINK_BAD) {
            memset(out->host, 0, sizeof(out->host));
            out->port = 0;
        }
    } else if (strncmp(line, pair, sizeof(pair) - 1) == 0) {
        out->kind = parse_pair(line + sizeof(pair) - 1, out) ? WWL_PAIR : WWL_PAIR_BAD;
        if (out->kind == WWL_PAIR_BAD) {
            memset(out->mac_pub, 0, sizeof(out->mac_pub));
            memset(out->psk, 0, sizeof(out->psk));
        }
    } else if (strcmp(line, WWL_PREFIX "WIFI FORGET") == 0) {
        out->kind = WWL_FORGET;
    } else {
        out->kind = WWL_ENGINE;
    }
    return out->kind;
}

int wwl_paired_line(char *buf, size_t len, const uint8_t pub[WWL_KEY_BYTES])
{
    char hex[2 * WWL_KEY_BYTES + 1];

    for (size_t i = 0; i < WWL_KEY_BYTES; i++) {
        snprintf(hex + 2 * i, 3, "%02x", (unsigned)pub[i]);
    }
    return snprintf(buf, len, WWL_PREFIX "WIFI PAIRED %s", hex);
}

int wwl_hello(char *buf, size_t len, const char *fw, unsigned clips, unsigned results, const char *deck)
{
    return snprintf(buf, len, WWL_PREFIX "HELLO fw=%s clips=%u results=%u deck=%s", fw, clips, results,
                    (deck != NULL && deck[0] != '\0') ? deck : "-");
}

/* true when the line starts with WATCH1 and then exactly this word. */
static bool verb_is(const char *line, const char *verb)
{
    size_t p = sizeof(WWL_PREFIX) - 1;
    size_t n = strlen(verb);

    return strncmp(line, WWL_PREFIX, p) == 0 && strncmp(line + p, verb, n) == 0 &&
           (line[p + n] == ' ' || line[p + n] == '\0');
}

wwl_net_t wwl_net_route(const char *line)
{
    if (line == NULL) {
        return WWL_NET_DROP;
    }
    if (is_wifi(line)) {
        return WWL_NET_DROP; /* settings and keys come over the cable only */
    }
    /* Decks stay cable-only in 0.4.0. One answer per step, as the cable gives: the data lines get none. */
    if (verb_is(line, "DECK") || verb_is(line, "IMGEND") || verb_is(line, "DIDEND")) {
        return WWL_NET_DECK_REFUSE;
    }
    if (verb_is(line, "IMG") || verb_is(line, "ID") || verb_is(line, "DID") || verb_is(line, "TEST")) {
        return WWL_NET_DROP;
    }
    if (strcmp(line, WWL_PREFIX "BYE") == 0) {
        return WWL_NET_BYE;
    }
    return WWL_NET_HANDLE;
}
