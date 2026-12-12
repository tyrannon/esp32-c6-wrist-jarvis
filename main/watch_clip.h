#pragma once

/* Pure clip code for the watch: Ultron's IMA ADPCM, zlib CRC-32, the clip file header, the 30 s / 0.6 s rules and
 * base64. No ESP-IDF headers: this file also builds on the host (tests/). The Python twin is tools/warden/clip_capture.py. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WATCH_CLIP_RATE 11025
#define WATCH_CLIP_MAX_SAMPLES (WATCH_CLIP_RATE * 30) /* 30.0 s = 330750, even: the Mac refuses more */
#define WATCH_CLIP_MIN_SAMPLES 6615                   /* 0.6 s: anything shorter is discarded */
#define WATCH_CLIP_HEADER_LEN 32
#define WATCH_CLIP_VERSION 1
#define WATCH_CLIP_FREE_MIN (200u * 1024u) /* refuse to record below this much free storage */
#define WATCH_CLIP_T_MIN 1700000000LL      /* the Mac's own range for a clip time */
#define WATCH_CLIP_T_MAX 4102444800LL
#define WATCH_OFFSET_MAX_MIN 840
#define WATCH_CLIP_LINE_BYTES 48 /* raw bytes per base64 line */

/* ---- IMA ADPCM, low nibble first, two samples per byte, fresh {0, 0} per clip ---- */
typedef struct {
    int32_t pred;
    int32_t index;
    uint32_t samples; /* samples taken so far (odd while a low nibble is waiting) */
    uint8_t low;      /* the waiting low nibble */
} watch_enc_t;

void watch_enc_reset(watch_enc_t *e);
/* Encodes n samples. Whole bytes go to out (room for (n + 1) / 2). Returns the bytes written. */
size_t watch_enc_feed(watch_enc_t *e, const int16_t *pcm, size_t n, uint8_t *out);
/* The clip's sample count: even (a last odd sample is dropped), always 2 x the bytes written. */
uint32_t watch_enc_samples(const watch_enc_t *e);

/* How many of n new samples still fit in a clip that already took `have` (0 = the clip is full: split). */
uint32_t watch_clip_take(uint32_t have, uint32_t n);
/* false = shorter than 0.6 s: discard. */
bool watch_clip_keep(uint32_t samples);

/* zlib's CRC-32; start with 0 and chain. */
uint32_t watch_crc32(uint32_t crc, const uint8_t *data, size_t len);

/* ---- the clip file: 32-byte header (little-endian), then the ADPCM bytes ----
 *  0 "WCL1"   4 version u8   5 flags u8 (0.6.8: bit 0 ask, bit 1 voice; else 0)   6 off i16 (minutes)   8 id u32   12 boot u32
 * 16 t i64 (UTC epoch, -1 = unknown)   24 samples u32   28 crc u32 (of the ADPCM bytes)
 * The header is written LAST; until then the file starts with 32 zero bytes (= incomplete). */
/* 0.6.8: header byte 5 (reserved 0 until now) carries two flags. An ASK clip ("hold to ask" on home) says
 * " ask=1 voice=<0|1>" on its BEGIN line; every other clip's header and BEGIN line are exactly 0.6.7's. */
#define WATCH_CLIP_F_ASK 0x01u
#define WATCH_CLIP_F_VOICE 0x02u /* only ever with ASK: her Settings "Voice replies" AND not night, when the ask began */

typedef struct {
    uint32_t id;
    uint32_t boot;
    int64_t t;
    int16_t off;
    uint32_t samples;
    uint32_t crc;
    uint8_t flags; /* WATCH_CLIP_F_* (0 for a capture) */
} watch_clip_hdr_t;

void watch_clip_pack(const watch_clip_hdr_t *h, uint8_t out[WATCH_CLIP_HEADER_LEN]);
/* false = not a finished clip (placeholder, wrong magic/version, or fields the Mac would refuse). */
bool watch_clip_unpack(const uint8_t in[WATCH_CLIP_HEADER_LEN], watch_clip_hdr_t *h);
/* What a file's first bytes say (len = bytes actually read, at most the header length):
 * FINISHED = a header this build reads; UNFINISHED = shorter than the placeholder or the exact all-zero placeholder
 * (safe to delete: nothing was ever recorded into it); UNREADABLE = anything else (keep it: it may hold a recording). */
typedef enum { WATCH_CLIP_FINISHED = 0, WATCH_CLIP_UNFINISHED = 1, WATCH_CLIP_UNREADABLE = 2 } watch_clip_state_t;
watch_clip_state_t watch_clip_classify(const uint8_t *raw, size_t len, watch_clip_hdr_t *h);
/* A finished clip's file is exactly header + samples / 2 bytes. */
bool watch_clip_size_ok(const watch_clip_hdr_t *h, uint32_t file_size);

/* UTC epoch for a clip from the RTC's local time, or -1 (clock invalid or outside the Mac's range). */
int64_t watch_clip_time(bool rtc_valid, int64_t local_epoch, int off_min);

/* "c<boot>_<id>.wcl" */
int watch_clip_name(char *buf, size_t len, uint32_t boot, uint32_t id);
bool watch_clip_parse_name(const char *name, uint32_t *boot, uint32_t *id);

/* Standard base64 with padding; out needs 4 * ((n + 2) / 3) + 1. Returns the length (NUL not counted). */
size_t watch_b64(const uint8_t *in, size_t n, char *out);
/* 0.6.8: the strict inverse (the Mac's base64.b64decode(validate=True)): a multiple of 4 characters, padding only at
 * the end, nothing outside the alphabet. Returns the bytes written to out (cap bytes at most), or -1. */
int watch_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap);

/* 0.6.8: the decoder twin of watch_enc_feed (and of clip_capture.adpcm_decode): IMA ADPCM, low nibble first, a FRESH
 * state {pred 0, index 0} for every call, so every AUD record decodes by itself. out has room for 2 * n samples. */
size_t watch_adpcm_decode(const uint8_t *in, size_t n, int16_t *out);

/* Voice level 0..255 from a block of samples (RMS, square-root scaled so quiet speech still shows). */
uint8_t watch_level(const int16_t *pcm, size_t n);

/* ---- 0.6.4: one record per hold (RAM only). It decides what the screen says when a hold ends, and it travels to the
 * Mac's log at the next sync, so a hold that went wrong in the field is seen (numbers only, never audio). ---- */
typedef enum {
    WATCH_HOLD_END_RELEASE = 0, /* she let go: the normal end */
    WATCH_HOLD_END_GONE,        /* let go before the mic was open */
    WATCH_HOLD_END_OPEN,        /* the mic did not open (or its first block did not come) */
    WATCH_HOLD_END_MIC,         /* the mic stopped giving audio mid-hold and re-opening did not help */
    WATCH_HOLD_END_FULL,        /* the storage is full */
    WATCH_HOLD_END_STORAGE,     /* the storage is not ready */
    WATCH_HOLD_END_COUNT,
} watch_hold_end_t;

typedef struct {
    uint32_t seq;         /* 1, 2, 3 ... since boot */
    uint32_t up_ms;       /* the uptime when the button went down */
    uint32_t wait_ms;     /* button down -> the mic open and its first block read (the "I'm listening" moment) */
    uint32_t listen_ms;   /* wall time the mic was open and being read */
    uint32_t reads;       /* blocks read */
    uint32_t samples;     /* samples encoded, all clips of this hold */
    uint32_t kept;        /* of those, the samples in clips long enough to keep */
    uint32_t read_max_ms; /* the slowest single block (23 ms is normal) */
    int32_t err;          /* the last error a read gave (0 = none) */
    uint8_t retries;      /* times the mic was re-opened mid-hold */
    uint8_t peak;         /* the loudest level, 0..255 */
    uint8_t blips;        /* reads of the button that said "released" in the middle of the hold and were bridged */
    uint8_t radio;        /* 1 = the radio was still on when the button went down */
    uint8_t end;          /* watch_hold_end_t */
    uint8_t test;         /* 0.6.7: 1 = WATCH1 TEST PRESS (discarded on watch, logged with test=1) */
    uint8_t ask;          /* 0.6.8: 1 = an ask (the core held on home): its clip carries ask=1 */
    uint8_t voice;        /* 0.6.8: with ask, 1 = she wants it spoken back (decided when the ask began) */
} watch_hold_t;

typedef enum {
    WATCH_HOLD_FINE = 0, /* a usable clip, and about as long as the hold */
    WATCH_HOLD_SHORT,    /* nothing kept: let go too soon (under 0.6 s of audio) */
    WATCH_HOLD_LOST,     /* something was kept, but the mic stopped or under half of the hold's audio arrived */
    WATCH_HOLD_MIC,      /* nothing kept because the mic did not open or stopped */
    WATCH_HOLD_OTHER,    /* full / storage: they have their own words on screen */
} watch_hold_verdict_t;

/* The hard rule: a hold never ends silently without a usable clip. Anything but FINE is said on screen. */
watch_hold_verdict_t watch_hold_verdict(const watch_hold_t *h);
/* "rel", "gone", "open", "mic", "full", "store" ("?" for anything else). */
const char *watch_hold_end_name(uint8_t end);
