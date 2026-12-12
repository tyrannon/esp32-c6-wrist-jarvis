#include "familiar_wifiline.h"

#include <stdio.h>
#include <string.h>

#include "familiar_wipe.h"

#define LINE_MAX 128U                               /* the longest line the device accepts (FAMILIAR_PROTOCOL_MAX_LINE) */
#define OUT_LINE_MAX 192U                           /* the longest line it sends (FAMILIAR_WIRE_LINE_MAX): a STATUS with a 32-byte SSID in hex is longer than 128 */

bool familiar_wifiline_is_wifi(const char *line, const char *prefix)
{
    if (line == NULL || prefix == NULL) {
        return false;
    }
    const size_t n = strlen(prefix);
    return strncmp(line, prefix, n) == 0 && strncmp(line + n, "WIFI", 4U) == 0 && (line[n + 4U] == ' ' || line[n + 4U] == '\0');
}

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

static bool parse_hex4(const char *text, size_t length, unsigned *out)
{
    if (length != 4U) {
        return false;
    }
    unsigned value = 0;
    for (size_t i = 0; i < 4U; ++i) {
        const char c = text[i];
        const int digit = c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1);
        if (digit < 0) {
            return false;
        }
        value = (value << 4) | (unsigned)digit;
    }
    *out = value;
    return true;
}

const char *familiar_wifiline_op_name(familiar_wifiop_t op)
{
    switch (op) {
    case FAMILIAR_WIFIOP_BEGIN: return "BEGIN";
    case FAMILIAR_WIFIOP_PUT: return "PUT";
    case FAMILIAR_WIFIOP_META: return "META";
    case FAMILIAR_WIFIOP_COMMIT: return "COMMIT";
    case FAMILIAR_WIFIOP_ABORT: return "ABORT";
    case FAMILIAR_WIFIOP_LIST: return "LIST";
    case FAMILIAR_WIFIOP_FORGET: return "FORGET";
    case FAMILIAR_WIFIOP_PRIORITY: return "PRIORITY";
    case FAMILIAR_WIFIOP_STATUS: return "STATUS";
    case FAMILIAR_WIFIOP_SCAN: return "SCAN";
    case FAMILIAR_WIFIOP_NONE: break;
    }
    return "NONE";
}

familiar_wifiparse_t familiar_wifiline_parse(const char *line, const char *prefix, familiar_wifiline_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!familiar_wifiline_is_wifi(line, prefix)) {
        return FAMILIAR_WIFIPARSE_NOT_WIFI;
    }
    if (strnlen(line, LINE_MAX + 1U) > LINE_MAX) {
        return FAMILIAR_WIFIPARSE_BAD;
    }
    const char *cursor = line + strlen(prefix) + 4U;
    if (*cursor != ' ') {
        return FAMILIAR_WIFIPARSE_BAD;
    }
    cursor++;
    static const struct {
        const char *name;
        familiar_wifiop_t op;
    } ops[] = {{"BEGIN", FAMILIAR_WIFIOP_BEGIN}, {"PUT", FAMILIAR_WIFIOP_PUT}, {"META", FAMILIAR_WIFIOP_META}, {"COMMIT", FAMILIAR_WIFIOP_COMMIT}, {"ABORT", FAMILIAR_WIFIOP_ABORT},
               {"LIST", FAMILIAR_WIFIOP_LIST}, {"FORGET", FAMILIAR_WIFIOP_FORGET}, {"PRIORITY", FAMILIAR_WIFIOP_PRIORITY}, {"STATUS", FAMILIAR_WIFIOP_STATUS}, {"SCAN", FAMILIAR_WIFIOP_SCAN}};
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        const size_t length = strlen(ops[i].name);
        if (strncmp(cursor, ops[i].name, length) == 0 && (cursor[length] == ' ' || cursor[length] == '\0')) {
            out->op = ops[i].op;
            cursor += length;
            break;
        }
    }
    if (out->op == FAMILIAR_WIFIOP_NONE) {
        return FAMILIAR_WIFIPARSE_BAD;
    }
    unsigned seen = 0;                                             /* bit per key: 1 seq, 2 f, 4 o, 8 h, 16 pos, 32 fl, 64 c, 128 i */
    while (*cursor != '\0') {
        if (*cursor != ' ') {
            return FAMILIAR_WIFIPARSE_BAD;
        }
        cursor++;
        const char *end = cursor;
        while (*end != '\0' && *end != ' ') {
            end++;
        }
        const char *equals = memchr(cursor, '=', (size_t)(end - cursor));
        if (equals == NULL || equals == cursor) {
            return FAMILIAR_WIFIPARSE_BAD;
        }
        const size_t key_length = (size_t)(equals - cursor);
        const char *value = equals + 1;
        const size_t value_length = (size_t)(end - value);
        uint32_t number = 0;
        unsigned bit = 0;
        if (key_length == 3U && strncmp(cursor, "seq", 3U) == 0) {
            bit = 1U;
            if (!parse_number(value, value_length, &number) || number == 0U) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
            out->seq = number;
        }
        else if (key_length == 1U && cursor[0] == 'f') {
            bit = 2U;
            if (value_length != 1U || (value[0] != 's' && value[0] != 'p')) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
            out->field = value[0];
        }
        else if (key_length == 1U && cursor[0] == 'o') {
            bit = 4U;
            if (!parse_number(value, value_length, &number) || number > 255U) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
            out->offset = number;
        }
        else if (key_length == 1U && cursor[0] == 'h') {
            bit = 8U;
            if (value_length == 0U || value_length > 2U * 40U || value_length % 2U != 0U) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
            out->hex = value;
            out->hex_length = value_length;
        }
        else if (key_length == 3U && strncmp(cursor, "pos", 3U) == 0) {
            bit = 16U;
            if (!parse_number(value, value_length, &number) || number >= FAMILIAR_WIFIREC_MAX_NETWORKS) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
            out->pos = number;
        }
        else if (key_length == 2U && strncmp(cursor, "fl", 2U) == 0) {
            bit = 32U;
            if (!parse_number(value, value_length, &number) || number > 3U) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
            out->flags = number;
        }
        else if (key_length == 1U && cursor[0] == 'c') {
            bit = 64U;
            if (!parse_hex4(value, value_length, &out->crc)) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
        }
        else if (key_length == 1U && cursor[0] == 'i') {
            bit = 128U;
            if (value_length == 3U && strncmp(value, "all", 3U) == 0) {
                out->all = true;
            }
            else if (!parse_number(value, value_length, &number) || number >= FAMILIAR_WIFIREC_MAX_NETWORKS) {
                return FAMILIAR_WIFIPARSE_BAD;
            }
            else {
                out->index = number;
            }
        }
        else {
            return FAMILIAR_WIFIPARSE_BAD;
        }
        if ((seen & bit) != 0U) {
            return FAMILIAR_WIFIPARSE_BAD;                           /* a key twice */
        }
        seen |= bit;
        cursor = end;
    }
    unsigned required = 1U;
    switch (out->op) {
    case FAMILIAR_WIFIOP_PUT: required |= 2U | 4U | 8U; break;
    case FAMILIAR_WIFIOP_META: required |= 16U | 32U; break;
    case FAMILIAR_WIFIOP_COMMIT: required |= 64U; break;
    case FAMILIAR_WIFIOP_FORGET: required |= 128U; break;
    case FAMILIAR_WIFIOP_PRIORITY: required |= 128U | 16U; break;
    default: break;
    }
    if (seen != required || (out->all && out->op != FAMILIAR_WIFIOP_FORGET)) {
        return FAMILIAR_WIFIPARSE_BAD;                              /* exactly the keys the verb takes */
    }
    return FAMILIAR_WIFIPARSE_OK;
}

const char *familiar_wifiline_stage_reason(familiar_wifistage_result_t result)
{
    switch (result) {
    case FAMILIAR_WIFISTAGE_NOT_STARTED: return "not_started";
    case FAMILIAR_WIFISTAGE_BAD_FIELD: return "bad_field";
    case FAMILIAR_WIFISTAGE_BAD_HEX: return "bad_hex";
    case FAMILIAR_WIFISTAGE_BAD_OFFSET: return "bad_offset";
    case FAMILIAR_WIFISTAGE_TOO_LONG: return "too_long";
    case FAMILIAR_WIFISTAGE_BAD_VALUE: return "bad_value";
    case FAMILIAR_WIFISTAGE_INCOMPLETE: return "incomplete";
    case FAMILIAR_WIFISTAGE_BAD_CRC: return "bad_crc";
    case FAMILIAR_WIFISTAGE_OK: break;
    }
    return "bad_line";
}

size_t familiar_wifiline_format_ack(char *out, size_t capacity, const char *prefix, uint32_t seq, familiar_wifiop_t op, int count)
{
    const int n = count < 0 ? snprintf(out, capacity, "%sWIFIACK seq=%u op=%s", prefix, (unsigned)seq, familiar_wifiline_op_name(op))
                            : snprintf(out, capacity, "%sWIFIACK seq=%u op=%s n=%d", prefix, (unsigned)seq, familiar_wifiline_op_name(op), count);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0U;
}

size_t familiar_wifiline_format_nak(char *out, size_t capacity, const char *prefix, uint32_t seq, familiar_wifiop_t op, const char *reason)
{
    const int n = snprintf(out, capacity, "%sWIFINAK seq=%u op=%s r=%s", prefix, (unsigned)seq, familiar_wifiline_op_name(op), reason);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0U;
}

static size_t put_hex(char *out, size_t capacity, size_t at, const uint8_t *data, size_t length)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < length && at + 2U < capacity; ++i) {
        out[at++] = digits[data[i] >> 4];
        out[at++] = digits[data[i] & 0x0FU];
    }
    out[at] = '\0';
    return at;
}

size_t familiar_wifiline_format_net(char *out, size_t capacity, const char *prefix, uint32_t seq, unsigned index, const familiar_wifinet_t *net)
{
    const int head = snprintf(out, capacity, "%sWIFINET seq=%u i=%u pos=%u fl=%u ssid=", prefix, (unsigned)seq, index, index, (unsigned)net->flags);        /* (no secret, no length of it) */
    if (head <= 0 || (size_t)head + 2U * net->ssid_len + 1U > capacity) {
        return 0U;
    }
    return put_hex(out, capacity, (size_t)head, net->ssid, net->ssid_len);
}

size_t familiar_wifiline_format_ap(char *out, size_t capacity, const char *prefix, uint32_t seq, const uint8_t *ssid, size_t ssid_len, int rssi, unsigned channel, bool open)
{
    const int head = snprintf(out, capacity, "%sWIFIAP seq=%u ssid=", prefix, (unsigned)seq);
    if (head <= 0 || (size_t)head + 2U * ssid_len + 1U > capacity) {
        return 0U;
    }
    size_t at = put_hex(out, capacity, (size_t)head, ssid, ssid_len);
    const int tail = snprintf(out + at, capacity - at, " rssi=%d ch=%u open=%u", rssi, channel, open ? 1U : 0U);
    return tail > 0 && at + (size_t)tail < capacity ? at + (size_t)tail : 0U;
}

static void nak(const familiar_wifiline_ops_t *ops, const familiar_wifiline_t *command, const char *reason)
{
    char line[OUT_LINE_MAX + 1U];
    if (familiar_wifiline_format_nak(line, sizeof(line), ops->prefix, command->seq, command->op, reason) > 0U) {
        ops->emit(ops->context, line);
    }
}

static void ack(const familiar_wifiline_ops_t *ops, const familiar_wifiline_t *command, int count)
{
    char line[OUT_LINE_MAX + 1U];
    if (familiar_wifiline_format_ack(line, sizeof(line), ops->prefix, command->seq, command->op, count) > 0U) {
        ops->emit(ops->context, line);
    }
}

static void load_or_empty(const familiar_wifiline_ops_t *ops, familiar_wifirec_t *rec)
{
    if (ops->load == NULL || !ops->load(ops->context, rec)) {
        memset(rec, 0, sizeof(*rec));
    }
}

familiar_wifiline_effect_t familiar_wifiline_apply(familiar_wifistage_t *stage, const familiar_wifiline_t *command, const familiar_wifiline_ops_t *ops, const familiar_wifiline_env_t *env)
{
    familiar_wifiline_effect_t effect = FAMILIAR_WIFIEFFECT_NONE;
    familiar_wifirec_t rec;
    char line[OUT_LINE_MAX + 1U];
    switch (command->op) {
    case FAMILIAR_WIFIOP_BEGIN:
        familiar_wifistage_begin(stage);
        ack(ops, command, -1);
        break;
    case FAMILIAR_WIFIOP_ABORT:
        familiar_wifistage_clear(stage);
        ack(ops, command, -1);
        break;
    case FAMILIAR_WIFIOP_PUT:
    case FAMILIAR_WIFIOP_META: {
        const familiar_wifistage_result_t result = command->op == FAMILIAR_WIFIOP_PUT ? familiar_wifistage_put(stage, command->field, command->offset, command->hex, command->hex_length)
                                                                                      : familiar_wifistage_meta(stage, command->pos, command->flags);
        if (result != FAMILIAR_WIFISTAGE_OK) {
            familiar_wifistage_clear(stage);                         /* a refused step ends the attempt */
            nak(ops, command, familiar_wifiline_stage_reason(result));
        }
        else {
            ack(ops, command, -1);
        }
        break;
    }
    case FAMILIAR_WIFIOP_COMMIT: {
        familiar_wifinet_t net;
        unsigned pos = 0;
        const familiar_wifistage_result_t result = familiar_wifistage_commit(stage, command->crc, &net, &pos);
        if (result != FAMILIAR_WIFISTAGE_OK) {
            nak(ops, command, familiar_wifiline_stage_reason(result));
            break;
        }
        load_or_empty(ops, &rec);
        const familiar_wifirec_edit_t edit = familiar_wifirec_upsert(&rec, &net, (int)pos);
        if (edit == FAMILIAR_WIFIREC_EDIT_FULL) {
            nak(ops, command, "full");
        }
        else if (edit != FAMILIAR_WIFIREC_EDIT_OK) {
            nak(ops, command, "bad_value");
        }
        else if (ops->save == NULL || !ops->save(ops->context, &rec)) {
            nak(ops, command, "store_failed");
        }
        else {
            ack(ops, command, (int)rec.count);
            effect = FAMILIAR_WIFIEFFECT_CHANGED;
        }
        familiar_wipe(&net, sizeof(net));
        familiar_wipe(&rec, sizeof(rec));
        break;
    }
    case FAMILIAR_WIFIOP_LIST:
        load_or_empty(ops, &rec);
        for (unsigned i = 0; i < rec.count; ++i) {
            if (familiar_wifiline_format_net(line, sizeof(line), ops->prefix, command->seq, i, &rec.net[i]) > 0U) {
                ops->emit(ops->context, line);
            }
        }
        ack(ops, command, (int)rec.count);
        familiar_wipe(&rec, sizeof(rec));
        break;
    case FAMILIAR_WIFIOP_FORGET:
        familiar_wifistage_clear(stage);
        if (command->all) {
            if (ops->forget_all != NULL && ops->forget_all(ops->context)) {
                ack(ops, command, -1);
                effect = FAMILIAR_WIFIEFFECT_CHANGED;
            }
            else {
                nak(ops, command, "store_failed");
            }
            break;
        }
        load_or_empty(ops, &rec);
        if (familiar_wifirec_forget(&rec, command->index) != FAMILIAR_WIFIREC_EDIT_OK) {
            nak(ops, command, "no_such");
        }
        else if (ops->save == NULL || !ops->save(ops->context, &rec)) {
            nak(ops, command, "store_failed");
        }
        else {
            ack(ops, command, (int)rec.count);
            effect = FAMILIAR_WIFIEFFECT_CHANGED;
        }
        familiar_wipe(&rec, sizeof(rec));
        break;
    case FAMILIAR_WIFIOP_PRIORITY:
        load_or_empty(ops, &rec);
        if (familiar_wifirec_move(&rec, command->index, command->pos) != FAMILIAR_WIFIREC_EDIT_OK) {
            nak(ops, command, "no_such");
        }
        else if (ops->save == NULL || !ops->save(ops->context, &rec)) {
            nak(ops, command, "store_failed");
        }
        else {
            ack(ops, command, (int)rec.count);
            effect = FAMILIAR_WIFIEFFECT_CHANGED;
        }
        familiar_wipe(&rec, sizeof(rec));
        break;
    case FAMILIAR_WIFIOP_STATUS: {
        load_or_empty(ops, &rec);
        const bool joined = env != NULL && env->joined_index >= 0 && (unsigned)env->joined_index < rec.count;
        int at = snprintf(line, sizeof(line), "%sWIFISTAT seq=%u j=%u n=%u ssid=", ops->prefix, (unsigned)command->seq, joined ? 1U : 0U, (unsigned)rec.count);
        if (at > 0 && (size_t)at + 2U * FAMILIAR_WIFIREC_SSID_MAX + 40U < sizeof(line)) {
            if (joined) {
                const familiar_wifinet_t *net = &rec.net[env->joined_index];
                static const char digits[] = "0123456789abcdef";
                for (unsigned i = 0; i < net->ssid_len; ++i) {
                    line[at++] = digits[net->ssid[i] >> 4];
                    line[at++] = digits[net->ssid[i] & 0x0FU];
                }
            }
            else {
                line[at++] = '-';
            }
            line[at] = '\0';
            char rssi[16] = "-";
            if (joined && env->has_rssi) {
                snprintf(rssi, sizeof(rssi), "%d", env->rssi);
            }
            const char *reason = env != NULL && env->reason != NULL && env->reason[0] != '\0' ? env->reason : "-";
            const char *source = env != NULL && env->source == 2 ? "v2" : (env != NULL && env->source == 1 ? "v1" : "none");
            snprintf(line + at, sizeof(line) - (size_t)at, " rssi=%s ip=%u r=%s src=%s", rssi, joined && env->ip ? 1U : 0U, reason, source);
            ops->emit(ops->context, line);
        }
        familiar_wipe(&rec, sizeof(rec));
        break;
    }
    case FAMILIAR_WIFIOP_SCAN:
        effect = FAMILIAR_WIFIEFFECT_SCAN;
        break;
    case FAMILIAR_WIFIOP_NONE:
        break;
    }
    return effect;
}
