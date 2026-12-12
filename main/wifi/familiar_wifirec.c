#include "familiar_wifirec.h"

#include <string.h>

#include "familiar_wipe.h"

#define HEADER 8U
#define SLOT 132U                                   /* ssid_len 1 + ssid 32 + secret_len 1 + secret 96 + pos 1 + flags 1 */
#define LINK_AT (HEADER + FAMILIAR_WIFIREC_MAX_NETWORKS * SLOT)           /* 536 */
#define LINK_BYTES (1U + FAMILIAR_WIFIREC_HOST_MAX + 2U + FAMILIAR_WLINK_KEY_BYTES)    /* 99 */
#define CRC_AT (LINK_AT + LINK_BYTES)                                     /* 635 */
_Static_assert(CRC_AT + 4U == FAMILIAR_WIFIREC_BYTES, "the record is 639 bytes");
_Static_assert(FAMILIAR_WIFIREC_SLOT_BASE + FAMILIAR_WIFIREC_SLOTS * FAMILIAR_WIFIREC_SLOT_STRIDE <= FAMILIAR_FLASH_SECTOR, "the slots fit one sector");
_Static_assert(FAMILIAR_WIFIREC_BYTES <= FAMILIAR_WIFIREC_SLOT_STRIDE, "a record fits its slot");

uint32_t familiar_wifirec_crc32(const uint8_t *data, size_t length)
{
    static const uint32_t nibble[16] = {0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU, 0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
                                        0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU, 0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU};
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        crc = (crc >> 4) ^ nibble[crc & 0x0FU];
        crc = (crc >> 4) ^ nibble[crc & 0x0FU];
    }
    return ~crc;
}

uint16_t familiar_wifirec_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000U) != 0U ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static bool printable(const char *text, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if ((unsigned char)text[i] < 0x20U || (unsigned char)text[i] > 0x7EU) {
            return false;
        }
    }
    return true;
}

bool familiar_wifinet_valid(const familiar_wifinet_t *net)
{
    if (net->ssid_len < 1U || net->ssid_len > FAMILIAR_WIFIREC_SSID_MAX || (net->flags & ~(FAMILIAR_WIFIREC_FLAG_HIDDEN | FAMILIAR_WIFIREC_FLAG_OPEN)) != 0U) {
        return false;
    }
    for (size_t i = net->ssid_len; i < FAMILIAR_WIFIREC_SSID_MAX; ++i) {
        if (net->ssid[i] != 0U) {
            return false;
        }
    }
    const size_t length = strnlen(net->pass, sizeof(net->pass));
    if (length >= sizeof(net->pass)) {
        return false;
    }
    if ((net->flags & FAMILIAR_WIFIREC_FLAG_OPEN) != 0U) {
        return length == 0U;
    }
    return length >= FAMILIAR_WIFIREC_PASS_MIN && length <= FAMILIAR_WIFIREC_PASS_MAX && printable(net->pass, length);
}

static bool link_valid(const familiar_wifirec_t *rec)
{
    const size_t host = strnlen(rec->host, sizeof(rec->host));
    if (host >= sizeof(rec->host)) {
        return false;
    }
    for (size_t i = 0; i < host; ++i) {
        if ((unsigned char)rec->host[i] <= 0x20U || (unsigned char)rec->host[i] > 0x7EU) {
            return false;
        }
    }
    if (host == 0U) {
        if (rec->port != 0U) {
            return false;
        }
        for (size_t i = 0; i < FAMILIAR_WLINK_KEY_BYTES; ++i) {
            if (rec->key[i] != 0U) {
                return false;
            }
        }
        return true;
    }
    return rec->port >= FAMILIAR_WLINK_PORT_MIN;
}

bool familiar_wifirec_valid(const familiar_wifirec_t *rec)
{
    if (rec->count > FAMILIAR_WIFIREC_MAX_NETWORKS) {
        return false;
    }
    for (unsigned i = 0; i < rec->count; ++i) {
        if (!familiar_wifinet_valid(&rec->net[i])) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (rec->net[i].ssid_len == rec->net[j].ssid_len && memcmp(rec->net[i].ssid, rec->net[j].ssid, rec->net[i].ssid_len) == 0) {
                return false;                                           /* one entry per SSID */
            }
        }
    }
    return link_valid(rec);
}

size_t familiar_wifirec_encode(const familiar_wifirec_t *rec, uint8_t *out, size_t capacity)
{
    if (out == NULL || capacity < FAMILIAR_WIFIREC_BYTES || !familiar_wifirec_valid(rec)) {
        return 0U;
    }
    memset(out, 0, FAMILIAR_WIFIREC_BYTES);
    out[0] = 'W';
    out[1] = 'L';
    out[2] = 2U;
    out[3] = 0U;
    out[4] = rec->count;
    for (unsigned i = 0; i < rec->count; ++i) {
        uint8_t *slot = out + HEADER + i * SLOT;
        const familiar_wifinet_t *net = &rec->net[i];
        const size_t secret = strlen(net->pass);
        slot[0] = net->ssid_len;
        memcpy(slot + 1, net->ssid, net->ssid_len);
        slot[33] = (uint8_t)secret;
        memcpy(slot + 34, net->pass, secret);
        slot[130] = (uint8_t)i;
        slot[131] = net->flags;
    }
    const size_t host = strlen(rec->host);
    out[LINK_AT] = (uint8_t)host;
    memcpy(out + LINK_AT + 1, rec->host, host);
    out[LINK_AT + 65] = (uint8_t)(rec->port >> 8);
    out[LINK_AT + 66] = (uint8_t)rec->port;
    memcpy(out + LINK_AT + 67, rec->key, FAMILIAR_WLINK_KEY_BYTES);
    const uint32_t crc = familiar_wifirec_crc32(out, CRC_AT);
    out[CRC_AT] = (uint8_t)crc;
    out[CRC_AT + 1] = (uint8_t)(crc >> 8);
    out[CRC_AT + 2] = (uint8_t)(crc >> 16);
    out[CRC_AT + 3] = (uint8_t)(crc >> 24);
    return FAMILIAR_WIFIREC_BYTES;
}

static bool all_zero(const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (data[i] != 0U) {
            return false;
        }
    }
    return true;
}

familiar_wifirec_status_t familiar_wifirec_decode(const uint8_t *blob, size_t length, familiar_wifirec_t *out)
{
    memset(out, 0, sizeof(*out));
    if (blob == NULL || length == 0U) {
        return FAMILIAR_WIFIREC_ABSENT;
    }
    if (length != FAMILIAR_WIFIREC_BYTES) {
        return FAMILIAR_WIFIREC_BAD_SIZE;
    }
    if (blob[0] != 'W' || blob[1] != 'L') {
        return FAMILIAR_WIFIREC_BAD_MAGIC;
    }
    if (blob[2] != 2U) {
        return FAMILIAR_WIFIREC_BAD_VERSION;
    }
    const uint32_t stored = (uint32_t)blob[CRC_AT] | ((uint32_t)blob[CRC_AT + 1] << 8) | ((uint32_t)blob[CRC_AT + 2] << 16) | ((uint32_t)blob[CRC_AT + 3] << 24);
    if (stored != familiar_wifirec_crc32(blob, CRC_AT)) {
        return FAMILIAR_WIFIREC_BAD_CRC;
    }
    if (blob[3] != 0U) {
        return FAMILIAR_WIFIREC_ENCRYPTED;
    }
    familiar_wifirec_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.count = blob[4];
    bool good = rec.count <= FAMILIAR_WIFIREC_MAX_NETWORKS && all_zero(blob + 5, 3U);
    for (unsigned i = 0; good && i < FAMILIAR_WIFIREC_MAX_NETWORKS; ++i) {
        const uint8_t *slot = blob + HEADER + i * SLOT;
        if (i >= rec.count) {
            good = all_zero(slot, SLOT);                                /* an unused slot is all zero */
            continue;
        }
        familiar_wifinet_t *net = &rec.net[i];
        net->ssid_len = slot[0];
        const size_t secret = slot[33];
        if (net->ssid_len < 1U || net->ssid_len > FAMILIAR_WIFIREC_SSID_MAX || secret > FAMILIAR_WIFIREC_PASS_MAX || slot[130] != i ||
            !all_zero(slot + 1 + net->ssid_len, FAMILIAR_WIFIREC_SSID_MAX - net->ssid_len) || !all_zero(slot + 34 + secret, FAMILIAR_WIFIREC_SECRET_FIELD - secret)) {
            good = false;
            break;
        }
        memcpy(net->ssid, slot + 1, net->ssid_len);
        memcpy(net->pass, slot + 34, secret);
        net->flags = slot[131];
    }
    if (good) {
        const size_t host = blob[LINK_AT];
        good = host <= FAMILIAR_WIFIREC_HOST_MAX && all_zero(blob + LINK_AT + 1 + host, FAMILIAR_WIFIREC_HOST_MAX - host);
        if (good) {
            memcpy(rec.host, blob + LINK_AT + 1, host);
            rec.port = (uint16_t)(((uint16_t)blob[LINK_AT + 65] << 8) | blob[LINK_AT + 66]);
            memcpy(rec.key, blob + LINK_AT + 67, FAMILIAR_WLINK_KEY_BYTES);
        }
    }
    if (!good || !familiar_wifirec_valid(&rec)) {
        familiar_wipe(&rec, sizeof(rec));
        return FAMILIAR_WIFIREC_BAD_VALUE;
    }
    *out = rec;
    familiar_wipe(&rec, sizeof(rec));
    return FAMILIAR_WIFIREC_OK;
}

const char *familiar_wifirec_status_name(familiar_wifirec_status_t status)
{
    switch (status) {
    case FAMILIAR_WIFIREC_OK: return "ok";
    case FAMILIAR_WIFIREC_ABSENT: return "absent";
    case FAMILIAR_WIFIREC_BAD_SIZE: return "bad_size";
    case FAMILIAR_WIFIREC_BAD_MAGIC: return "bad_magic";
    case FAMILIAR_WIFIREC_BAD_VERSION: return "bad_version";
    case FAMILIAR_WIFIREC_BAD_CRC: return "bad_crc";
    case FAMILIAR_WIFIREC_BAD_VALUE: return "bad_value";
    case FAMILIAR_WIFIREC_ENCRYPTED: return "encrypted";
    }
    return "?";
}

void familiar_wifirec_from_v1(const familiar_wlink_config_t *v1, familiar_wifirec_t *out)
{
    memset(out, 0, sizeof(*out));
    out->count = 1U;
    out->net[0].ssid_len = v1->ssid_len;
    memcpy(out->net[0].ssid, v1->ssid, v1->ssid_len);
    memcpy(out->net[0].pass, v1->pass, sizeof(v1->pass) < sizeof(out->net[0].pass) ? sizeof(v1->pass) : sizeof(out->net[0].pass));
    out->net[0].pass[FAMILIAR_WIFIREC_PASS_MAX] = '\0';
    memcpy(out->host, v1->host, sizeof(v1->host));
    out->host[FAMILIAR_WIFIREC_HOST_MAX] = '\0';
    out->port = v1->port;
    memcpy(out->key, v1->key, FAMILIAR_WLINK_KEY_BYTES);
}

bool familiar_wifirec_config_for(const familiar_wifirec_t *rec, unsigned index, familiar_wlink_config_t *out)
{
    memset(out, 0, sizeof(*out));
    if (index >= rec->count) {
        return false;
    }
    out->ssid_len = rec->net[index].ssid_len;
    memcpy(out->ssid, rec->net[index].ssid, out->ssid_len);
    memcpy(out->pass, rec->net[index].pass, strnlen(rec->net[index].pass, FAMILIAR_WIFIREC_PASS_MAX));
    memcpy(out->host, rec->host, strnlen(rec->host, FAMILIAR_WLINK_HOST_MAX));
    out->port = rec->port;
    memcpy(out->key, rec->key, FAMILIAR_WLINK_KEY_BYTES);
    return true;
}

/* ---------------------------------------------------------------------------------------- editing */

static int find_ssid(const familiar_wifirec_t *rec, const familiar_wifinet_t *net)
{
    for (unsigned i = 0; i < rec->count; ++i) {
        if (rec->net[i].ssid_len == net->ssid_len && memcmp(rec->net[i].ssid, net->ssid, net->ssid_len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void move_entry(familiar_wifirec_t *rec, unsigned from, unsigned to)
{
    familiar_wifinet_t held = rec->net[from];
    if (from < to) {
        for (unsigned i = from; i < to; ++i) {
            rec->net[i] = rec->net[i + 1U];
        }
    }
    else {
        for (unsigned i = from; i > to; --i) {
            rec->net[i] = rec->net[i - 1U];
        }
    }
    rec->net[to] = held;
    familiar_wipe(&held, sizeof(held));
}

familiar_wifirec_edit_t familiar_wifirec_upsert(familiar_wifirec_t *rec, const familiar_wifinet_t *net, int pos)
{
    if (!familiar_wifinet_valid(net)) {
        return FAMILIAR_WIFIREC_EDIT_BAD_VALUE;
    }
    const int existing = find_ssid(rec, net);
    if (existing >= 0) {
        rec->net[existing] = *net;
        if (pos >= 0) {
            move_entry(rec, (unsigned)existing, (unsigned)pos < rec->count ? (unsigned)pos : rec->count - 1U);
        }
        return FAMILIAR_WIFIREC_EDIT_OK;
    }
    if (rec->count >= FAMILIAR_WIFIREC_MAX_NETWORKS) {
        return FAMILIAR_WIFIREC_EDIT_FULL;
    }
    rec->net[rec->count] = *net;
    rec->count++;
    if (pos >= 0 && (unsigned)pos < (unsigned)rec->count - 1U) {
        move_entry(rec, (unsigned)rec->count - 1U, (unsigned)pos);
    }
    return FAMILIAR_WIFIREC_EDIT_OK;
}

familiar_wifirec_edit_t familiar_wifirec_forget(familiar_wifirec_t *rec, unsigned index)
{
    if (index >= rec->count) {
        return FAMILIAR_WIFIREC_EDIT_NO_SUCH;
    }
    for (unsigned i = index; i + 1U < rec->count; ++i) {
        rec->net[i] = rec->net[i + 1U];
    }
    familiar_wipe(&rec->net[rec->count - 1U], sizeof(rec->net[0]));
    rec->count--;
    return FAMILIAR_WIFIREC_EDIT_OK;
}

familiar_wifirec_edit_t familiar_wifirec_move(familiar_wifirec_t *rec, unsigned index, unsigned pos)
{
    if (index >= rec->count || pos >= rec->count) {
        return FAMILIAR_WIFIREC_EDIT_NO_SUCH;
    }
    move_entry(rec, index, pos);
    return FAMILIAR_WIFIREC_EDIT_OK;
}

/* ---------------------------------------------------------------------------------------- staging */

void familiar_wifistage_clear(familiar_wifistage_t *stage)
{
    familiar_wipe(stage, sizeof(*stage));
}

void familiar_wifistage_begin(familiar_wifistage_t *stage)
{
    familiar_wifistage_clear(stage);
    stage->begun = true;
}

bool familiar_wifistage_expired(const familiar_wifistage_t *stage, uint64_t last_ms, uint64_t now_ms)
{
    return stage->begun && now_ms >= last_ms && now_ms - last_ms >= FAMILIAR_WIFISTAGE_IDLE_MS;
}

static int hex_value(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1);
}

static familiar_wifistage_result_t refuse(familiar_wifistage_t *stage, familiar_wifistage_result_t why)
{
    familiar_wifistage_clear(stage);                              /* a refused step wipes everything staged */
    return why;
}

familiar_wifistage_result_t familiar_wifistage_put(familiar_wifistage_t *stage, char field, unsigned offset, const char *hex, size_t hex_length)
{
    if (!stage->begun) {
        return FAMILIAR_WIFISTAGE_NOT_STARTED;
    }
    if (field != 's' && field != 'p') {
        return refuse(stage, FAMILIAR_WIFISTAGE_BAD_FIELD);
    }
    if (hex == NULL || hex_length == 0U || hex_length % 2U != 0U || hex_length / 2U > FAMILIAR_WLINK_CHUNK_MAX) {
        return refuse(stage, FAMILIAR_WIFISTAGE_BAD_HEX);
    }
    uint8_t *got = field == 's' ? &stage->ssid_got : &stage->pass_got;
    const size_t limit = field == 's' ? FAMILIAR_WIFIREC_SSID_MAX : FAMILIAR_WIFIREC_PASS_MAX;
    const size_t n = hex_length / 2U;
    if (offset != *got) {
        return refuse(stage, FAMILIAR_WIFISTAGE_BAD_OFFSET);
    }
    if (*got + n > limit) {
        return refuse(stage, FAMILIAR_WIFISTAGE_TOO_LONG);
    }
    for (size_t i = 0; i < n; ++i) {
        const int hi = hex_value(hex[2U * i]);
        const int lo = hex_value(hex[2U * i + 1U]);
        if (hi < 0 || lo < 0) {
            return refuse(stage, FAMILIAR_WIFISTAGE_BAD_HEX);
        }
        const uint8_t byte = (uint8_t)((hi << 4) | lo);
        if (field == 's') {
            stage->net.ssid[*got + i] = byte;
        }
        else {
            stage->net.pass[*got + i] = (char)byte;
        }
    }
    *got = (uint8_t)(*got + n);
    return FAMILIAR_WIFISTAGE_OK;
}

familiar_wifistage_result_t familiar_wifistage_meta(familiar_wifistage_t *stage, unsigned pos, unsigned flags)
{
    if (!stage->begun) {
        return FAMILIAR_WIFISTAGE_NOT_STARTED;
    }
    if (pos >= FAMILIAR_WIFIREC_MAX_NETWORKS || flags > (FAMILIAR_WIFIREC_FLAG_HIDDEN | FAMILIAR_WIFIREC_FLAG_OPEN)) {
        return refuse(stage, FAMILIAR_WIFISTAGE_BAD_VALUE);
    }
    stage->pos = (uint8_t)pos;
    stage->net.flags = (uint8_t)flags;
    stage->has_meta = true;
    return FAMILIAR_WIFISTAGE_OK;
}

uint16_t familiar_wifistage_crc(const familiar_wifinet_t *net, unsigned pos)
{
    uint8_t buffer[1U + FAMILIAR_WIFIREC_SSID_MAX + 1U + FAMILIAR_WIFIREC_PASS_MAX + 2U];
    size_t at = 0;
    const size_t pass = strnlen(net->pass, FAMILIAR_WIFIREC_PASS_MAX);
    buffer[at++] = net->ssid_len;
    memcpy(buffer + at, net->ssid, net->ssid_len);
    at += net->ssid_len;
    buffer[at++] = (uint8_t)pass;
    memcpy(buffer + at, net->pass, pass);
    at += pass;
    buffer[at++] = (uint8_t)pos;
    buffer[at++] = net->flags;
    const uint16_t crc = familiar_wifirec_crc16(buffer, at);
    familiar_wipe(buffer, sizeof(buffer));
    return crc;
}

familiar_wifistage_result_t familiar_wifistage_commit(familiar_wifistage_t *stage, unsigned crc, familiar_wifinet_t *net, unsigned *pos)
{
    if (!stage->begun) {
        return FAMILIAR_WIFISTAGE_NOT_STARTED;
    }
    familiar_wifistage_t copy = *stage;
    copy.net.ssid_len = copy.ssid_got;
    const bool open = (copy.net.flags & FAMILIAR_WIFIREC_FLAG_OPEN) != 0U;
    familiar_wifistage_result_t result = FAMILIAR_WIFISTAGE_OK;
    if (copy.ssid_got == 0U || !copy.has_meta || (!open && copy.pass_got == 0U) || (open && copy.pass_got != 0U)) {
        result = FAMILIAR_WIFISTAGE_INCOMPLETE;
    }
    else if (strnlen(copy.net.pass, sizeof(copy.net.pass)) != copy.pass_got) {
        result = FAMILIAR_WIFISTAGE_BAD_VALUE;                       /* a zero byte inside the password: the checksum (which stops at it) could match a truncated one */
    }
    else if (crc > 0xFFFFU || crc != familiar_wifistage_crc(&copy.net, copy.pos)) {
        result = FAMILIAR_WIFISTAGE_BAD_CRC;
    }
    else if (!familiar_wifinet_valid(&copy.net)) {
        result = FAMILIAR_WIFISTAGE_BAD_VALUE;
    }
    if (result == FAMILIAR_WIFISTAGE_OK && net != NULL && pos != NULL) {
        *net = copy.net;
        *pos = copy.pos;
    }
    familiar_wipe(&copy, sizeof(copy));
    familiar_wifistage_clear(stage);                              /* the stage never lingers, whatever the verdict */
    return result;
}

/* ---------------------------------------------------------------------------------------- the sector */

/* ---------------------------------------------------------------------------------------- the voice block */

static bool all_bytes(const uint8_t *data, size_t length, uint8_t value)
{
    for (size_t i = 0; i < length; ++i) {
        if (data[i] != value) {
            return false;
        }
    }
    return true;
}

size_t familiar_voicerec_encode(const familiar_voicerec_t *voice, uint8_t *out, size_t capacity)
{
    if (voice == NULL || out == NULL || capacity < FAMILIAR_VOICEREC_BYTES || !voice->paired || all_bytes(voice->mac_pub, FAMILIAR_VOICEREC_KEY, 0U) ||
        all_bytes(voice->psk, FAMILIAR_VOICEREC_KEY, 0U) || all_bytes(voice->board_priv, FAMILIAR_VOICEREC_KEY, 0U)) {
        return 0U;
    }
    memset(out, 0, FAMILIAR_VOICEREC_BYTES);
    out[0] = 'V';
    out[1] = 'B';
    out[2] = 1U;
    out[3] = voice->allowed ? 1U : 0U;
    memcpy(out + 4, voice->mac_pub, FAMILIAR_VOICEREC_KEY);
    memcpy(out + 36, voice->psk, FAMILIAR_VOICEREC_KEY);
    memcpy(out + 68, voice->board_priv, FAMILIAR_VOICEREC_KEY);
    const uint32_t crc = familiar_wifirec_crc32(out, 100U);
    out[100] = (uint8_t)crc;
    out[101] = (uint8_t)(crc >> 8);
    out[102] = (uint8_t)(crc >> 16);
    out[103] = (uint8_t)(crc >> 24);
    return FAMILIAR_VOICEREC_BYTES;
}

familiar_voicerec_status_t familiar_voicerec_decode(const uint8_t *buffer, size_t length, size_t offset, familiar_voicerec_t *out)
{
    memset(out, 0, sizeof(*out));
    if (buffer == NULL || offset > length || length - offset < FAMILIAR_VOICEREC_BYTES) {
        return FAMILIAR_VOICEREC_TRUNCATED;
    }
    const uint8_t *block = buffer + offset;
    if (all_bytes(block, FAMILIAR_VOICEREC_BYTES, 0x00U) || all_bytes(block, FAMILIAR_VOICEREC_BYTES, 0xFFU)) {
        return FAMILIAR_VOICEREC_ABSENT;
    }
    if (block[0] != 'V' || block[1] != 'B') {
        return FAMILIAR_VOICEREC_BAD_MAGIC;
    }
    if (block[2] != 1U) {
        return FAMILIAR_VOICEREC_BAD_VERSION;
    }
    const uint32_t stored = (uint32_t)block[100] | ((uint32_t)block[101] << 8) | ((uint32_t)block[102] << 16) | ((uint32_t)block[103] << 24);
    if (stored != familiar_wifirec_crc32(block, 100U)) {
        return FAMILIAR_VOICEREC_BAD_CRC;
    }
    if ((block[3] & 0xFEU) != 0U) {
        return FAMILIAR_VOICEREC_BAD_FLAGS;
    }
    if (all_bytes(block + 4, FAMILIAR_VOICEREC_KEY, 0U) || all_bytes(block + 36, FAMILIAR_VOICEREC_KEY, 0U) || all_bytes(block + 68, FAMILIAR_VOICEREC_KEY, 0U)) {
        return FAMILIAR_VOICEREC_BAD_KEY;
    }
    out->paired = true;
    out->allowed = (block[3] & 1U) != 0U;
    memcpy(out->mac_pub, block + 4, FAMILIAR_VOICEREC_KEY);
    memcpy(out->psk, block + 36, FAMILIAR_VOICEREC_KEY);
    memcpy(out->board_priv, block + 68, FAMILIAR_VOICEREC_KEY);
    return FAMILIAR_VOICEREC_OK;
}

const char *familiar_voicerec_status_name(familiar_voicerec_status_t status)
{
    switch (status) {
    case FAMILIAR_VOICEREC_OK: return "ok";
    case FAMILIAR_VOICEREC_ABSENT: return "absent";
    case FAMILIAR_VOICEREC_TRUNCATED: return "truncated";
    case FAMILIAR_VOICEREC_BAD_MAGIC: return "bad_magic";
    case FAMILIAR_VOICEREC_BAD_VERSION: return "bad_version";
    case FAMILIAR_VOICEREC_BAD_CRC: return "bad_crc";
    case FAMILIAR_VOICEREC_BAD_FLAGS: return "bad_flags";
    case FAMILIAR_VOICEREC_BAD_KEY: return "bad_key";
    }
    return "unknown";
}

static size_t slot_offset(unsigned k)
{
    return FAMILIAR_WIFIREC_SLOT_BASE + (size_t)k * FAMILIAR_WIFIREC_SLOT_STRIDE;
}

static bool region_ok(const familiar_flash_region_t *region)
{
    return region != NULL && region->read != NULL && region->erase != NULL && region->write != NULL && region->size >= FAMILIAR_FLASH_SECTOR &&
           region->size % FAMILIAR_FLASH_SECTOR == 0U;
}

static bool slot_blank(const familiar_flash_region_t *region, unsigned k)
{
    uint8_t chunk[256];
    for (size_t at = 0; at < FAMILIAR_WIFIREC_SLOT_STRIDE; at += sizeof(chunk)) {
        const size_t n = FAMILIAR_WIFIREC_SLOT_STRIDE - at < sizeof(chunk) ? FAMILIAR_WIFIREC_SLOT_STRIDE - at : sizeof(chunk);
        if (!region->read(region->context, slot_offset(k) + at, chunk, n)) {
            return false;
        }
        for (size_t i = 0; i < n; ++i) {
            if (chunk[i] != 0xFFU) {
                return false;
            }
        }
    }
    return true;
}

bool familiar_wifistore_load(const familiar_flash_region_t *region, familiar_wifirec_t *out, familiar_wifisrc_t *source)
{
    memset(out, 0, sizeof(*out));
    if (source != NULL) {
        *source = FAMILIAR_WIFISRC_NONE;
    }
    if (!region_ok(region)) {
        return false;
    }
    uint8_t blob[FAMILIAR_WIFIREC_BYTES];
    for (unsigned k = FAMILIAR_WIFIREC_SLOTS; k-- > 0U;) {
        if (region->read(region->context, slot_offset(k), blob, sizeof(blob)) && familiar_wifirec_decode(blob, sizeof(blob), out) == FAMILIAR_WIFIREC_OK) {
            uint8_t vb[FAMILIAR_VOICEREC_BYTES];
            if (!region->read(region->context, slot_offset(k) + FAMILIAR_VOICEREC_OFFSET, vb, sizeof(vb)) || familiar_voicerec_decode(vb, sizeof(vb), 0U, &out->voice) != FAMILIAR_VOICEREC_OK) {
                memset(&out->voice, 0, sizeof(out->voice));                   /* a bad or absent block is "unpaired"; the networks are still good */
            }
            familiar_wipe(vb, sizeof(vb));
            familiar_wipe(blob, sizeof(blob));
            if (source != NULL) {
                *source = FAMILIAR_WIFISRC_V2;
            }
            return true;
        }
    }
    familiar_wlink_config_t v1;
    if (region->read(region->context, 0U, blob, FAMILIAR_WLINK_BLOB_BYTES) && familiar_wlink_decode(blob, FAMILIAR_WLINK_BLOB_BYTES, &v1) == FAMILIAR_WLINK_OK) {
        familiar_wifirec_from_v1(&v1, out);
        familiar_wipe(&v1, sizeof(v1));
        familiar_wipe(blob, sizeof(blob));
        if (source != NULL) {
            *source = FAMILIAR_WIFISRC_V1;
        }
        return true;
    }
    familiar_wipe(blob, sizeof(blob));
    memset(out, 0, sizeof(*out));
    return false;
}

static bool scrub(const familiar_flash_region_t *region, size_t offset, size_t length)
{
    static const uint8_t zeros[64];
    for (size_t at = 0; at < length; at += sizeof(zeros)) {
        const size_t n = length - at < sizeof(zeros) ? length - at : sizeof(zeros);
        if (!region->write(region->context, offset + at, zeros, n)) {
            return false;
        }
    }
    return true;
}

bool familiar_wifistore_save(const familiar_flash_region_t *region, const familiar_wifirec_t *rec)
{
    uint8_t blob[FAMILIAR_WIFIREC_BYTES];
    uint8_t back[FAMILIAR_WIFIREC_BYTES];
    if (!region_ok(region) || familiar_wifirec_encode(rec, blob, sizeof(blob)) != FAMILIAR_WIFIREC_BYTES) {
        familiar_wipe(blob, sizeof(blob));
        return false;
    }
    int free_slot = -1;
    for (unsigned k = 0; k < FAMILIAR_WIFIREC_SLOTS; ++k) {
        if (slot_blank(region, k)) {
            free_slot = (int)k;
            break;
        }
    }
    uint8_t vb[FAMILIAR_VOICEREC_BYTES];
    uint8_t vb_back[FAMILIAR_VOICEREC_BYTES];
    const bool has_voice = rec->voice.paired;
    if (has_voice && familiar_voicerec_encode(&rec->voice, vb, sizeof(vb)) != FAMILIAR_VOICEREC_BYTES) {
        familiar_wipe(blob, sizeof(blob));
        familiar_wipe(vb, sizeof(vb));
        return false;                                                        /* a "paired" record whose keys are not valid is refused whole */
    }
    bool ok = false;
    bool erased_first = false;
    if (free_slot < 0) {                                                   /* the log is full: the one moment a power cut costs the record (the Mac's Keychain restores it) */
        erased_first = true;
        if (!region->erase(region->context, 0U, FAMILIAR_FLASH_SECTOR)) {
            familiar_wipe(blob, sizeof(blob));
            return false;
        }
        free_slot = 0;
    }
    /* The voice block goes in FIRST and the 639-byte record LAST: the record is what makes a slot valid, so a power cut in between leaves a slot nobody reads and the previous slot (with its own block)
     * still the newest, never a valid record whose keys are half written. */
    ok = true;
    if (has_voice) {
        ok = region->write(region->context, slot_offset((unsigned)free_slot) + FAMILIAR_VOICEREC_OFFSET, vb, sizeof(vb)) &&
             region->read(region->context, slot_offset((unsigned)free_slot) + FAMILIAR_VOICEREC_OFFSET, vb_back, sizeof(vb_back)) && memcmp(vb_back, vb, sizeof(vb)) == 0;
    }
    ok = ok && region->write(region->context, slot_offset((unsigned)free_slot), blob, sizeof(blob)) && region->read(region->context, slot_offset((unsigned)free_slot), back, sizeof(back)) &&
         memcmp(back, blob, sizeof(blob)) == 0;
    if (ok) {
        for (unsigned k = 0; k < (unsigned)free_slot; ++k) {                 /* everything older: overwritten with zeros (no erase), so a removed network's secret (or key) does not linger */
            (void)scrub(region, slot_offset(k), FAMILIAR_VOICEREC_SLOT_USED);
        }
        (void)scrub(region, 0U, FAMILIAR_WLINK_BLOB_BYTES);                  /* and the legacy v1 record */
    }
    else if (erased_first) {
        (void)region->erase(region->context, 0U, FAMILIAR_FLASH_SECTOR);
    }
    familiar_wipe(blob, sizeof(blob));
    familiar_wipe(back, sizeof(back));
    familiar_wipe(vb, sizeof(vb));
    familiar_wipe(vb_back, sizeof(vb_back));
    return ok;
}

bool familiar_wifistore_forget_all(const familiar_flash_region_t *region)
{
    if (!region_ok(region)) {
        return false;
    }
    uint8_t chunk[256];
    for (unsigned attempt = 0; attempt < 2U; ++attempt) {
        if (!region->erase(region->context, 0U, region->size)) {
            continue;
        }
        bool blank = true;
        for (size_t at = 0; blank && at < region->size; at += sizeof(chunk)) {
            blank = region->read(region->context, at, chunk, sizeof(chunk));
            for (size_t i = 0; blank && i < sizeof(chunk); ++i) {
                blank = chunk[i] == 0xFFU;
            }
        }
        if (blank) {
            return true;
        }
    }
    return false;
}
