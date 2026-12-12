#pragma once

/* Pure code for 0.6.6's capture sounds: tiny tones generated in code (stereo 16-bit PCM at WATCH_CLIP_RATE, matching
 * the mic's shared I2S clock), the hold-verdict -> sound mapping, and the quiet rule.
 * No ESP-IDF headers: this file also builds on the host (tests/test_sound.c). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "watch_clip.h"

/* Modest, fixed output level: ES8311 DAC volume (0..100) and PCM peak amplitude (of 32767). */
#define WATCH_SOUND_VOLUME 60
#define WATCH_SOUND_AMP 10000

/* Tone parameters (at WATCH_CLIP_RATE = 11025 Hz). */
#define WATCH_SOUND_PRESS_MS 40u
#define WATCH_SOUND_PRESS_HZ 1800u

#define WATCH_SOUND_SAVED_A_MS 40u
#define WATCH_SOUND_SAVED_A_HZ 1400u
#define WATCH_SOUND_SAVED_GAP_MS 30u
#define WATCH_SOUND_SAVED_B_MS 50u
#define WATCH_SOUND_SAVED_B_HZ 2100u

#define WATCH_SOUND_PROBLEM_MS 120u
#define WATCH_SOUND_PROBLEM_HZ 440u

/* 0.6.8: WATCH1 TEST PLAY's tone: 1 s, soft edges, through the ask's audio ring (it is never a capture sound). */
#define WATCH_SOUND_TESTPLAY_MS 1000u
#define WATCH_SOUND_TESTPLAY_HZ 660u

typedef enum {
    WATCH_SOUND_NONE = 0,
    WATCH_SOUND_PRESS,   /* soft 40 ms tick (~1.8 kHz, fast fade) */
    WATCH_SOUND_SAVED,   /* two quick rising ticks (verdict FINE) */
    WATCH_SOUND_PROBLEM, /* one lower 120 ms tone (SHORT / LOST / MIC / OTHER) */
    WATCH_SOUND_TESTPLAY, /* 0.6.8: 1 s test tone for WATCH1 TEST PLAY (not in any verdict's mapping) */
} watch_sound_t;

/* Which release sound matches a hold's verdict (FINE -> SAVED; SHORT / LOST / MIC / OTHER -> PROBLEM). */
watch_sound_t watch_sound_for_verdict(watch_hold_verdict_t verdict);

/* True when sounds must stay silent: night hours (21:30..07:00) or a quiet setting. */
bool watch_sound_quiet(bool is_night, bool quiet_setting);

/* Suppresses any sound when quiet is true. */
watch_sound_t watch_sound_gate(watch_sound_t sound, bool quiet);

/* Total stereo frames for `sound` at WATCH_CLIP_RATE (0 for NONE / invalid). */
size_t watch_sound_frames(watch_sound_t sound);

/* Duration of `sound` in milliseconds (0 for NONE / invalid). */
uint32_t watch_sound_ms(watch_sound_t sound);

/* Generates up to `max_frames` interleaved stereo 16-bit PCM frames (2 * int16_t per frame) starting at `offset`
 * frames into `out`. Both channels receive the same sample. Returns frames written (0 past the end). */
size_t watch_sound_render(watch_sound_t sound, size_t offset, int16_t *out, size_t max_frames);
