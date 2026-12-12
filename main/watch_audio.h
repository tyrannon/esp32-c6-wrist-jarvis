#pragma once

/* 0.6.8: the answer's voice as pure code (host-tested in tests/test_ask.c): the ring between the line handler and the
 * player, what one AUD record turns into (audio, or silence for a bad or a missing one), and the player's decisions.
 * No ESP-IDF headers. ask.c owns the tasks and the speaker. */

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "watch_clip.h"

/* ---- the ring: one producer (the link or Wi-Fi task), one consumer (the player task), no lock ----
 * head and tail only ever grow (mod 2^32). The producer owns head. The tail is moved by the consumer (a read) and by
 * the producer (dropping the oldest samples), both with a compare-and-swap, so neither ever moves it backwards or
 * twice over the same samples: a read that lost the race to a drop throws its copy away. */
#define WAU_RING_SAMPLES 8192u /* 16 KB of int16, a power of two: 0.74 s at 11025 Hz */

typedef struct {
    int16_t *buf;
    uint32_t mask;
    atomic_uint head;
    atomic_uint tail;
    atomic_uint dropped; /* samples thrown away because the ring stayed full */
} wau_ring_t;

void wau_ring_init(wau_ring_t *r, int16_t *buf, size_t samples);
size_t wau_ring_avail(const wau_ring_t *r);
size_t wau_ring_free(const wau_ring_t *r);
/* Producer: as many of n samples as fit (never overwrites). Returns how many went in. */
size_t wau_ring_write(wau_ring_t *r, const int16_t *src, size_t n);
/* Producer: makes room by throwing away up to n of the OLDEST samples. Returns how many. */
size_t wau_ring_drop(wau_ring_t *r, size_t n);
/* Consumer: up to max samples, oldest first. Returns how many (0 = none, or it lost a race and tries again later). */
size_t wau_ring_read(wau_ring_t *r, int16_t *dst, size_t max);
/* Consumer: forgets everything in it. */
void wau_ring_clear(wau_ring_t *r);

/* Producer: ALL n samples go in. It waits for room in WAU_WAIT_STEP_MS steps, WAU_WAIT_MAX_MS at the most in all, and
 * then throws the oldest samples away to make room, counting them. delay(ms) is the caller's own wait (a task delay).
 * Returns how many samples it had to drop. */
#define WAU_WAIT_STEP_MS 10u
#define WAU_WAIT_MAX_MS 50u
typedef void (*wau_delay_fn)(uint32_t ms, void *ctx);
size_t wau_ring_put(wau_ring_t *r, const int16_t *src, size_t n, wau_delay_fn delay, void *ctx);

/* ---- one AUD record ---- */
#define WAU_REC_BYTES_MAX 256 /* a line holds at most about 240 bytes of ADPCM */

typedef enum {
    WAU_REC_OK = 0,   /* base64 fine, CRC fine: pcm holds 2 * bytes samples */
    WAU_REC_BAD_CRC,  /* base64 fine, CRC wrong: the length is known, the audio is not trusted */
    WAU_REC_BAD_B64,  /* not base64: not even the length is known */
} wau_rec_t;

/* Checks the record and decodes it with a fresh ADPCM state. *samples = the samples it stands for (0 for BAD_B64).
 * pcm needs room for 2 * WAU_REC_BYTES_MAX samples; raw for WAU_REC_BYTES_MAX bytes. */
wau_rec_t wau_decode_record(const char *b64, size_t b64_len, uint32_t crc, uint8_t *raw, int16_t *pcm,
                            uint32_t *samples);

/* ---- the answer's stream: records in order, holes filled with silence ---- */
#define WAU_REC_SAMPLES_TYPICAL 360u /* what a record stands for when none is known (180 bytes) */
#define WAU_MAX_GAP 20u              /* more records than this missing at once: the stream is given up */
#define WAU_MAX_SAMPLES (21u * WATCH_CLIP_RATE) /* the Mac sends 20 s at most */

typedef struct {
    uint32_t of;          /* records the stream has, fixed by its first record */
    uint32_t next;        /* the record number expected next (1-based) */
    uint32_t last_samples;/* what the last good record stood for (a missing one is guessed to be as long) */
    uint32_t samples;     /* samples handed to the ring so far, silence included */
    uint32_t good, bad, missing;
    uint32_t crc;         /* CRC-32 over the bytes of every good record (the AUDEND's crc, when nothing is lost) */
    bool dead;            /* given up: every later line is ignored */
} wau_stream_t;

void wau_stream_init(wau_stream_t *s);

typedef struct {
    bool take;            /* false: ignore this line (a repeat, out of range, a dead stream) */
    uint32_t gap_silence; /* samples of silence to put first: the records that never came */
    bool audio;           /* then the record's own audio (else `count` samples of silence) */
    uint32_t count;       /* samples this record stands for */
} wau_plan_t;

/* One record arrived (n of `of`); rec = how it checked out, samples = what wau_decode_record said, raw/raw_len = its
 * decoded bytes (for the running CRC, only used when rec is OK). */
wau_plan_t wau_stream_plan(wau_stream_t *s, uint32_t n, uint32_t of, wau_rec_t rec, uint32_t samples,
                           const uint8_t *raw, size_t raw_len);
/* AUDEND: true when nothing was lost and everything adds up (n, smp and the whole CRC). Informational. */
bool wau_stream_complete(const wau_stream_t *s, uint32_t n, uint32_t smp, uint32_t crc);

/* ---- the microphone and the speaker never open together (round 2: the shared duplex I2S reclocks) ----
 * Two flags decide it, both seq_cst atomics in capture.c, each side setting its own BEFORE it reads the other's:
 *   speaker: busy = true; then looks at want, mic_open, mic_opening  (wau_spk_may_open)
 *   mic:     opening = true; then looks at busy                      (wau_mic_gate)
 * In any interleaving at least one side sees the other (the later store comes after the earlier thread's store, so its
 * load sees it): the speaker refuses, or the mic waits. They can both back off; they can never both go on. */
#define WAU_MIC_WAIT_STEP_MS 10u
#define WAU_MIC_WAIT_MAX_MS 300u /* the longest her microphone waits for the speaker to be let go (then: not opened) */
#define WAU_SPK_RETRY_STEP_MS 20u
bool wau_spk_retry(uint32_t elapsed_ms);
bool wau_spk_may_open(bool want, bool mic_open, bool mic_opening);
typedef enum { WAU_MIC_GO = 0, WAU_MIC_WAIT, WAU_MIC_GIVE_UP } wau_mic_t;
wau_mic_t wau_mic_gate(bool spk_busy, uint32_t waited_ms);

/* ---- the player's decisions, one chunk at a time ---- */
#define WAU_CHUNK 128u                                  /* frames per codec write: ~11.6 ms */
#define WAU_START_SAMPLES (WATCH_CLIP_RATE * 4u / 10u)  /* 0.4 s buffered, or the end: playing starts */
#define WAU_OPEN_SAMPLES (WATCH_CLIP_RATE / 4u)         /* 0.25 s buffered: the speaker opens (its start-up hides in the fill) */
#define WAU_UNDERRUN_MAX (2u * WATCH_CLIP_RATE)         /* 2 s of silence for lack of audio in all, then it stops */

typedef enum {
    WAP_WAIT = 0, /* not started, not enough yet: look again soon */
    WAP_PLAY,     /* write `take` samples of audio and `pad` of silence (take + pad = a chunk) */
    WAP_FINISH,   /* the end: everything played */
    WAP_ABORT,    /* the underrun budget is spent: stop */
} wap_act_t;

typedef struct {
    bool started;
    uint32_t underrun; /* silence written for lack of audio, in samples, in all */
} wap_t;

bool wap_mark_ended_on_exit(wap_act_t last);
void wap_init(wap_t *p);
/* avail = samples in the ring, ended = AUDEND arrived (and nothing more will come). */
wap_act_t wap_step(wap_t *p, size_t avail, bool ended, size_t *take, size_t *pad);
