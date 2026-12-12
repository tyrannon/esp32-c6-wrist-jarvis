#include "familiar_wlink.h"

#include <string.h>

#include "familiar_wipe.h"
#include "familiar_prefs.h"            /* familiar_crc16: the same checksum the other records use */

enum {
    OFFSET_MAGIC0 = 0,
    OFFSET_MAGIC1 = 1,
    OFFSET_VERSION = 2,
    OFFSET_SSID_LEN = 3,
    OFFSET_PASS_LEN = 4,
    OFFSET_HOST_LEN = 5,
    OFFSET_PORT = 6,                  /* two bytes, big endian */
    OFFSET_SSID = 8,
    OFFSET_PASS = OFFSET_SSID + FAMILIAR_WLINK_SSID_MAX,                 /* 40 */
    OFFSET_HOST = OFFSET_PASS + FAMILIAR_WLINK_PASS_MAX,                 /* 103 */
    OFFSET_KEY = OFFSET_HOST + FAMILIAR_WLINK_HOST_MAX,                  /* 167 */
    OFFSET_CRC = OFFSET_KEY + FAMILIAR_WLINK_KEY_BYTES,                  /* 199 .. 200 */
    BLOB_USED = OFFSET_CRC + 2,                                          /* 201; the rest of the 208 is zero */
};
_Static_assert(BLOB_USED <= FAMILIAR_WLINK_BLOB_BYTES, "the record must fit its size");

static bool printable_run(const char *text, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if ((unsigned char)text[i] < 0x20U || (unsigned char)text[i] > 0x7EU) {
            return false;
        }
    }
    return true;
}

/* A host is a name or an address in lower case: letters, digits, dots, hyphens; not empty, no leading dot or hyphen, no empty label. */
static bool host_ok(const char *host)
{
    const size_t length = strnlen(host, FAMILIAR_WLINK_HOST_MAX + 1U);
    if (length == 0U || length > FAMILIAR_WLINK_HOST_MAX || host[0] == '.' || host[0] == '-' || host[length - 1U] == '.' || host[length - 1U] == '-') {
        return false;
    }
    char previous = 0;
    for (size_t i = 0; i < length; ++i) {
        const char c = host[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
        if (!ok || (c == '.' && previous == '.')) {
            return false;
        }
        previous = c;
    }
    return true;
}

bool familiar_wlink_valid(const familiar_wlink_config_t *config)
{
    if (config == NULL || config->ssid_len == 0U || config->ssid_len > FAMILIAR_WLINK_SSID_MAX) {
        return false;
    }
    const size_t pass = strnlen(config->pass, FAMILIAR_WLINK_PASS_MAX + 1U);
    if (pass < FAMILIAR_WLINK_PASS_MIN || pass > FAMILIAR_WLINK_PASS_MAX || !printable_run(config->pass, pass)) {
        return false;
    }
    if (!host_ok(config->host) || config->port < FAMILIAR_WLINK_PORT_MIN) {
        return false;
    }
    uint8_t any = 0;
    for (size_t i = 0; i < FAMILIAR_WLINK_KEY_BYTES; ++i) {
        any = (uint8_t)(any | config->key[i]);
    }
    return any != 0U;                                              // an all-zero secret is no secret
}

size_t familiar_wlink_encode(const familiar_wlink_config_t *config, uint8_t *out, size_t capacity)
{
    if (!familiar_wlink_valid(config) || out == NULL || capacity < FAMILIAR_WLINK_BLOB_BYTES) {
        return 0U;
    }
    memset(out, 0, FAMILIAR_WLINK_BLOB_BYTES);
    out[OFFSET_MAGIC0] = 'W';
    out[OFFSET_MAGIC1] = 'L';
    out[OFFSET_VERSION] = (uint8_t)FAMILIAR_WLINK_VERSION;
    out[OFFSET_SSID_LEN] = config->ssid_len;
    out[OFFSET_PASS_LEN] = (uint8_t)strlen(config->pass);
    out[OFFSET_HOST_LEN] = (uint8_t)strlen(config->host);
    out[OFFSET_PORT] = (uint8_t)(config->port >> 8);
    out[OFFSET_PORT + 1] = (uint8_t)config->port;
    memcpy(out + OFFSET_SSID, config->ssid, config->ssid_len);
    memcpy(out + OFFSET_PASS, config->pass, out[OFFSET_PASS_LEN]);
    memcpy(out + OFFSET_HOST, config->host, out[OFFSET_HOST_LEN]);
    memcpy(out + OFFSET_KEY, config->key, FAMILIAR_WLINK_KEY_BYTES);
    const uint16_t crc = familiar_crc16(out, OFFSET_CRC);
    out[OFFSET_CRC] = (uint8_t)crc;
    out[OFFSET_CRC + 1] = (uint8_t)(crc >> 8);
    return FAMILIAR_WLINK_BLOB_BYTES;
}

familiar_wlink_status_t familiar_wlink_decode(const uint8_t *blob, size_t length, familiar_wlink_config_t *out)
{
    memset(out, 0, sizeof(*out));
    if (blob == NULL || length == 0U) {
        return FAMILIAR_WLINK_ABSENT;
    }
    if (length != FAMILIAR_WLINK_BLOB_BYTES) {
        return FAMILIAR_WLINK_BAD_SIZE;
    }
    if (blob[OFFSET_MAGIC0] != 'W' || blob[OFFSET_MAGIC1] != 'L') {
        return FAMILIAR_WLINK_BAD_MAGIC;
    }
    if (blob[OFFSET_VERSION] != (uint8_t)FAMILIAR_WLINK_VERSION) {
        return FAMILIAR_WLINK_BAD_VERSION;
    }
    const uint16_t stored = (uint16_t)(blob[OFFSET_CRC] | ((uint16_t)blob[OFFSET_CRC + 1] << 8));
    if (stored != familiar_crc16(blob, OFFSET_CRC)) {
        return FAMILIAR_WLINK_BAD_CRC;
    }
    const unsigned ssid_len = blob[OFFSET_SSID_LEN];
    const unsigned pass_len = blob[OFFSET_PASS_LEN];
    const unsigned host_len = blob[OFFSET_HOST_LEN];
    familiar_wlink_config_t config;
    memset(&config, 0, sizeof(config));
    if (ssid_len == 0U || ssid_len > FAMILIAR_WLINK_SSID_MAX || pass_len > FAMILIAR_WLINK_PASS_MAX || host_len > FAMILIAR_WLINK_HOST_MAX) {
        return FAMILIAR_WLINK_BAD_VALUE;
    }
    config.ssid_len = (uint8_t)ssid_len;
    memcpy(config.ssid, blob + OFFSET_SSID, ssid_len);
    memcpy(config.pass, blob + OFFSET_PASS, pass_len);
    memcpy(config.host, blob + OFFSET_HOST, host_len);
    config.port = (uint16_t)(((uint16_t)blob[OFFSET_PORT] << 8) | blob[OFFSET_PORT + 1]);
    memcpy(config.key, blob + OFFSET_KEY, FAMILIAR_WLINK_KEY_BYTES);
    familiar_wlink_status_t result = FAMILIAR_WLINK_BAD_VALUE;
    if (familiar_wlink_valid(&config)) {
        *out = config;
        result = FAMILIAR_WLINK_OK;
    }
    familiar_wipe(&config, sizeof(config));                              /* the working copy of the secrets does not stay on the stack */
    return result;
}

const char *familiar_wlink_status_name(familiar_wlink_status_t status)
{
    switch (status) {
    case FAMILIAR_WLINK_OK: return "ok";
    case FAMILIAR_WLINK_ABSENT: return "absent";
    case FAMILIAR_WLINK_BAD_SIZE: return "bad_size";
    case FAMILIAR_WLINK_BAD_MAGIC: return "bad_magic";
    case FAMILIAR_WLINK_BAD_VERSION: return "bad_version";
    case FAMILIAR_WLINK_BAD_CRC: return "bad_crc";
    case FAMILIAR_WLINK_BAD_VALUE: return "bad_value";
    }
    return "unknown";
}

/* ------------------------------------------------------------------------------------------ provisioning */

enum {
    HAVE_PORT = 1U << 4,
    HAVE_ALL = 0x1FU,
};

void familiar_wlink_stage_clear(familiar_wlink_stage_t *stage)
{
    familiar_wipe(stage, sizeof(*stage));                                /* not optimised away: this is a secret being wiped */
}

void familiar_wlink_stage_begin(familiar_wlink_stage_t *stage)
{
    familiar_wlink_stage_clear(stage);
    stage->begun = true;
}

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

familiar_wlink_stage_result_t familiar_wlink_stage_put(familiar_wlink_stage_t *stage, familiar_wlink_field_t field, unsigned offset, const char *hex, size_t hex_length)
{
    if (stage == NULL || !stage->begun) {
        return FAMILIAR_WLINK_STAGE_NOT_STARTED;
    }
    if ((unsigned)field > (unsigned)FAMILIAR_WLINK_FIELD_KEY) {
        return FAMILIAR_WLINK_STAGE_BAD_FIELD;
    }
    if (hex == NULL || hex_length == 0U || hex_length % 2U != 0U) {
        return FAMILIAR_WLINK_STAGE_BAD_HEX;
    }
    const size_t count = hex_length / 2U;
    if (count > FAMILIAR_WLINK_CHUNK_MAX) {
        return FAMILIAR_WLINK_STAGE_TOO_LONG;
    }
    if (offset != stage->length[field]) {
        return FAMILIAR_WLINK_STAGE_BAD_OFFSET;
    }
    static const unsigned limits[4] = {FAMILIAR_WLINK_SSID_MAX, FAMILIAR_WLINK_PASS_MAX, FAMILIAR_WLINK_HOST_MAX, FAMILIAR_WLINK_KEY_BYTES};
    if (offset + count > limits[field]) {
        return FAMILIAR_WLINK_STAGE_TOO_LONG;
    }
    uint8_t bytes[FAMILIAR_WLINK_CHUNK_MAX];
    for (size_t i = 0; i < count; ++i) {
        const int high = hex_digit(hex[i * 2U]);
        const int low = hex_digit(hex[i * 2U + 1U]);
        if (high < 0 || low < 0) {
            return FAMILIAR_WLINK_STAGE_BAD_HEX;
        }
        bytes[i] = (uint8_t)((high << 4) | low);
    }
    switch (field) {
    case FAMILIAR_WLINK_FIELD_SSID:
        memcpy(stage->config.ssid + offset, bytes, count);
        stage->config.ssid_len = (uint8_t)(offset + count);
        break;
    case FAMILIAR_WLINK_FIELD_PASS:
        memcpy(stage->config.pass + offset, bytes, count);                 /* (staged as bytes; commit insists that they are printable) */
        break;
    case FAMILIAR_WLINK_FIELD_HOST:
        memcpy(stage->config.host + offset, bytes, count);
        break;
    case FAMILIAR_WLINK_FIELD_KEY:
        memcpy(stage->config.key + offset, bytes, count);
        break;
    }
    stage->length[field] = (uint8_t)(offset + count);
    stage->have = (uint8_t)(stage->have | (1U << (unsigned)field));
    return FAMILIAR_WLINK_STAGE_OK;
}

familiar_wlink_stage_result_t familiar_wlink_stage_port(familiar_wlink_stage_t *stage, unsigned port)
{
    if (stage == NULL || !stage->begun) {
        return FAMILIAR_WLINK_STAGE_NOT_STARTED;
    }
    if (port < FAMILIAR_WLINK_PORT_MIN || port > 65535U) {
        return FAMILIAR_WLINK_STAGE_BAD_VALUE;
    }
    stage->config.port = (uint16_t)port;
    stage->have = (uint8_t)(stage->have | HAVE_PORT);
    return FAMILIAR_WLINK_STAGE_OK;
}

/* Canonical form: ssid length, ssid, password length, password, host length, host, the port (two bytes, big endian), the key. */
uint16_t familiar_wlink_stage_crc(const familiar_wlink_config_t *config)
{
    uint8_t buffer[1U + FAMILIAR_WLINK_SSID_MAX + 1U + FAMILIAR_WLINK_PASS_MAX + 1U + FAMILIAR_WLINK_HOST_MAX + 2U + FAMILIAR_WLINK_KEY_BYTES];
    size_t at = 0;
    buffer[at++] = config->ssid_len;
    memcpy(buffer + at, config->ssid, config->ssid_len);
    at += config->ssid_len;
    const size_t pass = strnlen(config->pass, FAMILIAR_WLINK_PASS_MAX);
    buffer[at++] = (uint8_t)pass;
    memcpy(buffer + at, config->pass, pass);
    at += pass;
    const size_t host = strnlen(config->host, FAMILIAR_WLINK_HOST_MAX);
    buffer[at++] = (uint8_t)host;
    memcpy(buffer + at, config->host, host);
    at += host;
    buffer[at++] = (uint8_t)(config->port >> 8);
    buffer[at++] = (uint8_t)config->port;
    memcpy(buffer + at, config->key, FAMILIAR_WLINK_KEY_BYTES);
    at += FAMILIAR_WLINK_KEY_BYTES;
    const uint16_t crc = familiar_crc16(buffer, at);
    familiar_wipe(buffer, sizeof(buffer));                               /* it held the password and the key */
    return crc;
}

familiar_wlink_stage_result_t familiar_wlink_stage_commit(familiar_wlink_stage_t *stage, unsigned crc, familiar_wlink_config_t *out)
{
    if (stage == NULL || !stage->begun) {
        return FAMILIAR_WLINK_STAGE_NOT_STARTED;
    }
    familiar_wlink_stage_result_t result = FAMILIAR_WLINK_STAGE_OK;
    if (stage->have != HAVE_ALL || stage->length[FAMILIAR_WLINK_FIELD_KEY] != FAMILIAR_WLINK_KEY_BYTES) {
        result = FAMILIAR_WLINK_STAGE_INCOMPLETE;
    }
    else if (crc > 0xFFFFU || crc != familiar_wlink_stage_crc(&stage->config)) {
        result = FAMILIAR_WLINK_STAGE_BAD_CRC;
    }
    else if (!familiar_wlink_valid(&stage->config)) {
        result = FAMILIAR_WLINK_STAGE_BAD_VALUE;
    }
    else if (out != NULL) {
        *out = stage->config;
    }
    familiar_wlink_stage_clear(stage);                                    /* success or not, nothing staged is kept */
    return result;
}

/* ------------------------------------------------------------------------------------------ the USB lines */

#include <stdio.h>

#define LINK_PREFIX "OCFY1 LINK "
#define LINK_LINE_MAX 128U

const char *familiar_wlink_op_name(familiar_wlink_op_t op)
{
    switch (op) {
    case FAMILIAR_WLINK_OP_BEGIN: return "BEGIN";
    case FAMILIAR_WLINK_OP_PUT: return "PUT";
    case FAMILIAR_WLINK_OP_PORT: return "PORT";
    case FAMILIAR_WLINK_OP_COMMIT: return "COMMIT";
    case FAMILIAR_WLINK_OP_ABORT: return "ABORT";
    case FAMILIAR_WLINK_OP_FORGET: return "FORGET";
    case FAMILIAR_WLINK_OP_STATUS: return "STATUS";
    case FAMILIAR_WLINK_OP_NONE: break;
    }
    return "NONE";
}

const char *familiar_wlink_stage_reason(familiar_wlink_stage_result_t result)
{
    switch (result) {
    case FAMILIAR_WLINK_STAGE_OK: return "ok";
    case FAMILIAR_WLINK_STAGE_NOT_STARTED: return "not_started";
    case FAMILIAR_WLINK_STAGE_BAD_FIELD: return "bad_field";
    case FAMILIAR_WLINK_STAGE_BAD_HEX: return "bad_hex";
    case FAMILIAR_WLINK_STAGE_BAD_OFFSET: return "bad_offset";
    case FAMILIAR_WLINK_STAGE_TOO_LONG: return "too_long";
    case FAMILIAR_WLINK_STAGE_BAD_VALUE: return "bad_value";
    case FAMILIAR_WLINK_STAGE_INCOMPLETE: return "incomplete";
    case FAMILIAR_WLINK_STAGE_BAD_CRC: return "bad_crc";
    }
    return "unknown";
}

/* A whole decimal number (no sign, no spaces, at most 9 digits). */
static bool parse_number(const char *text, size_t length, uint32_t *out)
{
    if (length == 0U || length > 9U) {
        return false;
    }
    uint32_t value = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        value = value * 10U + (uint32_t)(text[i] - '0');
    }
    *out = value;
    return true;
}

familiar_wlink_parse_result_t familiar_wlink_parse(const char *line, familiar_wlink_command_t *out)
{
    memset(out, 0, sizeof(*out));
    if (line == NULL || strncmp(line, LINK_PREFIX, strlen(LINK_PREFIX)) != 0) {
        return FAMILIAR_WLINK_PARSE_NOT_LINK;
    }
    const size_t total = strnlen(line, LINK_LINE_MAX + 1U);
    if (total > LINK_LINE_MAX) {
        return FAMILIAR_WLINK_PARSE_BAD;
    }
    const char *cursor = line + strlen(LINK_PREFIX);
    static const struct {
        const char *name;
        familiar_wlink_op_t op;
    } ops[] = {{"BEGIN", FAMILIAR_WLINK_OP_BEGIN}, {"PUT", FAMILIAR_WLINK_OP_PUT}, {"PORT", FAMILIAR_WLINK_OP_PORT}, {"COMMIT", FAMILIAR_WLINK_OP_COMMIT},
               {"ABORT", FAMILIAR_WLINK_OP_ABORT}, {"FORGET", FAMILIAR_WLINK_OP_FORGET}, {"STATUS", FAMILIAR_WLINK_OP_STATUS}};
    familiar_wlink_op_t op = FAMILIAR_WLINK_OP_NONE;
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        const size_t length = strlen(ops[i].name);
        if (strncmp(cursor, ops[i].name, length) == 0 && (cursor[length] == ' ' || cursor[length] == '\0')) {
            op = ops[i].op;
            cursor += length;
            break;
        }
    }
    if (op == FAMILIAR_WLINK_OP_NONE) {
        return FAMILIAR_WLINK_PARSE_BAD;
    }
    out->op = op;
    unsigned seen = 0;                                                      /* bit per key: 1 seq, 2 f, 4 o, 8 h, 16 n, 32 c */
    while (*cursor != '\0') {
        if (*cursor != ' ') {
            return FAMILIAR_WLINK_PARSE_BAD;
        }
        cursor++;
        const char *end = cursor;
        while (*end != '\0' && *end != ' ') {
            end++;
        }
        const size_t length = (size_t)(end - cursor);
        if (length < 3U || cursor[1] != '=' ) {
            if (!(length >= 5U && strncmp(cursor, "seq=", 4U) == 0)) {
                return FAMILIAR_WLINK_PARSE_BAD;
            }
        }
        const char *value;
        size_t value_length;
        unsigned bit;
        if (length >= 5U && strncmp(cursor, "seq=", 4U) == 0) {
            value = cursor + 4;
            value_length = length - 4U;
            bit = 1U;
            uint32_t seq;
            if (!parse_number(value, value_length, &seq) || seq == 0U) {
                return FAMILIAR_WLINK_PARSE_BAD;
            }
            out->seq = seq;
        }
        else {
            value = cursor + 2;
            value_length = length - 2U;
            uint32_t number;
            switch (cursor[0]) {
            case 'f':
                bit = 2U;
                if (value_length != 1U) {
                    return FAMILIAR_WLINK_PARSE_BAD;
                }
                if (value[0] == 's') {
                    out->field = FAMILIAR_WLINK_FIELD_SSID;
                }
                else if (value[0] == 'p') {
                    out->field = FAMILIAR_WLINK_FIELD_PASS;
                }
                else if (value[0] == 'h') {
                    out->field = FAMILIAR_WLINK_FIELD_HOST;
                }
                else if (value[0] == 'k') {
                    out->field = FAMILIAR_WLINK_FIELD_KEY;
                }
                else {
                    return FAMILIAR_WLINK_PARSE_BAD;
                }
                break;
            case 'o':
                bit = 4U;
                if (!parse_number(value, value_length, &number) || number > 255U) {
                    return FAMILIAR_WLINK_PARSE_BAD;
                }
                out->offset = number;
                break;
            case 'h':
                bit = 8U;
                out->hex = value;
                out->hex_length = value_length;
                break;
            case 'n':
                bit = 16U;
                if (!parse_number(value, value_length, &number)) {
                    return FAMILIAR_WLINK_PARSE_BAD;
                }
                out->number = number;
                break;
            case 'c': {
                bit = 32U;
                if (value_length != 4U) {
                    return FAMILIAR_WLINK_PARSE_BAD;
                }
                unsigned crc = 0;
                for (size_t i = 0; i < 4U; ++i) {
                    const int digit = hex_digit(value[i]);
                    if (digit < 0) {
                        return FAMILIAR_WLINK_PARSE_BAD;
                    }
                    crc = (crc << 4) | (unsigned)digit;
                }
                out->number = crc;
                break;
            }
            default:
                return FAMILIAR_WLINK_PARSE_BAD;
            }
        }
        if ((seen & bit) != 0U) {
            return FAMILIAR_WLINK_PARSE_BAD;                                 /* a key twice */
        }
        seen |= bit;
        cursor = end;
    }
    unsigned required = 1U;
    switch (op) {
    case FAMILIAR_WLINK_OP_PUT: required = 1U | 2U | 4U | 8U; break;
    case FAMILIAR_WLINK_OP_PORT: required = 1U | 16U; break;
    case FAMILIAR_WLINK_OP_COMMIT: required = 1U | 32U; break;
    default: break;
    }
    return seen == required ? FAMILIAR_WLINK_PARSE_OK : FAMILIAR_WLINK_PARSE_BAD;
}

familiar_wlink_stage_result_t familiar_wlink_apply(familiar_wlink_stage_t *stage, const familiar_wlink_command_t *command, familiar_wlink_config_t *committed, bool *did_commit)
{
    if (did_commit != NULL) {
        *did_commit = false;
    }
    switch (command->op) {
    case FAMILIAR_WLINK_OP_BEGIN:
        familiar_wlink_stage_begin(stage);
        return FAMILIAR_WLINK_STAGE_OK;
    case FAMILIAR_WLINK_OP_PUT:
        return familiar_wlink_stage_put(stage, command->field, command->offset, command->hex, command->hex_length);
    case FAMILIAR_WLINK_OP_PORT:
        return familiar_wlink_stage_port(stage, command->number);
    case FAMILIAR_WLINK_OP_COMMIT: {
        const familiar_wlink_stage_result_t result = familiar_wlink_stage_commit(stage, command->number, committed);
        if (result == FAMILIAR_WLINK_STAGE_OK && did_commit != NULL) {
            *did_commit = true;
        }
        return result;
    }
    case FAMILIAR_WLINK_OP_ABORT:
        familiar_wlink_stage_clear(stage);
        return FAMILIAR_WLINK_STAGE_OK;
    case FAMILIAR_WLINK_OP_FORGET:
    case FAMILIAR_WLINK_OP_STATUS:
    case FAMILIAR_WLINK_OP_NONE:
        break;
    }
    return FAMILIAR_WLINK_STAGE_OK;
}

size_t familiar_wlink_format_ack(char *out, size_t capacity, uint32_t seq, familiar_wlink_op_t op)
{
    const int n = snprintf(out, capacity, "OCFY1 LINKACK seq=%lu op=%s", (unsigned long)seq, familiar_wlink_op_name(op));
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0U;
}

size_t familiar_wlink_format_nak(char *out, size_t capacity, uint32_t seq, familiar_wlink_op_t op, const char *reason)
{
    const int n = snprintf(out, capacity, "OCFY1 LINKNAK seq=%lu op=%s r=%s", (unsigned long)seq, familiar_wlink_op_name(op), reason);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0U;
}

size_t familiar_wlink_format_status(char *out, size_t capacity, uint32_t seq, bool provisioned, const char *link_state, const char *store)
{
    const int n = snprintf(out, capacity, "OCFY1 LINKSTAT seq=%lu p=%d s=%s st=%s", (unsigned long)seq, provisioned ? 1 : 0, link_state, store);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0U;
}

bool familiar_wlink_stage_expired(const familiar_wlink_stage_t *stage, uint64_t last_ms, uint64_t now_ms)
{
    return stage != NULL && stage->begun && now_ms >= last_ms && now_ms - last_ms > (uint64_t)FAMILIAR_WLINK_STAGE_IDLE_MS;
}
