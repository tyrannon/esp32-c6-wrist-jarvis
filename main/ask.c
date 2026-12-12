#include "ask.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "watch_audio.h"
#include "watch_sound.h"

static const char *TAG = "watch";

#define PLAYER_STACK 4096
#define PLAYER_PRIORITY 5 /* with the capture's writer and its tone task: below the microphone (6), above the link (3) */
#define TEST_TONE_RECORD 240 /* TEST PLAY feeds its tone in records of this many samples */

/* The one session. s_mux guards s_sess, s_text and s_text_seq; nothing waits (a ring wait, a codec write) while it is held. */
static SemaphoreHandle_t s_mux;
static wa_sess_t s_sess;
static char s_text[WA_TEXT_MAX + 1];
static uint32_t s_text_seq;

/* LVGL task only */
static wa_gest_t s_gest;
static bool s_gest_want;
static uint32_t s_ask_seq0; /* capture's ask_saved_seq when this ask began */

/* shared (atomics) */
static atomic_bool s_want;       /* the gesture: record */
static atomic_bool s_owns;       /* the gesture owns the touch */
static atomic_bool s_real;       /* a real finger is on the core */
static atomic_bool s_sim_on;     /* TEST ASK is holding the core ... */
static atomic_uint s_sim_until;  /* ... until this uptime (ms) */
static atomic_bool s_env_voice;  /* her Settings: Voice replies */
static atomic_bool s_env_night;
static atomic_bool s_env_quiet;
static atomic_bool s_clip_voice; /* the awaited ask's clip said voice=1 */

/* the voice: the ring (16 KB, static, once), its stream, and the player */
static int16_t s_ring_buf[WAU_RING_SAMPLES];
static wau_ring_t s_ring;
static wau_stream_t s_stream;        /* the producer's (link or Wi-Fi task, or the test feeder) */
static atomic_bool s_stream_open;    /* a stream is being played (the player runs it) */
static atomic_bool s_stream_ended;   /* AUDEND or player exit: refuse further records */
static atomic_bool s_stream_stop;    /* stop at once; later lines of this answer are dropped */
static atomic_bool s_stream_test;    /* WATCH1 TEST PLAY's tone: Settings, night and quiet do not apply */
static atomic_bool s_playing;        /* the speaker is ours and audio is going out */
static TaskHandle_t s_player;
static uint32_t s_aud_refused;       /* lines of an answer nobody asked for, or no longer wanted (a count, for the log) */

/* link / Wi-Fi task only (one line at a time under link.c's s_proto) */
static wa_msg_t s_msg;
static uint8_t s_raw[WAU_REC_BYTES_MAX];
static int16_t s_pcm[2 * WAU_REC_BYTES_MAX];

/* player task only */
static int16_t s_mono[WAU_CHUNK];
static int16_t s_stereo[2 * WAU_CHUNK];

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void lock(void)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_mux);
}

static void wake_player(void)
{
    if (s_player != NULL) {
        xTaskNotifyGive(s_player);
    }
}

/* ---- the gates ---- */

static bool gate_ok(bool test)
{
    wa_gate_t g = {
        .voice_on = atomic_load(&s_env_voice),
        .voice_clip = atomic_load(&s_clip_voice),
        .night = atomic_load(&s_env_night),
        .quiet = atomic_load(&s_env_quiet),
        .mic_open = capture_mic_open(),
        .hold_on = capture_wanted() || atomic_load(&s_want),
        .test = test,
    };

    return wa_play_ok(&g);
}

static void stream_stop(void)
{
    atomic_store(&s_stream_stop, true);
    wake_player();
}

/* ---- the player ---- */

static void delay_ms(uint32_t ms, void *ctx)
{
    (void)ctx;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

/* The answer is still wanted: its card is on (or it is the test tone). */
static bool stream_wanted(bool test)
{
    if (test) {
        return true;
    }
    lock();
    bool on = s_sess.phase == WA_ANSWER || s_sess.phase == WA_PLAYING;
    unlock();
    return on;
}

static void set_playing(bool on)
{
    atomic_store(&s_playing, on);
    lock();
    wa_sess_play(&s_sess, now_ms(), on);
    unlock();
}

/* One stream, from its first record to its end. Everything about WHEN it may go on is a pure function (wa_play_ok,
 * wap_step); this loop only moves samples. A new hold, the mic, a dismissed card or a changed setting end it within
 * one chunk (11.6 ms): it writes nothing more and closes the speaker. */
static void play_stream(void)
{
    wap_t p;
    bool spk = false;
    wap_act_t act = WAP_WAIT;
    bool test = atomic_load(&s_stream_test);
    uint32_t t0 = 0;
    uint32_t frames = 0;
    bool retrying = false;
    uint32_t retry_start = 0;

    wap_init(&p);
    for (;;) {
        if (atomic_load(&s_stream_stop) || !stream_wanted(test) || !gate_ok(test)) {
            break;
        }
        bool ended = atomic_load(&s_stream_ended); /* before the count: everything written before AUDEND is then in it */
        size_t avail = wau_ring_avail(&s_ring);
        size_t take, pad;

        if (!spk && (avail >= WAU_OPEN_SAMPLES || (ended && avail > 0))) {
            if (!capture_spk_begin()) {
                /* the mic is open or wanted (the gate above will say so), or a capture tone (about 120 ms) has the
                 * speaker: look again for a moment; the ring has room for it (0.5 s) */
                if (!retrying) {
                    retrying = true;
                    retry_start = now_ms();
                }
                /* A record notification may wake us early. Count elapsed time, not wakes. */
                if (!wau_spk_retry(now_ms() - retry_start)) {
                    break;
                }
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WAU_SPK_RETRY_STEP_MS));
                continue;
            }
            spk = true;
            t0 = now_ms();
            set_playing(true);
        }
        act = wap_step(&p, avail, ended, &take, &pad);
        if (act == WAP_WAIT) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
            continue;
        }
        if (act == WAP_FINISH) {
            break;
        }
        if (act == WAP_ABORT) {
            ESP_LOGW(TAG, "ask audio: stopped, the audio was late for %u ms in all", (unsigned)(p.underrun * 1000u / WATCH_CLIP_RATE));
            break;
        }
        size_t got = take > 0 ? wau_ring_read(&s_ring, s_mono, take) : 0; /* a lost race reads 0: a chunk of silence */
        for (size_t i = 0; i < WAU_CHUNK; i++) {
            int16_t v = i < got ? s_mono[i] : 0;
            s_stereo[2 * i] = v;
            s_stereo[2 * i + 1] = v;
        }
        if (!capture_spk_write(s_stereo, WAU_CHUNK)) {
            break;
        }
        frames += WAU_CHUNK;
    }
    bool finished = act == WAP_FINISH;
    if (wap_mark_ended_on_exit(act)) {
        atomic_store(&s_stream_ended, true);
    }
    if (spk) {
        if (finished) { /* the tail: silence into the TX DMA, then wait for it to drain before the PA goes off */
            memset(s_stereo, 0, sizeof(s_stereo));
            capture_spk_write(s_stereo, WAU_CHUNK);
            uint32_t need_ms = (uint32_t)((uint64_t)frames * 1000u / WATCH_CLIP_RATE) + 35u;
            uint32_t took_ms = now_ms() - t0;
            while (took_ms < need_ms && !capture_wanted()) { /* in slices: a hold (the mic waits for us) ends it */
                vTaskDelay(pdMS_TO_TICKS(need_ms - took_ms < 10u ? need_ms - took_ms : 10u));
                took_ms = now_ms() - t0;
            }
        }
        capture_spk_end();
        set_playing(false);
    }
    ESP_LOGI(TAG, "ask audio: %s frames=%u good=%u bad=%u missing=%u dropped=%u underrun=%u refused=%u",
             finished ? "played" : "stopped", (unsigned)frames, (unsigned)s_stream.good, (unsigned)s_stream.bad,
             (unsigned)s_stream.missing, (unsigned)atomic_load(&s_ring.dropped), (unsigned)p.underrun,
             (unsigned)s_aud_refused);
    wau_ring_clear(&s_ring);
    atomic_store(&s_stream_open, false);
}

static void player_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!atomic_load(&s_stream_open)) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            continue;
        }
        play_stream();
    }
}

void ask_init(void)
{
    s_mux = xSemaphoreCreateMutex();
    wa_sess_init(&s_sess);
    wa_gest_init(&s_gest);
    wau_ring_init(&s_ring, s_ring_buf, WAU_RING_SAMPLES);
}

void ask_start(void)
{
    xTaskCreate(player_task, "ask_play", PLAYER_STACK, NULL, PLAYER_PRIORITY, &s_player);
}

/* ---- the screen's side ---- */

bool ask_gesture_step(const wa_gin_t *in, const capture_view_t *cap)
{
    uint32_t now = now_ms();
    bool want = wa_gest_step(&s_gest, in, now);

    atomic_store(&s_real, in->real);
    atomic_store(&s_owns, wa_gest_owns_touch(&s_gest));
    if (want && !s_gest_want) { /* the ask begins: whatever was shown or spoken is over */
        s_ask_seq0 = cap->ask_saved_seq;
        lock();
        wa_sess_hold_start(&s_sess, now, wa_gest_test(&s_gest));
        unlock();
        stream_stop();
        ESP_LOGI(TAG, "ask: begins test=%d", wa_gest_test(&s_gest) ? 1 : 0);
    } else if (!want && s_gest_want) {
        lock();
        wa_sess_hold_end(&s_sess, now);
        unlock();
    }
    s_gest_want = want;
    atomic_store(&s_want, want);
    return want;
}

bool ask_gesture_owns_touch(void)
{
    return atomic_load(&s_owns);
}

void ask_tick(const capture_view_t *cap, bool link_busy)
{
    uint32_t now = now_ms();
    char id[WA_ID_MAX + 1] = "";
    bool live;

    lock();
    if (s_sess.phase == WA_HOLDING && s_sess.released) {
        bool saved = cap->ask_saved_seq != s_ask_seq0;
        bool voice = (cap->ask_flags & WATCH_CLIP_F_VOICE) != 0;

        if (saved) {
            wa_ask_id(cap->ask_boot, cap->ask_id, cap->ask_crc, id);
        }
        wa_settle_t r = wa_sess_settle(&s_sess, now, cap->busy || cap->listening, saved, id, voice);
        if (r == WA_SETTLE_THINK) {
            atomic_store(&s_clip_voice, voice);
            ESP_LOGI(TAG, "ask: clip saved, waiting for the answer voice=%d", voice ? 1 : 0);
        } else if (r == WA_SETTLE_NONE) {
            ESP_LOGI(TAG, "ask: no clip came of it");
        }
    }
    wa_phase_t before = s_sess.phase;
    wa_sess_tick(&s_sess, now, link_busy);
    if (before == WA_THINKING && s_sess.phase == WA_IDLE) {
        ESP_LOGW(TAG, "ask: no answer");
    }
    live = s_sess.phase == WA_ANSWER || s_sess.phase == WA_PLAYING;
    unlock();
    if (!live && atomic_load(&s_stream_open) && !atomic_load(&s_stream_test)) {
        stream_stop(); /* the card is gone (time, a tap, a new ask): so is its voice */
    }
}

void ask_get_view(ask_view_t *out)
{
    lock();
    out->view = wa_sess_view(&s_sess);
    out->text_seq = s_text_seq;
    unlock();
}

void ask_copy_text(char *buf, size_t cap)
{
    if (cap == 0) {
        return;
    }
    lock();
    strncpy(buf, s_text, cap - 1);
    buf[cap - 1] = '\0';
    unlock();
}

void ask_dismiss(void)
{
    lock();
    wa_sess_dismiss(&s_sess, now_ms());
    unlock();
    stream_stop();
}

/* ---- the main task's side ---- */

bool ask_want(void)
{
    return atomic_load(&s_want);
}

bool ask_sim_live(void)
{
    if (!atomic_load(&s_sim_on)) {
        return false;
    }
    if ((int32_t)(now_ms() - atomic_load(&s_sim_until)) >= 0) {
        atomic_store(&s_sim_on, false);
        return false;
    }
    return true;
}

bool ask_real_down(void)
{
    return atomic_load(&s_real);
}

bool ask_attention(void)
{
    lock();
    bool on = s_sess.phase != WA_IDLE || s_sess.noans;
    unlock();
    return on;
}

void ask_set_env(bool voice_on, bool night, bool quiet)
{
    atomic_store(&s_env_voice, voice_on);
    atomic_store(&s_env_night, night);
    atomic_store(&s_env_quiet, quiet);
}

/* ---- the lines ---- */

static void handle_ans(const wa_msg_t *m)
{
    bool ok;

    lock();
    ok = wa_sess_ans(&s_sess, now_ms(), m->id);
    if (ok) {
        memcpy(s_text, m->text, strlen(m->text) + 1);
        s_text_seq++;
    }
    unlock();
    if (ok) { /* a new answer: its voice starts clean (the text itself is never logged) */
        wau_stream_init(&s_stream);
        atomic_store(&s_stream_ended, false);
        atomic_store(&s_stream_stop, false);
        atomic_store(&s_stream_test, false);
        ESP_LOGI(TAG, "ask: answer, %u characters", (unsigned)strlen(m->text));
    } else {
        s_aud_refused++;
        ESP_LOGW(TAG, "ask: an answer nobody is waiting for was dropped");
    }
}

static void put_silence(uint32_t samples)
{
    static const int16_t zero[256] = {0}; /* (not s_pcm: the record's decoded audio is waiting in it) */

    while (samples > 0) {
        uint32_t n = samples < 256u ? samples : 256u;

        wau_ring_put(&s_ring, zero, n, delay_ms, NULL);
        samples -= n;
    }
}

static void handle_aud(const wa_msg_t *m)
{
    uint32_t samples = 0;

    lock();
    bool open = wa_sess_aud_open(&s_sess, now_ms(), m->id);
    unlock();
    if (!open || atomic_load(&s_stream_stop) || atomic_load(&s_stream_ended)) {
        s_aud_refused++; /* not asked for, or stopped, or already ended: dropped at once (never a wait) */
        return;
    }
    if (!gate_ok(false)) {
        if (atomic_load(&s_stream_open)) {
            ESP_LOGI(TAG, "ask audio: a gate closed, the voice stops");
        }
        stream_stop(); /* Settings, night, quiet, the mic, a new hold: this answer is not spoken */
        return;
    }
    bool first = !atomic_load(&s_stream_open);
    wau_rec_t rec = wau_decode_record(m->b64, m->b64_len, m->crc, s_raw, s_pcm, &samples);
    wau_plan_t plan = wau_stream_plan(&s_stream, m->n, m->of, rec, samples, s_raw, rec == WAU_REC_OK ? samples / 2u : 0u);

    lock();
    bool accepted = wa_sess_aud_accept(&s_sess, now_ms(), m->id, atomic_load(&s_stream_stop),
                                       atomic_load(&s_stream_ended), plan.take);
    unlock();
    if (!accepted) {
        return;
    }
    if (first) { /* the first record opens the stream (wau_stream_init was done by the answer) */
        wau_ring_clear(&s_ring);
        atomic_store(&s_ring.dropped, 0);
        atomic_store(&s_stream_open, true);
    }
    if (plan.gap_silence > 0) {
        put_silence(plan.gap_silence); /* records that never came: as much silence as they would have been */
    }
    if (plan.audio) {
        wau_ring_put(&s_ring, s_pcm, plan.count, delay_ms, NULL);
    } else {
        put_silence(plan.count); /* a record that did not check out: silence, never noise */
    }
    wake_player();
}

static void handle_audend(const wa_msg_t *m)
{
    lock();
    bool open = wa_sess_aud_open(&s_sess, now_ms(), m->id);
    unlock();
    if (!open || !atomic_load(&s_stream_open) || atomic_load(&s_stream_ended)) {
        return;
    }
    bool whole = wau_stream_complete(&s_stream, m->n, m->smp, m->crc);

    atomic_store(&s_stream_ended, true);
    wake_player();
    ESP_LOGI(TAG, "ask audio: end, whole=%d", whole ? 1 : 0);
}

bool ask_handle_line(const char *line)
{
    wa_line_t kind = wa_parse(line, &s_msg);

    switch (kind) {
    case WA_L_NONE:
        return false;
    case WA_L_ANS:
        handle_ans(&s_msg);
        break;
    case WA_L_AUD:
        handle_aud(&s_msg);
        break;
    case WA_L_AUDEND:
        handle_audend(&s_msg);
        break;
    default: /* WA_L_BAD: ours, malformed, ignored */
        s_aud_refused++;
        break;
    }
    return true;
}

void ask_clip_acked(const watch_clip_hdr_t *hdr)
{
    char id[WA_ID_MAX + 1];

    if ((hdr->flags & WATCH_CLIP_F_ASK) == 0) {
        return;
    }
    wa_ask_id(hdr->boot, hdr->id, hdr->crc, id);
    lock();
    wa_sess_acked(&s_sess, id);
    unlock();
}

void ask_sync_end(void)
{
    lock();
    wa_sess_sync_end(&s_sess, now_ms());
    unlock();
}

bool ask_stream_wants_hold(void)
{
    uint32_t now = now_ms();

    lock();
    bool coming = wa_sess_aud_expected(&s_sess, now); /* round 2: a text-only answer lets go after WA_AUD_FIRST_MS */
    unlock();
    return coming && !atomic_load(&s_stream_ended) && !atomic_load(&s_stream_stop) && !atomic_load(&s_stream_test);
}

uint32_t ask_keep_open_ms(void)
{
    lock();
    uint32_t ms = wa_sess_keep_open_ms(&s_sess, now_ms());
    unlock();
    return ms;
}

/* ---- USB test mode ---- */

bool ask_test_hold(uint32_t ms)
{
    uint32_t now = now_ms();

    if (ask_sim_live() || atomic_load(&s_owns) || atomic_load(&s_want)) {
        return false;
    }
    lock();
    bool idle = s_sess.phase == WA_IDLE;
    unlock();
    if (!idle) {
        return false;
    }
    atomic_store(&s_sim_until, now + ms);
    atomic_store(&s_sim_on, true);
    return true;
}

bool ask_test_play(void)
{
    static int16_t tone[2 * TEST_TONE_RECORD];
    size_t total = watch_sound_frames(WATCH_SOUND_TESTPLAY);
    uint32_t of = (uint32_t)((total + TEST_TONE_RECORD - 1) / TEST_TONE_RECORD);

    lock();
    bool idle = wa_test_play_ok(s_sess.phase, atomic_load(&s_stream_open), atomic_load(&s_playing));
    unlock();
    if (!idle || !gate_ok(true)) { /* never over an ask's answer (or the stream it is waiting for) */
        return false;
    }
    atomic_store(&s_stream_test, true);
    atomic_store(&s_stream_ended, false);
    atomic_store(&s_stream_stop, false);
    wau_stream_init(&s_stream);
    wau_ring_clear(&s_ring);
    atomic_store(&s_ring.dropped, 0);
    atomic_store(&s_stream_open, true);
    wake_player();
    for (uint32_t rec = 1; rec <= of; rec++) { /* the same plan and the same ring as an answer's records */
        size_t off = (size_t)(rec - 1) * TEST_TONE_RECORD;
        size_t n = watch_sound_render(WATCH_SOUND_TESTPLAY, off, tone, TEST_TONE_RECORD);

        if (atomic_load(&s_stream_stop) || !gate_ok(true)) {
            stream_stop();
            return true; /* the tone was started; a hold or the mic cut it short */
        }
        for (size_t i = 0; i < n; i++) {
            s_pcm[i] = tone[2 * i];
        }
        wau_plan_t plan = wau_stream_plan(&s_stream, rec, of, WAU_REC_OK, (uint32_t)n, NULL, 0);
        if (plan.take) {
            wau_ring_put(&s_ring, s_pcm, plan.count, delay_ms, NULL);
        }
        wake_player();
    }
    atomic_store(&s_stream_ended, true);
    wake_player();
    return true;
}

const char *ask_state_word(void)
{
    if (atomic_load(&s_playing)) {
        return "playing";
    }
    lock();
    const char *word = wa_phase_word(s_sess.phase);
    unlock();
    return word;
}
