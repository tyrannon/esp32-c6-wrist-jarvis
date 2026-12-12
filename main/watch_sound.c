#include "watch_sound.h"

#define MS_FRAMES(ms) ((size_t)(((uint64_t)(ms) * WATCH_CLIP_RATE) / 1000u))

typedef struct {
    uint32_t freq_hz; /* 0 = silence */
    size_t frames;
    size_t fade_in;
    size_t fade_out;
} tone_seg_t;

static size_t sound_segs(watch_sound_t sound, const tone_seg_t **segs_out)
{
    static const tone_seg_t PRESS[] = {
        {.freq_hz = WATCH_SOUND_PRESS_HZ,
         .frames = MS_FRAMES(WATCH_SOUND_PRESS_MS),
         .fade_in = MS_FRAMES(4),
         .fade_out = MS_FRAMES(28)},
    };
    static const tone_seg_t SAVED[] = {
        {.freq_hz = WATCH_SOUND_SAVED_A_HZ,
         .frames = MS_FRAMES(WATCH_SOUND_SAVED_A_MS),
         .fade_in = MS_FRAMES(4),
         .fade_out = MS_FRAMES(24)},
        {.freq_hz = 0u,
         .frames = MS_FRAMES(WATCH_SOUND_SAVED_GAP_MS),
         .fade_in = 0u,
         .fade_out = 0u},
        {.freq_hz = WATCH_SOUND_SAVED_B_HZ,
         .frames = MS_FRAMES(WATCH_SOUND_SAVED_B_MS),
         .fade_in = MS_FRAMES(4),
         .fade_out = MS_FRAMES(30)},
    };
    static const tone_seg_t PROBLEM[] = {
        {.freq_hz = WATCH_SOUND_PROBLEM_HZ,
         .frames = MS_FRAMES(WATCH_SOUND_PROBLEM_MS),
         .fade_in = MS_FRAMES(8),
         .fade_out = MS_FRAMES(36)},
    };

    static const tone_seg_t TESTPLAY[] = {
        {.freq_hz = WATCH_SOUND_TESTPLAY_HZ,
         .frames = MS_FRAMES(WATCH_SOUND_TESTPLAY_MS),
         .fade_in = MS_FRAMES(40),
         .fade_out = MS_FRAMES(120)},
    };

    switch (sound) {
    case WATCH_SOUND_TESTPLAY:
        *segs_out = TESTPLAY;
        return sizeof(TESTPLAY) / sizeof(TESTPLAY[0]);
    case WATCH_SOUND_PRESS:
        *segs_out = PRESS;
        return sizeof(PRESS) / sizeof(PRESS[0]);
    case WATCH_SOUND_SAVED:
        *segs_out = SAVED;
        return sizeof(SAVED) / sizeof(SAVED[0]);
    case WATCH_SOUND_PROBLEM:
        *segs_out = PROBLEM;
        return sizeof(PROBLEM) / sizeof(PROBLEM[0]);
    default:
        *segs_out = NULL;
        return 0u;
    }
}

/* Bhaskara's sine approximation in Q15 (-32767..32767); deg10 in 0..3599 (tenths of a degree). */
static int32_t sin_q15(uint32_t deg10)
{
    int32_t sign = 1;

    deg10 %= 3600u;
    if (deg10 >= 1800u) {
        deg10 -= 1800u;
        sign = -1;
    }
    int64_t p = (int64_t)deg10 * (int64_t)(1800u - deg10);
    int32_t mag = (int32_t)((4LL * 32767LL * p) / (4050000LL - p));
    return sign * mag;
}

static int16_t seg_sample(const tone_seg_t *seg, size_t idx)
{
    if (seg->freq_hz == 0u || idx >= seg->frames || seg->frames == 0u) {
        return 0;
    }
    uint32_t env = 1024u;
    if (seg->fade_in > 0u && idx < seg->fade_in) {
        env = (uint32_t)((uint64_t)idx * 1024u / seg->fade_in);
    }
    size_t rem = seg->frames - 1u - idx;
    if (seg->fade_out > 0u && rem < seg->fade_out) {
        uint32_t out_env = (uint32_t)((uint64_t)rem * 1024u / seg->fade_out);
        if (out_env < env) {
            env = out_env;
        }
    }
    uint32_t deg10 = (uint32_t)(((uint64_t)idx * (uint64_t)seg->freq_hz * 3600u / WATCH_CLIP_RATE) % 3600u);
    int32_t s = (sin_q15(deg10) * WATCH_SOUND_AMP) / 32767;
    s = (s * (int32_t)env) / 1024;
    if (s > 32767) {
        s = 32767;
    } else if (s < -32767) {
        s = -32767;
    }
    return (int16_t)s;
}

watch_sound_t watch_sound_for_verdict(watch_hold_verdict_t verdict)
{
    switch (verdict) {
    case WATCH_HOLD_FINE:
        return WATCH_SOUND_SAVED;
    case WATCH_HOLD_SHORT:
    case WATCH_HOLD_LOST:
    case WATCH_HOLD_MIC:
    case WATCH_HOLD_OTHER:
        return WATCH_SOUND_PROBLEM;
    default:
        return WATCH_SOUND_NONE;
    }
}

bool watch_sound_quiet(bool is_night, bool quiet_setting)
{
    return is_night || quiet_setting;
}

watch_sound_t watch_sound_gate(watch_sound_t sound, bool quiet)
{
    return quiet ? WATCH_SOUND_NONE : sound;
}

size_t watch_sound_frames(watch_sound_t sound)
{
    const tone_seg_t *segs = NULL;
    size_t n = sound_segs(sound, &segs);
    size_t total = 0u;

    for (size_t i = 0u; i < n; i++) {
        total += segs[i].frames;
    }
    return total;
}

uint32_t watch_sound_ms(watch_sound_t sound)
{
    size_t frames = watch_sound_frames(sound);

    return (uint32_t)(((uint64_t)frames * 1000u + WATCH_CLIP_RATE / 2u) / WATCH_CLIP_RATE);
}

size_t watch_sound_render(watch_sound_t sound, size_t offset, int16_t *out, size_t max_frames)
{
    const tone_seg_t *segs = NULL;
    size_t n_segs = sound_segs(sound, &segs);

    if (out == NULL || max_frames == 0u || n_segs == 0u) {
        return 0u;
    }
    size_t written = 0u;
    size_t seg_start = 0u;
    for (size_t s = 0u; s < n_segs && written < max_frames; s++) {
        size_t seg_end = seg_start + segs[s].frames;
        if (offset + written < seg_end) {
            size_t idx = (offset + written) - seg_start;
            while (idx < segs[s].frames && written < max_frames) {
                int16_t sample = seg_sample(&segs[s], idx);
                out[2u * written] = sample;
                out[2u * written + 1u] = sample;
                idx++;
                written++;
            }
        }
        seg_start = seg_end;
    }
    return written;
}
