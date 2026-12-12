#include "watch_clip.h"

#include <stdio.h>
#include <string.h>

static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253,
    279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
    1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
    4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289,
    16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
static const int8_t IDX[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

void watch_enc_reset(watch_enc_t *e)
{
    memset(e, 0, sizeof(*e));
}

/* The same steps, in the same order, as _encode_sample in clip_capture.py. */
static uint8_t encode_sample(watch_enc_t *e, int16_t sample)
{
    int32_t step = STEP[e->index];
    int32_t diff = (int32_t)sample - e->pred;
    uint8_t nib = 0;

    if (diff < 0) {
        nib = 8;
        diff = -diff;
    }
    int32_t vpdiff = step >> 3;
    if (diff >= step) {
        nib |= 4;
        diff -= step;
        vpdiff += step;
    }
    int32_t half = step >> 1;
    if (diff >= half) {
        nib |= 2;
        diff -= half;
        vpdiff += half;
    }
    int32_t quarter = half >> 1;
    if (diff >= quarter) {
        nib |= 1;
        vpdiff += quarter;
    }
    int32_t pred = e->pred + ((nib & 8) ? -vpdiff : vpdiff);
    e->pred = pred > 32767 ? 32767 : (pred < -32768 ? -32768 : pred);
    int32_t index = e->index + IDX[nib];
    e->index = index < 0 ? 0 : (index > 88 ? 88 : index);
    return nib;
}

size_t watch_enc_feed(watch_enc_t *e, const int16_t *pcm, size_t n, uint8_t *out)
{
    size_t written = 0;

    for (size_t i = 0; i < n; i++) {
        uint8_t nib = encode_sample(e, pcm[i]);
        if (e->samples & 1u) {
            out[written++] = (uint8_t)(e->low | (nib << 4));
        } else {
            e->low = nib;
        }
        e->samples++;
    }
    return written;
}

uint32_t watch_enc_samples(const watch_enc_t *e)
{
    return e->samples & ~1u;
}

uint32_t watch_clip_take(uint32_t have, uint32_t n)
{
    if (have >= WATCH_CLIP_MAX_SAMPLES) {
        return 0;
    }
    uint32_t room = WATCH_CLIP_MAX_SAMPLES - have;
    return n < room ? n : room;
}

bool watch_clip_keep(uint32_t samples)
{
    return samples >= WATCH_CLIP_MIN_SAMPLES && samples <= WATCH_CLIP_MAX_SAMPLES && (samples & 1u) == 0;
}

uint32_t watch_crc32(uint32_t crc, const uint8_t *data, size_t len)
{
    /* Reflected 0xEDB88320, four bits at a time. */
    static const uint32_t T[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
    };
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        crc = (crc >> 4) ^ T[crc & 0x0F];
        crc = (crc >> 4) ^ T[crc & 0x0F];
    }
    return ~crc;
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void watch_clip_pack(const watch_clip_hdr_t *h, uint8_t out[WATCH_CLIP_HEADER_LEN])
{
    uint64_t t = (uint64_t)h->t;
    uint16_t off = (uint16_t)h->off;

    memcpy(out, "WCL1", 4);
    out[4] = WATCH_CLIP_VERSION;
    out[5] = (uint8_t)(h->flags & (WATCH_CLIP_F_ASK | WATCH_CLIP_F_VOICE));
    out[6] = (uint8_t)off;
    out[7] = (uint8_t)(off >> 8);
    put_u32(out + 8, h->id);
    put_u32(out + 12, h->boot);
    put_u32(out + 16, (uint32_t)t);
    put_u32(out + 20, (uint32_t)(t >> 32));
    put_u32(out + 24, h->samples);
    put_u32(out + 28, h->crc);
}

bool watch_clip_unpack(const uint8_t in[WATCH_CLIP_HEADER_LEN], watch_clip_hdr_t *h)
{
    watch_clip_hdr_t v;

    memset(h, 0, sizeof(*h));
    if (memcmp(in, "WCL1", 4) != 0 || in[4] != WATCH_CLIP_VERSION) {
        return false;
    }
    /* 0.6.8: only the two known flags, and voice only with ask (the Mac spoils a clip that says otherwise) */
    if ((in[5] & ~(WATCH_CLIP_F_ASK | WATCH_CLIP_F_VOICE)) != 0 ||
        ((in[5] & WATCH_CLIP_F_VOICE) != 0 && (in[5] & WATCH_CLIP_F_ASK) == 0)) {
        return false;
    }
    v.flags = in[5];
    v.off = (int16_t)(uint16_t)(in[6] | (in[7] << 8));
    v.id = get_u32(in + 8);
    v.boot = get_u32(in + 12);
    v.t = (int64_t)((uint64_t)get_u32(in + 16) | ((uint64_t)get_u32(in + 20) << 32));
    v.samples = get_u32(in + 24);
    v.crc = get_u32(in + 28);
    if (v.id == 0 || v.samples == 0 || (v.samples & 1u) || v.samples > WATCH_CLIP_MAX_SAMPLES) {
        return false;
    }
    if (v.off < -WATCH_OFFSET_MAX_MIN || v.off > WATCH_OFFSET_MAX_MIN) {
        return false;
    }
    if (v.t != -1 && (v.t < WATCH_CLIP_T_MIN || v.t > WATCH_CLIP_T_MAX)) {
        return false;
    }
    *h = v;
    return true;
}

bool watch_clip_size_ok(const watch_clip_hdr_t *h, uint32_t file_size)
{
    return file_size == WATCH_CLIP_HEADER_LEN + h->samples / 2;
}

int64_t watch_clip_time(bool rtc_valid, int64_t local_epoch, int off_min)
{
    if (!rtc_valid || off_min < -WATCH_OFFSET_MAX_MIN || off_min > WATCH_OFFSET_MAX_MIN) {
        return -1;
    }
    int64_t t = local_epoch - (int64_t)off_min * 60;
    return (t < WATCH_CLIP_T_MIN || t > WATCH_CLIP_T_MAX) ? -1 : t;
}

int watch_clip_name(char *buf, size_t len, uint32_t boot, uint32_t id)
{
    return snprintf(buf, len, "c%lu_%lu.wcl", (unsigned long)boot, (unsigned long)id);
}

/* Decimal u32 without sign, spaces or leading zeros (except "0"); stops at the first non-digit. */
static const char *parse_u32(const char *s, uint32_t *out)
{
    uint64_t v = 0;
    const char *p = s;

    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (uint64_t)(*p - '0');
        if (v > 0xFFFFFFFFu) {
            return NULL;
        }
        p++;
    }
    if (p == s || (s[0] == '0' && p - s > 1)) {
        return NULL;
    }
    *out = (uint32_t)v;
    return p;
}

bool watch_clip_parse_name(const char *name, uint32_t *boot, uint32_t *id)
{
    if (name == NULL || name[0] != 'c') {
        return false;
    }
    const char *p = parse_u32(name + 1, boot);
    if (p == NULL || *p != '_') {
        return false;
    }
    p = parse_u32(p + 1, id);
    return p != NULL && strcmp(p, ".wcl") == 0;
}

size_t watch_b64(const uint8_t *in, size_t n, char *out)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;

    for (size_t i = 0; i < n; i += 3) {
        size_t left = n - i;
        uint32_t v = (uint32_t)in[i] << 16;
        if (left > 1) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        if (left > 2) {
            v |= in[i + 2];
        }
        out[o++] = A[(v >> 18) & 63];
        out[o++] = A[(v >> 12) & 63];
        out[o++] = left > 1 ? A[(v >> 6) & 63] : '=';
        out[o++] = left > 2 ? A[v & 63] : '=';
    }
    out[o] = '\0';
    return o;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '+' ? 62 : (c == '/' ? 63 : -1);
}

int watch_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap)
{
    size_t o = 0;

    if (in == NULL || n == 0 || n % 4 != 0) {
        return -1;
    }
    for (size_t i = 0; i < n; i += 4) {
        int v[4];
        size_t pad = 0;
        for (size_t k = 0; k < 4; k++) {
            char c = in[i + k];
            if (c == '=') {
                if (i + 4 != n || k < 2) {
                    return -1; /* padding only in the last group's last two places */
                }
                pad++;
                v[k] = 0;
            } else if (pad > 0 || (v[k] = b64_value(c)) < 0) {
                return -1; /* a letter after '=' or outside the alphabet */
            }
        }
        size_t take = 3 - pad;
        if (o + take > cap) {
            return -1;
        }
        uint32_t w = ((uint32_t)v[0] << 18) | ((uint32_t)v[1] << 12) | ((uint32_t)v[2] << 6) | (uint32_t)v[3];
        out[o++] = (uint8_t)(w >> 16);
        if (take > 1) {
            out[o++] = (uint8_t)(w >> 8);
        }
        if (take > 2) {
            out[o++] = (uint8_t)w;
        }
    }
    return (int)o;
}

static int16_t decode_nibble(uint8_t nib, int32_t *pred, int32_t *index)
{
    int32_t step = STEP[*index];
    int32_t diff = step >> 3;
    int32_t p;
    int32_t idx;

    if (nib & 4) {
        diff += step;
    }
    if (nib & 2) {
        diff += step >> 1;
    }
    if (nib & 1) {
        diff += step >> 2;
    }
    p = *pred + ((nib & 8) ? -diff : diff);
    *pred = p > 32767 ? 32767 : (p < -32768 ? -32768 : p);
    idx = *index + IDX[nib];
    *index = idx < 0 ? 0 : (idx > 88 ? 88 : idx);
    return (int16_t)*pred;
}

size_t watch_adpcm_decode(const uint8_t *in, size_t n, int16_t *out)
{
    int32_t pred = 0;
    int32_t index = 0;

    for (size_t i = 0; i < n; i++) {
        out[2 * i] = decode_nibble(in[i] & 0x0F, &pred, &index);
        out[2 * i + 1] = decode_nibble((uint8_t)(in[i] >> 4), &pred, &index);
    }
    return 2 * n;
}

static uint32_t isqrt32(uint32_t v)
{
    uint32_t r = 0;
    uint32_t bit = 1u << 30;

    while (bit > v) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

uint8_t watch_level(const int16_t *pcm, size_t n)
{
    uint64_t sum = 0;

    if (n == 0) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        sum += (uint64_t)((int32_t)pcm[i] * (int32_t)pcm[i]);
    }
    uint32_t rms = isqrt32((uint32_t)(sum / n));
    uint32_t level = isqrt32(rms) * 4; /* rms 1000 -> 124, rms 4000 -> 252 */
    return level > 255 ? 255 : (uint8_t)level;
}

watch_clip_state_t watch_clip_classify(const uint8_t *raw, size_t len, watch_clip_hdr_t *h)
{
    if (raw == NULL || len < WATCH_CLIP_HEADER_LEN) {
        return WATCH_CLIP_UNFINISHED;
    }
    if (watch_clip_unpack(raw, h)) {
        return WATCH_CLIP_FINISHED;
    }
    for (size_t i = 0; i < WATCH_CLIP_HEADER_LEN; i++) {
        if (raw[i] != 0) {
            return WATCH_CLIP_UNREADABLE;
        }
    }
    return WATCH_CLIP_UNFINISHED;
}

/* ---- 0.6.4: the verdict on a hold ---- */

watch_hold_verdict_t watch_hold_verdict(const watch_hold_t *h)
{
    if (h->end == WATCH_HOLD_END_FULL || h->end == WATCH_HOLD_END_STORAGE) {
        return WATCH_HOLD_OTHER;
    }
    bool mic_failed = h->end == WATCH_HOLD_END_OPEN || h->end == WATCH_HOLD_END_MIC;
    if (h->kept == 0) {
        return mic_failed ? WATCH_HOLD_MIC : WATCH_HOLD_SHORT;
    }
    if (mic_failed) {
        return WATCH_HOLD_LOST;
    }
    /* The mic was open listen_ms, so about listen_ms of audio should exist. Under half = audio was lost on the way
     * (a starved or blocked audio task, a slow I2S clock): she must know, the clip is not what she said. (A kept
     * clip has at least 0.6 s of audio, so this can only say "lost" for a hold that listened longer than 1.2 s.) */
    uint64_t audio_ms = (uint64_t)h->samples * 1000u / WATCH_CLIP_RATE;
    if (audio_ms * 2u < h->listen_ms) {
        return WATCH_HOLD_LOST;
    }
    return WATCH_HOLD_FINE;
}

const char *watch_hold_end_name(uint8_t end)
{
    static const char *const NAMES[WATCH_HOLD_END_COUNT] = {"rel", "gone", "open", "mic", "full", "store"};

    return end < WATCH_HOLD_END_COUNT ? NAMES[end] : "?";
}
