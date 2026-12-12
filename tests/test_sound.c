/* Host tests for 0.6.6's capture sounds (main/watch_sound.c): tone lengths, fade-in/fade-out envelopes, stereo
 * layout, pitch ordering, chunked vs one-shot rendering, verdict -> sound mapping, and the quiet rule. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "watch_cards.h"
#include "watch_clip.h"
#include "watch_sound.h"

static int s_checks;
static int s_failures;

#define CHECK(cond)                                                \
    do {                                                           \
        s_checks++;                                                \
        if (!(cond)) {                                             \
            s_failures++;                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while (0)

static int iabs16(int16_t v)
{
    int x = (int)v;

    return x < 0 ? -x : x;
}

static int peak_range(const int16_t *stereo, size_t start, size_t end)
{
    int peak = 0;

    for (size_t i = start; i < end; i++) {
        int a = iabs16(stereo[2u * i]);
        if (a > peak) {
            peak = a;
        }
    }
    return peak;
}

/* Counts upward zero-crossings (<= 0 -> > 0) on the left channel across [start, end). */
static unsigned count_cycles(const int16_t *stereo, size_t start, size_t end)
{
    unsigned n = 0u;

    for (size_t i = start + 1u; i < end; i++) {
        if (stereo[2u * (i - 1u)] <= 0 && stereo[2u * i] > 0) {
            n++;
        }
    }
    return n;
}

static void check_stereo_and_bounds(const int16_t *stereo, size_t frames)
{
    for (size_t i = 0u; i < frames; i++) {
        CHECK(stereo[2u * i] == stereo[2u * i + 1u]);
        CHECK(iabs16(stereo[2u * i]) <= WATCH_SOUND_AMP);
    }
}

static void test_lengths_and_chunks(void)
{
    int16_t one[2048 * 2];
    int16_t chunked[2048 * 2];

    CHECK(watch_sound_frames(WATCH_SOUND_NONE) == 0u);
    CHECK(watch_sound_ms(WATCH_SOUND_NONE) == 0u);
    CHECK(watch_sound_frames((watch_sound_t)99) == 0u);
    CHECK(watch_sound_ms((watch_sound_t)99) == 0u);
    CHECK(watch_sound_render(WATCH_SOUND_NONE, 0u, one, 64u) == 0u);
    CHECK(watch_sound_render(WATCH_SOUND_PRESS, 0u, NULL, 64u) == 0u);
    CHECK(watch_sound_render(WATCH_SOUND_PRESS, 0u, one, 0u) == 0u);

    /* PRESS: 40 ms = 441 frames at 11025 Hz */
    CHECK(watch_sound_frames(WATCH_SOUND_PRESS) == 441u);
    CHECK(watch_sound_ms(WATCH_SOUND_PRESS) == 40u);
    /* SAVED: 40 ms + 30 ms gap + 50 ms = 441 + 330 + 551 = 1322 frames (~120 ms) */
    CHECK(watch_sound_frames(WATCH_SOUND_SAVED) == 1322u);
    CHECK(watch_sound_ms(WATCH_SOUND_SAVED) == 120u);
    /* PROBLEM: 120 ms = 1323 frames */
    CHECK(watch_sound_frames(WATCH_SOUND_PROBLEM) == 1323u);
    CHECK(watch_sound_ms(WATCH_SOUND_PROBLEM) == 120u);

    /* chunked rendering (mixed odd sizes and 128-frame chunks) matches one-shot bit-for-bit */
    static const watch_sound_t ALL[] = {WATCH_SOUND_PRESS, WATCH_SOUND_SAVED, WATCH_SOUND_PROBLEM};
    static const size_t STEPS[] = {1u, 7u, 128u, 13u, 64u, 255u};
    for (size_t k = 0u; k < sizeof(ALL) / sizeof(ALL[0]); k++) {
        size_t total = watch_sound_frames(ALL[k]);
        CHECK(total <= 2048u);
        memset(one, 0x5A, sizeof(one));
        memset(chunked, 0xA5, sizeof(chunked));
        CHECK(watch_sound_render(ALL[k], 0u, one, 2048u) == total);
        CHECK(watch_sound_render(ALL[k], total, one, 64u) == 0u);
        CHECK(watch_sound_render(ALL[k], total + 100u, one, 64u) == 0u);

        size_t off = 0u;
        size_t step_i = 0u;
        while (off < total) {
            size_t want = STEPS[step_i++ % (sizeof(STEPS) / sizeof(STEPS[0]))];
            size_t got = watch_sound_render(ALL[k], off, &chunked[2u * off], want);
            CHECK(got > 0u && got <= want);
            off += got;
        }
        CHECK(off == total);
        CHECK(memcmp(one, chunked, total * 2u * sizeof(int16_t)) == 0);
        check_stereo_and_bounds(one, total);
    }
}

static void test_waveforms_and_fades(void)
{
    int16_t press[512 * 2];
    int16_t saved[1500 * 2];
    int16_t prob[1500 * 2];

    size_t n_press = watch_sound_render(WATCH_SOUND_PRESS, 0u, press, 512u);
    size_t n_saved = watch_sound_render(WATCH_SOUND_SAVED, 0u, saved, 1500u);
    size_t n_prob = watch_sound_render(WATCH_SOUND_PROBLEM, 0u, prob, 1500u);

    /* exact zero at the start and end of every sound (no DC click) */
    CHECK(press[0] == 0 && press[2u * (n_press - 1u)] == 0);
    CHECK(saved[0] == 0 && saved[2u * (n_saved - 1u)] == 0);
    CHECK(prob[0] == 0 && prob[2u * (n_prob - 1u)] == 0);

    /* PRESS: soft 40 ms tick with fast fade-in and smooth fade-out */
    int p_start = peak_range(press, 0u, 15u);
    int p_mid = peak_range(press, 44u, 140u);
    int p_end = peak_range(press, n_press - 20u, n_press);
    CHECK(p_mid >= WATCH_SOUND_AMP * 8 / 10);
    CHECK(p_start < p_mid / 2);
    CHECK(p_end < p_mid / 4);

    /* SAVED: tick 1 (0..441), silent gap (441..771), tick 2 (771..1322) */
    CHECK(peak_range(saved, 441u, 771u) == 0); /* silence between the two ticks */
    CHECK(saved[2u * 440u] == 0 && saved[2u * 771u] == 0 && saved[2u * 1321u] == 0);
    int s1_mid = peak_range(saved, 44u, 170u);
    int s2_mid = peak_range(saved, 771u + 44u, 771u + 220u);
    CHECK(s1_mid >= WATCH_SOUND_AMP * 8 / 10);
    CHECK(s2_mid >= WATCH_SOUND_AMP * 8 / 10);
    CHECK(peak_range(saved, 441u - 20u, 441u) < s1_mid / 4);
    CHECK(peak_range(saved, 1322u - 20u, 1322u) < s2_mid / 4);

    /* rising ticks: tick 2 (2100 Hz) has a clearly higher frequency than tick 1 (1400 Hz) */
    unsigned c_s1 = count_cycles(saved, 44u, 344u);  /* 300 frames = 27.2 ms -> ~38 cycles at 1400 Hz */
    unsigned c_s2 = count_cycles(saved, 815u, 1115u); /* 300 frames = 27.2 ms -> ~57 cycles at 2100 Hz */
    CHECK(c_s1 >= 34u && c_s1 <= 42u);
    CHECK(c_s2 >= 52u && c_s2 <= 62u);
    CHECK(c_s2 > c_s1);

    /* PROBLEM: lower 120 ms tone (440 Hz) with fade-in and fade-out */
    int pr_start = peak_range(prob, 0u, 20u);
    int pr_mid = peak_range(prob, 100u, 900u);
    int pr_end = peak_range(prob, n_prob - 25u, n_prob);
    CHECK(pr_mid >= WATCH_SOUND_AMP * 8 / 10);
    CHECK(pr_start < pr_mid / 2);
    CHECK(pr_end < pr_mid / 4);

    /* pitch checks: PRESS (~1800 Hz) > PROBLEM (~440 Hz) over the same 300-frame window */
    unsigned c_press = count_cycles(press, 44u, 344u); /* ~49 cycles */
    unsigned c_prob = count_cycles(prob, 100u, 400u);  /* ~12 cycles */
    CHECK(c_press >= 45u && c_press <= 53u);
    CHECK(c_prob >= 10u && c_prob <= 14u);
    CHECK(c_press > c_prob * 3u);
}

static void test_verdict_mapping(void)
{
    CHECK(watch_sound_for_verdict(WATCH_HOLD_FINE) == WATCH_SOUND_SAVED);
    CHECK(watch_sound_for_verdict(WATCH_HOLD_SHORT) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_for_verdict(WATCH_HOLD_LOST) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_for_verdict(WATCH_HOLD_MIC) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_for_verdict(WATCH_HOLD_OTHER) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_for_verdict((watch_hold_verdict_t)99) == WATCH_SOUND_NONE);

    /* integrated with watch_hold_verdict() */
    watch_hold_t fine = {.listen_ms = 2000, .samples = 22050, .kept = 22050, .end = WATCH_HOLD_END_RELEASE};
    watch_hold_t shrt = {.listen_ms = 300, .samples = 3072, .kept = 0, .end = WATCH_HOLD_END_RELEASE};
    watch_hold_t lost = {.listen_ms = 4000, .samples = 7000, .kept = 7000, .end = WATCH_HOLD_END_RELEASE};
    watch_hold_t mic = {.listen_ms = 0, .samples = 0, .kept = 0, .end = WATCH_HOLD_END_OPEN};
    watch_hold_t full = {.listen_ms = 0, .samples = 0, .kept = 0, .end = WATCH_HOLD_END_FULL};
    CHECK(watch_sound_for_verdict(watch_hold_verdict(&fine)) == WATCH_SOUND_SAVED);
    CHECK(watch_sound_for_verdict(watch_hold_verdict(&shrt)) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_for_verdict(watch_hold_verdict(&lost)) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_for_verdict(watch_hold_verdict(&mic)) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_for_verdict(watch_hold_verdict(&full)) == WATCH_SOUND_PROBLEM);
}

static void test_quiet_rule(void)
{
    CHECK(!watch_sound_quiet(false, false));
    CHECK(watch_sound_quiet(true, false));
    CHECK(watch_sound_quiet(false, true));
    CHECK(watch_sound_quiet(true, true));

    /* watch's own 21:30..07:00 night rule */
    CHECK(!watch_sound_quiet(wc_is_night(true, 21 * 60 + 29), false));
    CHECK(watch_sound_quiet(wc_is_night(true, 21 * 60 + 30), false));
    CHECK(watch_sound_quiet(wc_is_night(true, 0), false));
    CHECK(watch_sound_quiet(wc_is_night(true, 6 * 60 + 59), false));
    CHECK(!watch_sound_quiet(wc_is_night(true, 7 * 60), false));
    CHECK(!watch_sound_quiet(wc_is_night(false, 23 * 60), false)); /* invalid clock: not night */
    CHECK(watch_sound_quiet(wc_is_night(false, 23 * 60), true));   /* explicit quiet setting still silences */

    /* gating */
    CHECK(watch_sound_gate(WATCH_SOUND_PRESS, false) == WATCH_SOUND_PRESS);
    CHECK(watch_sound_gate(WATCH_SOUND_SAVED, false) == WATCH_SOUND_SAVED);
    CHECK(watch_sound_gate(WATCH_SOUND_PROBLEM, false) == WATCH_SOUND_PROBLEM);
    CHECK(watch_sound_gate(WATCH_SOUND_NONE, false) == WATCH_SOUND_NONE);
    CHECK(watch_sound_gate(WATCH_SOUND_PRESS, true) == WATCH_SOUND_NONE);
    CHECK(watch_sound_gate(WATCH_SOUND_SAVED, true) == WATCH_SOUND_NONE);
    CHECK(watch_sound_gate(WATCH_SOUND_PROBLEM, true) == WATCH_SOUND_NONE);
}

/* 0.6.8: WATCH1 TEST PLAY's tone: a whole second, soft at both ends, inside the amplitude, never a capture sound */
static void test_testplay_tone(void)
{
    static int16_t tone[2 * WATCH_CLIP_RATE];
    static int16_t chunked[2 * WATCH_CLIP_RATE];
    int peak = 0;

    CHECK(watch_sound_frames(WATCH_SOUND_TESTPLAY) == WATCH_CLIP_RATE && watch_sound_ms(WATCH_SOUND_TESTPLAY) == 1000u);
    CHECK(watch_sound_render(WATCH_SOUND_TESTPLAY, 0u, tone, WATCH_CLIP_RATE) == WATCH_CLIP_RATE);
    for (size_t i = 0u; i < WATCH_CLIP_RATE; i++) {
        CHECK(tone[2u * i] == tone[2u * i + 1u]);
        peak = iabs16(tone[2u * i]) > peak ? iabs16(tone[2u * i]) : peak;
    }
    CHECK(peak > WATCH_SOUND_AMP / 2 && peak <= WATCH_SOUND_AMP);
    CHECK(tone[0] == 0 && iabs16(tone[2u * (WATCH_CLIP_RATE - 1u)]) < 300); /* faded in and out */
    /* the way TEST PLAY feeds it: records of 240 frames, the same samples as one render */
    size_t off = 0u;
    while (off < WATCH_CLIP_RATE) {
        off += watch_sound_render(WATCH_SOUND_TESTPLAY, off, chunked + 2u * off, 240u);
    }
    CHECK(memcmp(tone, chunked, sizeof(tone)) == 0);
    CHECK(watch_sound_gate(WATCH_SOUND_TESTPLAY, true) == WATCH_SOUND_NONE); /* like any sound, the gate may mute it */
    CHECK(watch_sound_for_verdict(WATCH_HOLD_FINE) != WATCH_SOUND_TESTPLAY && watch_sound_for_verdict(WATCH_HOLD_SHORT) != WATCH_SOUND_TESTPLAY);
}

int main(void)
{
    test_testplay_tone();
    test_lengths_and_chunks();
    test_waveforms_and_fades();
    test_verdict_mapping();
    test_quiet_rule();
    printf("test_sound: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
