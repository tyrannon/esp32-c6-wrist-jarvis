#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Yadon's settings, as one small versioned, checksummed blob. Pure C, no IDF,
 * host-testable. The NVS backend (familiar_app.c) only moves the bytes; every
 * rule about what a stored value may be lives here, so a missing, truncated,
 * corrupt or future-version blob can never produce a surprising device: it
 * becomes the defaults and nothing else.
 */

#define FAMILIAR_PREFS_BLOB_BYTES 16U
#define FAMILIAR_PREFS_VERSION 1U

#define FAMILIAR_DEFAULT_MASTER_VOLUME 75U   /* the codec level the device has always started at */
#define FAMILIAR_DEFAULT_SFX_VOLUME 70U
#define FAMILIAR_DEFAULT_MUSIC_VOLUME 50U    /* 50 = the historic, deliberately quiet music level */
#define FAMILIAR_MIN_BRIGHTNESS 10U
#define FAMILIAR_MAX_BRIGHTNESS 100U

typedef enum {
    FAMILIAR_TIMEOUT_OFF = 0,
    FAMILIAR_TIMEOUT_5_MIN,
    FAMILIAR_TIMEOUT_15_MIN,
    FAMILIAR_TIMEOUT_30_MIN,
    FAMILIAR_TIMEOUT_COUNT
} familiar_timeout_t;

typedef enum {
    FAMILIAR_ANIM_CALM = 0,
    FAMILIAR_ANIM_NORMAL,
    FAMILIAR_ANIM_LIVELY,
    FAMILIAR_ANIM_COUNT
} familiar_anim_t;

typedef struct {
    uint8_t master_volume;       /* 0..100, the speaker codec level */
    uint8_t sfx_volume;          /* 0..100 */
    uint8_t music_volume;        /* 0..100; 50 is the historic level, 100 is twice as loud */
    uint8_t brightness;          /* 10..100 */
    uint8_t screen_timeout;      /* familiar_timeout_t */
    uint8_t animation;           /* familiar_anim_t */
    bool sfx_enabled;
    bool music_enabled;
    bool all_muted;              /* the quick-mute: silences everything without losing the rest */
    bool shuffle;
    bool sleep_quiets_music;     /* a sleeping Yadon pauses the music; touch resumes it */
    uint32_t music_track;        /* FNV-1a of the pinned track's file name, 0 = none */
    bool show_romaji;            /* Little World 9.0: the words' letters (romaji) on the cards and in the quiz; on by default */
    bool word_bubbles;           /* Little World 9.0: he may speak up with a quiz offer by himself (a tap on him always works); on by default */
    bool wifi_enabled;           /* Living World 11: the radio may run when the device has been provisioned and no cable is in; on by default. Off rests the radio (the cable path never depends on it) */
} familiar_prefs_t;

typedef enum {
    FAMILIAR_PREFS_OK = 0,
    FAMILIAR_PREFS_ABSENT,       /* nothing stored (first boot): defaults, not an error */
    FAMILIAR_PREFS_BAD_SIZE,
    FAMILIAR_PREFS_BAD_MAGIC,
    FAMILIAR_PREFS_BAD_VERSION,
    FAMILIAR_PREFS_BAD_CRC,
} familiar_prefs_status_t;

void familiar_prefs_defaults(familiar_prefs_t *prefs, uint8_t default_brightness);
/* Forces every field into its legal range (used after decode and by the setters). */
void familiar_prefs_clamp(familiar_prefs_t *prefs);

size_t familiar_prefs_encode(const familiar_prefs_t *prefs, uint8_t *out, size_t capacity);
/*
 * Decodes a stored blob. On anything but FAMILIAR_PREFS_OK, `out` holds the
 * defaults. Out-of-range fields in an otherwise valid blob are clamped.
 */
familiar_prefs_status_t familiar_prefs_decode(const uint8_t *blob, size_t length,
                                              uint8_t default_brightness, familiar_prefs_t *out);
const char *familiar_prefs_status_name(familiar_prefs_status_t status);

bool familiar_prefs_equal(const familiar_prefs_t *a, const familiar_prefs_t *b);
/* Milliseconds of inactivity before the screen dims; 0 means never. */
uint32_t familiar_prefs_timeout_ms(const familiar_prefs_t *prefs);
/* Idle-gesture frequency multiplier in percent: 0 (calm: none), 100, 250. */
uint32_t familiar_prefs_animation_percent(const familiar_prefs_t *prefs);

uint16_t familiar_crc16(const uint8_t *data, size_t length);
uint32_t familiar_fnv1a32(const char *text);
