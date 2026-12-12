#include "familiar_prefs.h"

#include <string.h>

enum {
    FLAG_SFX = 1U << 0,
    FLAG_MUSIC = 1U << 1,
    FLAG_MUTED = 1U << 2,
    FLAG_SHUFFLE = 1U << 3,
    FLAG_SLEEP_QUIETS = 1U << 4,
    /* Little World 9.0: stored INVERTED, so that a blob written before them (both bits clear) means "on", which is what they default to. A firmware that does not know these
     * bits (2.15.0 and earlier) ignores them and, when it next saves, writes them clear: the two switches simply come back on. */
    FLAG_NO_ROMAJI = 1U << 5,
    FLAG_NO_BUBBLES = 1U << 6,
    FLAG_NO_WIFI = 1U << 7,                  /* inverted like the two above: a blob written before this setting existed means "on" */
    FLAG_KNOWN = FLAG_SFX | FLAG_MUSIC | FLAG_MUTED | FLAG_SHUFFLE | FLAG_SLEEP_QUIETS | FLAG_NO_ROMAJI | FLAG_NO_BUBBLES | FLAG_NO_WIFI,
};

uint16_t familiar_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xFFFFU;   /* CRC-16/CCITT-FALSE */
    for (size_t index = 0; index < length; ++index) {
        crc ^= (uint16_t)((uint16_t)data[index] << 8);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000U) != 0U ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint32_t familiar_fnv1a32(const char *text)
{
    uint32_t hash = 2166136261U;
    if (text == NULL) {
        return 0U;
    }
    for (const unsigned char *cursor = (const unsigned char *)text; *cursor != '\0'; ++cursor) {
        hash ^= *cursor;
        hash *= 16777619U;
    }
    return hash;
}

static uint8_t clamp_u8(uint8_t value, uint8_t low, uint8_t high)
{
    return value < low ? low : (value > high ? high : value);
}

void familiar_prefs_clamp(familiar_prefs_t *prefs)
{
    prefs->master_volume = clamp_u8(prefs->master_volume, 0U, 100U);
    prefs->sfx_volume = clamp_u8(prefs->sfx_volume, 0U, 100U);
    prefs->music_volume = clamp_u8(prefs->music_volume, 0U, 100U);
    prefs->brightness = clamp_u8(prefs->brightness, FAMILIAR_MIN_BRIGHTNESS, FAMILIAR_MAX_BRIGHTNESS);
    if (prefs->screen_timeout >= (uint8_t)FAMILIAR_TIMEOUT_COUNT) {
        prefs->screen_timeout = (uint8_t)FAMILIAR_TIMEOUT_15_MIN;
    }
    if (prefs->animation >= (uint8_t)FAMILIAR_ANIM_COUNT) {
        prefs->animation = (uint8_t)FAMILIAR_ANIM_NORMAL;
    }
}

void familiar_prefs_defaults(familiar_prefs_t *prefs, uint8_t default_brightness)
{
    memset(prefs, 0, sizeof(*prefs));
    prefs->master_volume = FAMILIAR_DEFAULT_MASTER_VOLUME;
    prefs->sfx_volume = FAMILIAR_DEFAULT_SFX_VOLUME;
    prefs->music_volume = FAMILIAR_DEFAULT_MUSIC_VOLUME;
    prefs->brightness = default_brightness;
    prefs->screen_timeout = (uint8_t)FAMILIAR_TIMEOUT_15_MIN;
    prefs->animation = (uint8_t)FAMILIAR_ANIM_NORMAL;
    prefs->sfx_enabled = true;
    prefs->music_enabled = true;
    prefs->all_muted = false;
    prefs->shuffle = true;
    prefs->sleep_quiets_music = true;
    prefs->music_track = 0U;
    prefs->show_romaji = true;
    prefs->word_bubbles = true;
    prefs->wifi_enabled = true;
    familiar_prefs_clamp(prefs);
}

static void put_u32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static uint32_t get_u32(const uint8_t *in)
{
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

size_t familiar_prefs_encode(const familiar_prefs_t *prefs, uint8_t *out, size_t capacity)
{
    if (prefs == NULL || out == NULL || capacity < FAMILIAR_PREFS_BLOB_BYTES) {
        return 0U;
    }
    familiar_prefs_t clean = *prefs;
    familiar_prefs_clamp(&clean);
    out[0] = 'Y';
    out[1] = 'P';
    out[2] = (uint8_t)FAMILIAR_PREFS_VERSION;
    out[3] = (uint8_t)((clean.sfx_enabled ? FLAG_SFX : 0U) | (clean.music_enabled ? FLAG_MUSIC : 0U) |
                       (clean.all_muted ? FLAG_MUTED : 0U) | (clean.shuffle ? FLAG_SHUFFLE : 0U) |
                       (clean.sleep_quiets_music ? FLAG_SLEEP_QUIETS : 0U) | (clean.show_romaji ? 0U : FLAG_NO_ROMAJI) |
                       (clean.word_bubbles ? 0U : FLAG_NO_BUBBLES) | (clean.wifi_enabled ? 0U : FLAG_NO_WIFI));
    out[4] = clean.master_volume;
    out[5] = clean.sfx_volume;
    out[6] = clean.music_volume;
    out[7] = clean.brightness;
    out[8] = clean.screen_timeout;
    out[9] = clean.animation;
    put_u32(out + 10, clean.music_track);
    const uint16_t crc = familiar_crc16(out, 14U);
    out[14] = (uint8_t)crc;
    out[15] = (uint8_t)(crc >> 8);
    return FAMILIAR_PREFS_BLOB_BYTES;
}

familiar_prefs_status_t familiar_prefs_decode(const uint8_t *blob, size_t length,
                                              uint8_t default_brightness, familiar_prefs_t *out)
{
    familiar_prefs_defaults(out, default_brightness);
    if (blob == NULL || length == 0U) {
        return FAMILIAR_PREFS_ABSENT;
    }
    if (length != FAMILIAR_PREFS_BLOB_BYTES) {
        return FAMILIAR_PREFS_BAD_SIZE;
    }
    if (blob[0] != 'Y' || blob[1] != 'P') {
        return FAMILIAR_PREFS_BAD_MAGIC;
    }
    if (blob[2] != (uint8_t)FAMILIAR_PREFS_VERSION) {
        return FAMILIAR_PREFS_BAD_VERSION;
    }
    const uint16_t stored = (uint16_t)(blob[14] | ((uint16_t)blob[15] << 8));
    if (stored != familiar_crc16(blob, 14U)) {
        return FAMILIAR_PREFS_BAD_CRC;
    }
    const uint8_t flags = blob[3];
    out->sfx_enabled = (flags & FLAG_SFX) != 0U;
    out->music_enabled = (flags & FLAG_MUSIC) != 0U;
    out->all_muted = (flags & FLAG_MUTED) != 0U;
    out->shuffle = (flags & FLAG_SHUFFLE) != 0U;
    out->sleep_quiets_music = (flags & FLAG_SLEEP_QUIETS) != 0U;
    out->show_romaji = (flags & FLAG_NO_ROMAJI) == 0U;
    out->word_bubbles = (flags & FLAG_NO_BUBBLES) == 0U;
    out->wifi_enabled = (flags & FLAG_NO_WIFI) == 0U;
    (void)FLAG_KNOWN;
    out->master_volume = blob[4];
    out->sfx_volume = blob[5];
    out->music_volume = blob[6];
    out->brightness = blob[7];
    out->screen_timeout = blob[8];
    out->animation = blob[9];
    out->music_track = get_u32(blob + 10);
    familiar_prefs_clamp(out);
    return FAMILIAR_PREFS_OK;
}

const char *familiar_prefs_status_name(familiar_prefs_status_t status)
{
    switch (status) {
    case FAMILIAR_PREFS_OK: return "ok";
    case FAMILIAR_PREFS_ABSENT: return "absent";
    case FAMILIAR_PREFS_BAD_SIZE: return "bad_size";
    case FAMILIAR_PREFS_BAD_MAGIC: return "bad_magic";
    case FAMILIAR_PREFS_BAD_VERSION: return "bad_version";
    case FAMILIAR_PREFS_BAD_CRC: return "bad_crc";
    }
    return "unknown";
}

bool familiar_prefs_equal(const familiar_prefs_t *a, const familiar_prefs_t *b)
{
    return a->master_volume == b->master_volume && a->sfx_volume == b->sfx_volume &&
           a->music_volume == b->music_volume && a->brightness == b->brightness &&
           a->screen_timeout == b->screen_timeout && a->animation == b->animation &&
           a->sfx_enabled == b->sfx_enabled && a->music_enabled == b->music_enabled &&
           a->all_muted == b->all_muted && a->shuffle == b->shuffle &&
           a->sleep_quiets_music == b->sleep_quiets_music && a->music_track == b->music_track && a->show_romaji == b->show_romaji && a->word_bubbles == b->word_bubbles && a->wifi_enabled == b->wifi_enabled;
}

uint32_t familiar_prefs_timeout_ms(const familiar_prefs_t *prefs)
{
    switch ((familiar_timeout_t)prefs->screen_timeout) {
    case FAMILIAR_TIMEOUT_5_MIN: return 5U * 60U * 1000U;
    case FAMILIAR_TIMEOUT_15_MIN: return 15U * 60U * 1000U;
    case FAMILIAR_TIMEOUT_30_MIN: return 30U * 60U * 1000U;
    default: return 0U;
    }
}

uint32_t familiar_prefs_animation_percent(const familiar_prefs_t *prefs)
{
    switch ((familiar_anim_t)prefs->animation) {
    case FAMILIAR_ANIM_CALM: return 0U;
    case FAMILIAR_ANIM_LIVELY: return 250U;
    default: return 100U;
    }
}
