#include "familiar_mdns.h"

#include <string.h>

enum {
    TYPE_A = 1,
    CLASS_IN = 1,
    HEADER_BYTES = 12,
    MAX_LABEL = 63,
    MAX_NAME = 255,
    MAX_HOPS = 8,
    MAX_RECORDS = 32,
};

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

bool familiar_mdns_is_local_name(const char *host)
{
    if (host == NULL) {
        return false;
    }
    const size_t length = strlen(host);
    if (length < 7U || length > FAMILIAR_MDNS_NAME_MAX) {
        return false;
    }
    const char *tail = host + length - 6U;
    for (unsigned i = 0; i < 6U; ++i) {
        if (lower(tail[i]) != ".local"[i]) {
            return false;
        }
    }
    return tail[-1] != '.';
}

bool familiar_mdns_parse_ipv4_literal(const char *text, uint8_t ipv4[4])
{
    if (text == NULL) {
        return false;
    }
    const char *p = text;
    for (unsigned part = 0; part < 4U; ++part) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        unsigned value = 0;
        unsigned digits = 0;
        const char *start = p;
        while (*p >= '0' && *p <= '9') {
            value = value * 10U + (unsigned)(*p - '0');
            digits++;
            p++;
            if (digits > 3U || value > 255U) {
                return false;
            }
        }
        if (digits > 1U && *start == '0') {
            return false;                                           /* "010" is not an address anyone means */
        }
        ipv4[part] = (uint8_t)value;
        if (part < 3U) {
            if (*p != '.') {
                return false;
            }
            p++;
        }
    }
    return *p == '\0';
}

size_t familiar_mdns_build_query(const char *host, uint8_t *out, size_t capacity)
{
    if (host == NULL || out == NULL) {
        return 0;
    }
    const size_t length = strlen(host);
    if (length == 0U || length > FAMILIAR_MDNS_NAME_MAX || HEADER_BYTES + length + 2U + 4U > capacity) {
        return 0;
    }
    memset(out, 0, HEADER_BYTES);
    out[5] = 1;                                                     /* one question; id 0 and flags 0: a standard query */
    size_t at = HEADER_BYTES;
    size_t label_start = 0;
    for (size_t i = 0; i <= length; ++i) {
        if (i == length || host[i] == '.') {
            const size_t label = i - label_start;
            if (label == 0U || label > MAX_LABEL) {
                return 0;
            }
            out[at++] = (uint8_t)label;
            for (size_t j = label_start; j < i; ++j) {
                out[at++] = (uint8_t)lower(host[j]);
            }
            label_start = i + 1U;
        }
    }
    out[at++] = 0;
    out[at++] = 0;
    out[at++] = TYPE_A;
    out[at++] = 0;
    out[at++] = CLASS_IN;
    return at;
}

static unsigned u16(const uint8_t *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

/* Reads the name at `*at` (following compression) into `name` as lower case, dotted. Advances *at past the name as it appears in place. False on anything malformed. */
static bool read_name(const uint8_t *packet, size_t length, size_t *at, char *name, size_t capacity)
{
    size_t pos = *at;
    size_t out = 0;
    unsigned hops = 0;
    bool jumped = false;
    size_t resume = 0;
    for (;;) {
        if (pos >= length) {
            return false;
        }
        const unsigned c = packet[pos];
        if (c == 0U) {
            pos++;
            break;
        }
        if ((c & 0xC0U) == 0xC0U) {
            if (pos + 1U >= length || ++hops > (unsigned)MAX_HOPS) {
                return false;
            }
            const size_t target = ((size_t)(c & 0x3FU) << 8) | packet[pos + 1U];
            if (!jumped) {
                resume = pos + 2U;
                jumped = true;
            }
            if (target >= length) {
                return false;
            }
            pos = target;
            continue;
        }
        if ((c & 0xC0U) != 0U || c > (unsigned)MAX_LABEL || pos + 1U + c > length) {
            return false;
        }
        if (out + c + 2U > capacity) {
            return false;
        }
        if (out > 0U) {
            name[out++] = '.';
        }
        for (unsigned i = 0; i < c; ++i) {
            name[out++] = lower((char)packet[pos + 1U + i]);
        }
        pos += 1U + c;
    }
    name[out] = '\0';
    *at = jumped ? resume : pos;
    return true;
}

bool familiar_mdns_parse_answer(const uint8_t *packet, size_t length, const char *host, uint8_t ipv4[4])
{
    if (packet == NULL || host == NULL || ipv4 == NULL || length < HEADER_BYTES || (packet[2] & 0x80U) == 0U) {
        return false;                                              /* too short, or not a response */
    }
    char wanted[MAX_NAME + 1];
    const size_t host_length = strlen(host);
    if (host_length == 0U || host_length > FAMILIAR_MDNS_NAME_MAX) {
        return false;
    }
    for (size_t i = 0; i <= host_length; ++i) {
        wanted[i] = lower(host[i]);
    }
    const unsigned questions = u16(packet + 4);
    const unsigned records = u16(packet + 6) + u16(packet + 8) + u16(packet + 10);
    size_t at = HEADER_BYTES;
    char name[MAX_NAME + 1];
    for (unsigned q = 0; q < questions && q < (unsigned)MAX_RECORDS; ++q) {
        if (!read_name(packet, length, &at, name, sizeof(name)) || at + 4U > length) {
            return false;
        }
        at += 4U;
    }
    for (unsigned r = 0; r < records && r < (unsigned)MAX_RECORDS; ++r) {
        if (!read_name(packet, length, &at, name, sizeof(name)) || at + 10U > length) {
            return false;
        }
        const unsigned type = u16(packet + at);
        const unsigned klass = u16(packet + at + 2U) & 0x7FFFU;     /* the top bit is "cache flush", not part of the class */
        const unsigned rdlength = u16(packet + at + 8U);
        at += 10U;
        if (at + rdlength > length) {
            return false;
        }
        if (type == (unsigned)TYPE_A && klass == (unsigned)CLASS_IN && rdlength == 4U && strcmp(name, wanted) == 0) {
            memcpy(ipv4, packet + at, 4U);
            return true;
        }
        at += rdlength;
    }
    return false;
}
