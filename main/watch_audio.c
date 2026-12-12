#include "watch_audio.h"

#include <string.h>

/* ---- the ring ---- */

void wau_ring_init(wau_ring_t *r, int16_t *buf, size_t samples)
{
    r->buf = buf;
    r->mask = (uint32_t)samples - 1u; /* samples is a power of two (WAU_RING_SAMPLES) */
    atomic_store(&r->head, 0u);
    atomic_store(&r->tail, 0u);
    atomic_store(&r->dropped, 0u);
}

size_t wau_ring_avail(const wau_ring_t *r)
{
    /* tail first: both only grow, so a head read after it can only make the answer larger than the truth by what
     * the producer wrote in between (never negative, never more than the ring holds once clamped) */
    uint32_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    uint32_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    uint32_t n = head - tail;

    return n > r->mask + 1u ? (size_t)r->mask + 1u : (size_t)n;
}

size_t wau_ring_free(const wau_ring_t *r)
{
    return (size_t)r->mask + 1u - wau_ring_avail(r);
}

size_t wau_ring_write(wau_ring_t *r, const int16_t *src, size_t n)
{
    uint32_t head = atomic_load_explicit(&r->head, memory_order_relaxed); /* ours */
    size_t room = wau_ring_free(r);

    if (n > room) {
        n = room;
    }
    for (size_t i = 0; i < n; i++) {
        r->buf[(head + (uint32_t)i) & r->mask] = src[i];
    }
    atomic_store_explicit(&r->head, head + (uint32_t)n, memory_order_release); /* the samples first, then the head */
    return n;
}

size_t wau_ring_drop(wau_ring_t *r, size_t n)
{
    for (;;) {
        uint32_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
        uint32_t head = atomic_load_explicit(&r->head, memory_order_acquire);
        size_t have = head - tail;
        size_t d = n < have ? n : have;

        if (d == 0) {
            return 0;
        }
        if (atomic_compare_exchange_weak(&r->tail, &tail, tail + (uint32_t)d)) {
            atomic_fetch_add(&r->dropped, (unsigned)d);
            return d;
        }
    }
}

size_t wau_ring_read(wau_ring_t *r, int16_t *dst, size_t max)
{
    for (int attempt = 0; attempt < 4; attempt++) {
        uint32_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
        uint32_t head = atomic_load_explicit(&r->head, memory_order_acquire);
        size_t have = head - tail;
        size_t n = max < have ? max : have;

        if (n == 0) {
            return 0;
        }
        for (size_t i = 0; i < n; i++) {
            dst[i] = r->buf[(tail + (uint32_t)i) & r->mask];
        }
        /* The copy counts only if the producer did not drop these very samples (and write over them) meanwhile. */
        if (atomic_compare_exchange_strong(&r->tail, &tail, tail + (uint32_t)n)) {
            return n;
        }
    }
    return 0;
}

void wau_ring_clear(wau_ring_t *r)
{
    for (;;) {
        uint32_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
        uint32_t head = atomic_load_explicit(&r->head, memory_order_acquire);

        if (atomic_compare_exchange_weak(&r->tail, &tail, head)) {
            return;
        }
    }
}

size_t wau_ring_put(wau_ring_t *r, const int16_t *src, size_t n, wau_delay_fn delay, void *ctx)
{
    size_t dropped = 0;
    uint32_t waited = 0;
    size_t cap = (size_t)r->mask + 1u;

    if (n > cap) { /* (never: a record is a few hundred samples) the part that cannot be there at all */
        dropped += n - cap;
        src += n - cap;
        n = cap;
    }
    while (n > 0) {
        size_t put = wau_ring_write(r, src, n);

        src += put;
        n -= put;
        if (n == 0) {
            break;
        }
        if (waited < WAU_WAIT_MAX_MS) {
            delay(WAU_WAIT_STEP_MS, ctx);
            waited += WAU_WAIT_STEP_MS;
            continue;
        }
        size_t d = wau_ring_drop(r, n); /* the player is not keeping up: the oldest audio goes */
        dropped += d;
        if (d == 0 && wau_ring_free(r) == 0) {
            break; /* (cannot happen: a full ring has something to drop) never loop for ever */
        }
    }
    return dropped;
}

/* ---- one record ---- */

wau_rec_t wau_decode_record(const char *b64, size_t b64_len, uint32_t crc, uint8_t *raw, int16_t *pcm,
                            uint32_t *samples)
{
    int n = watch_b64_decode(b64, b64_len, raw, WAU_REC_BYTES_MAX);

    *samples = 0;
    if (n <= 0) { /* not base64, or longer than any record is (also an empty one: nothing to play) */
        return WAU_REC_BAD_B64;
    }
    *samples = 2u * (uint32_t)n;
    if (watch_crc32(0, raw, (size_t)n) != crc) {
        return WAU_REC_BAD_CRC;
    }
    watch_adpcm_decode(raw, (size_t)n, pcm); /* a fresh {0, 0} state: every record stands alone */
    return WAU_REC_OK;
}

/* ---- the stream ---- */

void wau_stream_init(wau_stream_t *s)
{
    memset(s, 0, sizeof(*s));
    s->next = 1;
    s->last_samples = WAU_REC_SAMPLES_TYPICAL;
}

wau_plan_t wau_stream_plan(wau_stream_t *s, uint32_t n, uint32_t of, wau_rec_t rec, uint32_t samples,
                           const uint8_t *raw, size_t raw_len)
{
    wau_plan_t plan = {0};
    uint32_t gap;
    uint32_t count;

    if (s->dead || n == 0 || n > of) {
        return plan;
    }
    if (s->of == 0) {
        s->of = of; /* the first record says how many there are */
    } else if (of != s->of) {
        return plan;
    }
    if (n < s->next) {
        return plan; /* a repeat, or one that came too late */
    }
    gap = n - s->next;
    if (gap > WAU_MAX_GAP) {
        s->dead = true; /* too much is gone: not a stream worth playing */
        return plan;
    }
    count = rec == WAU_REC_BAD_B64 ? s->last_samples : samples;
    if ((uint64_t)s->samples + (uint64_t)gap * s->last_samples + count > WAU_MAX_SAMPLES) {
        s->dead = true;
        return plan;
    }
    plan.take = true;
    plan.gap_silence = gap * s->last_samples;
    plan.count = count;
    plan.audio = rec == WAU_REC_OK;
    s->missing += gap;
    s->samples += plan.gap_silence + count;
    s->next = n + 1u;
    if (plan.audio) {
        s->good++;
        s->crc = watch_crc32(s->crc, raw, raw_len);
        s->last_samples = count;
    } else {
        s->bad++;
    }
    return plan;
}

bool wau_stream_complete(const wau_stream_t *s, uint32_t n, uint32_t smp, uint32_t crc)
{
    return !s->dead && s->bad == 0 && s->missing == 0 && s->good == n && s->of == n && s->samples == smp &&
           s->crc == crc && s->next == n + 1u;
}

/* ---- the microphone and the speaker ---- */

bool wau_spk_retry(uint32_t elapsed_ms)
{
    return elapsed_ms < WAU_MIC_WAIT_MAX_MS + WAU_SPK_RETRY_STEP_MS;
}

bool wau_spk_may_open(bool want, bool mic_open, bool mic_opening)
{
    return !want && !mic_open && !mic_opening;
}

wau_mic_t wau_mic_gate(bool spk_busy, uint32_t waited_ms)
{
    if (!spk_busy) {
        return WAU_MIC_GO;
    }
    return waited_ms >= WAU_MIC_WAIT_MAX_MS ? WAU_MIC_GIVE_UP : WAU_MIC_WAIT;
}

/* ---- the player ---- */

bool wap_mark_ended_on_exit(wap_act_t last)
{
    return last != WAP_FINISH; /* only a normal drain already has AUDEND */
}

void wap_init(wap_t *p)
{
    memset(p, 0, sizeof(*p));
}

wap_act_t wap_step(wap_t *p, size_t avail, bool ended, size_t *take, size_t *pad)
{
    size_t n;

    *take = 0;
    *pad = 0;
    if (!p->started) {
        if (avail >= WAU_START_SAMPLES) {
            p->started = true;
        } else if (ended) {
            if (avail == 0) {
                return WAP_FINISH; /* an answer with no audio in it */
            }
            p->started = true;
        } else {
            return WAP_WAIT;
        }
    }
    n = avail < WAU_CHUNK ? avail : WAU_CHUNK;
    if (n == WAU_CHUNK) {
        *take = n;
        return WAP_PLAY;
    }
    if (ended) {
        if (n == 0) {
            return WAP_FINISH;
        }
        *take = n; /* the last, short chunk: the rest of it is silence */
        *pad = WAU_CHUNK - n;
        return WAP_PLAY;
    }
    p->underrun += WAU_CHUNK - (uint32_t)n; /* the audio is late: silence keeps the time, up to a budget */
    if (p->underrun >= WAU_UNDERRUN_MAX) {
        return WAP_ABORT;
    }
    *take = n;
    *pad = WAU_CHUNK - n;
    return WAP_PLAY;
}
