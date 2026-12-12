/* 0.6.4: the REAL main/capture.c (its audio task and its writer task) run on the host against a scripted microphone.
 * Time is simulated SIM_SPEED x faster than the wall clock; a mic block takes 23 simulated ms as on the watch.
 * What is checked: a normal hold; the 0.6.3 failure shape (the mic stops after ~0.65 s while she keeps holding) now
 * records the rest of the hold; a mic that stays dead says so before the release; a mic that never opens; a tap; a
 * hold whose audio arrives five times too slowly; the first block failing; and the ring of hold records.
 * A hold must never end silently without a usable clip: every scenario checks the note and the record. */
#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "bsp/esp-bsp.h"
#include "capture.h"
#include "store.h"
#include "watch_audio.h"
#include "watch_decode.h"
#include "watch_net.h"
#include "watch_proto.h"
#include "watch_sound.h"

#define SIM_SPEED 4 /* simulated ms per real ms */
#define SIM_DIR "build/simclips"

static atomic_bool s_boot_down;

bool capture_boot_down(void)
{
    return atomic_load(&s_boot_down);
}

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

/* ---- simulated time ---- */

static int64_t real_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int64_t s_t0;

int64_t esp_timer_get_time(void)
{
    return (real_us() - s_t0) * SIM_SPEED + 5000000; /* an uptime of 5 s when the test starts */
}

static void sim_sleep_ms(uint32_t ms)
{
    usleep((useconds_t)((uint64_t)ms * 1000 / SIM_SPEED));
}

void vTaskDelay(TickType_t t)
{
    sim_sleep_ms(t);
}

/* ---- FreeRTOS: tasks, one notification, one queue type ---- */

struct sim_task {
    pthread_t thread;
    void (*fn)(void *);
    void *arg;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned notified;
};

static _Thread_local struct sim_task *t_self;

static void *task_main(void *arg)
{
    t_self = arg;
    t_self->fn(t_self->arg);
    return NULL;
}

int xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned prio, TaskHandle_t *out)
{
    struct sim_task *t = calloc(1, sizeof(*t));

    (void)name;
    (void)stack;
    (void)prio;
    t->fn = fn;
    t->arg = arg;
    pthread_mutex_init(&t->mu, NULL);
    pthread_cond_init(&t->cv, NULL);
    if (out != NULL) {
        *out = t;
    }
    pthread_create(&t->thread, NULL, task_main, t);
    pthread_detach(t->thread);
    return 1;
}

static void deadline_after(struct timespec *ts, uint32_t sim_ms)
{
    clock_gettime(CLOCK_REALTIME, ts);
    uint64_t ns = (uint64_t)ts->tv_nsec + (uint64_t)sim_ms * 1000000u / SIM_SPEED;
    ts->tv_sec += (time_t)(ns / 1000000000u);
    ts->tv_nsec = (long)(ns % 1000000000u);
}

uint32_t ulTaskNotifyTake(int clear, TickType_t t)
{
    struct timespec ts;
    struct sim_task *me = t_self;

    (void)clear;
    deadline_after(&ts, t);
    pthread_mutex_lock(&me->mu);
    while (me->notified == 0) {
        if (pthread_cond_timedwait(&me->cv, &me->mu, &ts) != 0) {
            break;
        }
    }
    uint32_t n = me->notified;
    me->notified = 0;
    pthread_mutex_unlock(&me->mu);
    return n;
}

void xTaskNotifyGive(TaskHandle_t t)
{
    pthread_mutex_lock(&t->mu);
    t->notified++;
    pthread_cond_signal(&t->cv);
    pthread_mutex_unlock(&t->mu);
}

struct sim_queue {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned cap, size, head, count;
    uint8_t *items;
};

QueueHandle_t xQueueCreate(unsigned n, unsigned size)
{
    struct sim_queue *q = calloc(1, sizeof(*q));

    pthread_mutex_init(&q->mu, NULL);
    pthread_cond_init(&q->cv, NULL);
    q->cap = n;
    q->size = size;
    q->items = calloc(n, size);
    return q;
}

int xQueueSend(QueueHandle_t q, const void *item, TickType_t t)
{
    (void)t; /* capture.c always waits for ever */
    pthread_mutex_lock(&q->mu);
    while (q->count == q->cap) {
        pthread_cond_wait(&q->cv, &q->mu);
    }
    memcpy(q->items + (size_t)((q->head + q->count) % q->cap) * q->size, item, q->size);
    q->count++;
    pthread_cond_broadcast(&q->cv);
    pthread_mutex_unlock(&q->mu);
    return pdTRUE;
}

int xQueueReceive(QueueHandle_t q, void *item, TickType_t t)
{
    (void)t;
    pthread_mutex_lock(&q->mu);
    while (q->count == 0) {
        pthread_cond_wait(&q->cv, &q->mu);
    }
    memcpy(item, q->items + (size_t)q->head * q->size, q->size);
    q->head = (q->head + 1) % q->cap;
    q->count--;
    pthread_cond_broadcast(&q->cv);
    pthread_mutex_unlock(&q->mu);
    return pdTRUE;
}

static pthread_mutex_t s_crit = PTHREAD_MUTEX_INITIALIZER;

void portENTER_CRITICAL(portMUX_TYPE *m)
{
    (void)m;
    pthread_mutex_lock(&s_crit);
}

void portEXIT_CRITICAL(portMUX_TYPE *m)
{
    (void)m;
    pthread_mutex_unlock(&s_crit);
}

void sim_log(char level, const char *fmt, ...)
{
    (void)level;
    (void)fmt; /* quiet: the records are checked instead */
}

/* ---- the scripted microphone ---- */

static atomic_int s_mic_open_fails;  /* 1 = esp_codec_dev_open fails */
static atomic_int s_fail_at;         /* a read fails when this many blocks were read since the open (<0 = never);
                                        the block counted is the one after the click block */
static atomic_int s_fail_for_ever;   /* 1 = once it failed, every later read and open fails too */
static atomic_int s_first_fails;     /* this many first (click) blocks fail */
static atomic_int s_block_ms = 23;   /* how long a block takes */
static atomic_int s_dead;
static atomic_int s_opens;
static atomic_bool s_is_open;
static int s_since_open; /* audio task only */
static int64_t s_next_block_us; /* audio task only: the mic's own clock (blocks come on a schedule, as from I2S) */

static void wait_block(void)
{
    int64_t now = esp_timer_get_time();

    if (s_next_block_us > now) {
        usleep((useconds_t)((s_next_block_us - now) / SIM_SPEED));
    } else if (now - s_next_block_us > 130000) {
        s_next_block_us = now - 130000; /* the DMA ring holds about 130 ms: older audio is gone */
    }
    s_next_block_us += (int64_t)atomic_load(&s_block_ms) * 1000;
}
static int s_marker;
static int s_spk_marker;
static atomic_int s_audio_init_calls;
static atomic_int s_spk_opens;
static atomic_int s_spk_closes;
static atomic_bool s_spk_is_open;
static atomic_int s_mic_opens_beside_spk; /* round 2: times the mic was opened while the speaker was open (never) */
static atomic_uint s_spk_bytes;
static atomic_uint s_spk_last_rate;
static atomic_uint s_spk_last_ch;
static atomic_uint s_spk_last_bits;
static atomic_int s_spk_last_vol;

esp_err_t bsp_audio_init(const i2s_std_config_t *c)
{
    (void)c;
    atomic_fetch_add(&s_audio_init_calls, 1);
    return ESP_OK;
}

esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void)
{
    return &s_marker;
}

esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void)
{
    return &s_spk_marker;
}

int esp_codec_dev_open(esp_codec_dev_handle_t h, esp_codec_dev_sample_info_t *fs)
{
    if (h == &s_spk_marker) {
        if (fs != NULL) {
            atomic_store(&s_spk_last_rate, fs->sample_rate);
            atomic_store(&s_spk_last_ch, fs->channel);
            atomic_store(&s_spk_last_bits, fs->bits_per_sample);
        }
        atomic_fetch_add(&s_spk_opens, 1);
        atomic_store(&s_spk_is_open, true);
        return ESP_CODEC_DEV_OK;
    }
    (void)fs;
    if (atomic_load(&s_mic_open_fails) || atomic_load(&s_dead)) {
        return -1;
    }
    if (atomic_load(&s_spk_is_open)) {
        atomic_fetch_add(&s_mic_opens_beside_spk, 1);
    }
    atomic_fetch_add(&s_opens, 1);
    atomic_store(&s_is_open, true);
    s_since_open = -1; /* the click block is number -1 */
    s_next_block_us = esp_timer_get_time() + (int64_t)atomic_load(&s_block_ms) * 1000;
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_close(esp_codec_dev_handle_t h)
{
    if (h == &s_spk_marker) {
        atomic_fetch_add(&s_spk_closes, 1);
        atomic_store(&s_spk_is_open, false);
        return ESP_CODEC_DEV_OK;
    }
    atomic_store(&s_is_open, false);
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t h, float db)
{
    (void)h;
    (void)db;
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t h, int vol)
{
    (void)h;
    atomic_store(&s_spk_last_vol, vol);
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_write(esp_codec_dev_handle_t h, void *d, int len)
{
    (void)d;
    if (h != &s_spk_marker || !atomic_load(&s_spk_is_open) || len < 0) {
        return -1;
    }
    atomic_fetch_add(&s_spk_bytes, (unsigned)len);
    return ESP_CODEC_DEV_OK;
}

int esp_codec_dev_read(esp_codec_dev_handle_t h, void *d, int len)
{
    int16_t *pcm = d;

    (void)h;
    if (!atomic_load(&s_is_open)) {
        return -3;
    }
    if (s_since_open == -1 && atomic_load(&s_first_fails) > 0) {
        atomic_fetch_sub(&s_first_fails, 1);
        return -2;
    }
    if (atomic_load(&s_dead) || (atomic_load(&s_fail_at) >= 0 && s_since_open == atomic_load(&s_fail_at))) {
        if (atomic_load(&s_fail_for_ever)) {
            atomic_store(&s_dead, 1);
        } else {
            atomic_store(&s_fail_at, -1); /* once */
        }
        sim_sleep_ms(1000); /* the I2S read's own timeout */
        return -4;          /* ESP_CODEC_DEV_DRV_ERR-like: any non-zero */
    }
    wait_block();
    for (int i = 0; i < len / 2; i++) {
        pcm[i] = (int16_t)(((i / 2) % 32 < 16) ? 6000 : -6000); /* a square "voice" on both mics */
    }
    s_since_open++;
    return ESP_CODEC_DEV_OK;
}

/* ---- the store, the clock and the radio's gate ---- */

static atomic_uint s_added;
static atomic_bool s_radio_on;
static atomic_int s_claims, s_releases;

bool store_ready(void)
{
    return true;
}

unsigned long store_free_bytes(void)
{
    return 8ul * 1024 * 1024;
}

uint32_t store_boot(void)
{
    return 1;
}

int store_offset_min(void)
{
    return 0;
}

void store_clip_path(char *buf, size_t len, uint32_t boot, uint32_t id)
{
    snprintf(buf, len, SIM_DIR "/c%lu_%lu.wcl", (unsigned long)boot, (unsigned long)id);
}

void store_set_recording(uint32_t id)
{
    (void)id;
}

void store_clip_added(void)
{
    atomic_fetch_add(&s_added, 1);
}

bool rtc_pcf85063_read(watch_time_t *out)
{
    memset(out, 0, sizeof(*out));
    return false;
}

bool wnet_mic_claim(bool (*still_wanted)(void), bool *radio_was_on)
{
    (void)still_wanted;
    atomic_fetch_add(&s_claims, 1);
    if (radio_was_on != NULL) {
        *radio_was_on = atomic_load(&s_radio_on);
    }
    return true; /* 0.6.4: at once, whatever the radio does */
}

void wnet_mic_release(void)
{
    atomic_fetch_add(&s_releases, 1);
}

/* ---- the scenarios ---- */

static void clean_dir(void)
{
    DIR *d = opendir(SIM_DIR);
    struct dirent *e;
    char path[300];

    if (d == NULL) {
        mkdir("build", 0755);
        mkdir(SIM_DIR, 0755);
        return;
    }
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] != '.') {
            snprintf(path, sizeof(path), SIM_DIR "/%s", e->d_name);
            unlink(path);
        }
    }
    closedir(d);
}

static unsigned files_left(void)
{
    DIR *d = opendir(SIM_DIR);
    struct dirent *e;
    unsigned n = 0;

    while (d != NULL && (e = readdir(d)) != NULL) {
        n += e->d_name[0] != '.';
    }
    if (d != NULL) {
        closedir(d);
    }
    return n;
}

static void mic_script(int open_fails, int fail_at, int for_ever, int first_fails, int block_ms)
{
    atomic_store(&s_mic_open_fails, open_fails);
    atomic_store(&s_fail_at, fail_at);
    atomic_store(&s_fail_for_ever, for_ever);
    atomic_store(&s_first_fails, first_fails);
    atomic_store(&s_block_ms, block_ms);
    atomic_store(&s_dead, 0);
}

static uint32_t s_last_seq;

/* The newest hold's record, once the audio task has written it (waits up to 3 simulated seconds). */
static bool newest_hold(watch_hold_t *h)
{
    for (int i = 0; i < 300; i++) {
        if (capture_holds_since(s_last_seq, h, 1) == 1) {
            s_last_seq = h->seq;
            if (getenv("SIM_SHOW") != NULL) {
                char line[WATCH_REPLY_MAX];
                watch_proto_hold(line, sizeof(line), h);
                printf("  %s\n", line);
            }
            return true;
        }
        sim_sleep_ms(10);
    }
    memset(h, 0, sizeof(*h));
    return false;
}

static void settle(void)
{
    capture_view_t v;

    for (int i = 0; i < 400; i++) { /* the writer finishes its files */
        capture_get_view(&v);
        if (!v.busy) {
            return;
        }
        sim_sleep_ms(10);
    }
}

/* Hold for hold_ms. *mid (if not NULL) is the view 300 simulated ms in. */
static void hold(uint32_t hold_ms, capture_view_t *mid)
{
    capture_set_want(true);
    if (mid != NULL && hold_ms > 300) {
        sim_sleep_ms(300);
        capture_get_view(mid);
        sim_sleep_ms(hold_ms - 300);
    } else {
        sim_sleep_ms(hold_ms);
    }
    capture_set_want(false);
}

#define MS_OF(samples) ((uint32_t)((uint64_t)(samples) * 1000u / WATCH_CLIP_RATE))

static void test_normal_hold(void)
{
    capture_view_t before, mid, after;
    watch_hold_t h;
    char line[WATCH_REPLY_MAX];

    clean_dir();
    mic_script(0, -1, 0, 0, 23);
    capture_get_view(&before);
    atomic_store(&s_radio_on, true); /* a sync was running when she pressed: the mic still opens at once */
    hold(2000, &mid);
    atomic_store(&s_radio_on, false);
    CHECK(mid.listening && mid.busy); /* "I'm listening" 300 ms in: the mic is open and its first block came */
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_RELEASE && h.retries == 0 && h.err == 0 && h.radio == 1);
    CHECK(h.wait_ms <= 120);                                 /* button -> listening: the open and one block */
    CHECK(MS_OF(h.samples) >= 1500 && MS_OF(h.samples) <= 2100 && h.kept == h.samples);
    CHECK(h.samples == h.reads * 256u && h.peak > 0);
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_FINE);
    CHECK(after.saved_seq == before.saved_seq + 1 && after.saved_samples == h.samples);
    CHECK(after.note_seq == before.note_seq); /* nothing to say: "Got it" says it */
    CHECK(files_left() == 1 && !after.listening);
    CHECK(watch_proto_hold(line, sizeof(line), &h) < (int)sizeof(line) && strstr(line, "end=rel") != NULL);
    CHECK(atomic_load(&s_claims) == atomic_load(&s_releases));
}

/* 12-05, 16:33..18:31: every note was a 0.60..0.74 s stub although she held for seconds. If the mic's read fails
 * 28 blocks in (0.65 s) the 0.6.3 code saved that stub and then waited for the release. Now the rest is recorded. */
static void test_mic_stops_once_mid_hold(void)
{
    capture_view_t before, after;
    watch_hold_t h;

    clean_dir();
    mic_script(0, 28, 0, 0, 23);
    capture_get_view(&before);
    hold(5000, NULL);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_RELEASE && h.retries == 1 && h.err != 0);
    CHECK(h.read_max_ms >= 900); /* the read that timed out is in the record */
    /* 0.65 s before the stop + what came after the 1 s timeout and the re-open: well over 3 s of her 5 s */
    CHECK(MS_OF(h.kept) >= 3000 && MS_OF(h.kept) <= 4200);
    CHECK(after.saved_seq == before.saved_seq + 2 && files_left() == 2); /* the stub AND the rest */
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_FINE && after.note_seq == before.note_seq);
}

static void test_mic_dies_mid_hold(void)
{
    capture_view_t before, during, after;
    watch_hold_t h;

    clean_dir();
    mic_script(0, 28, 1, 0, 23);
    capture_get_view(&before);
    capture_set_want(true);
    CHECK(newest_hold(&h)); /* the record (and the words on screen) come while she is STILL holding */
    capture_get_view(&during);
    CHECK(capture_wanted() && !during.listening);
    CHECK(during.note_seq == before.note_seq + 1 && during.note == CAPTURE_NOTE_LOST);
    capture_set_want(false);
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_MIC && h.retries == 3 && h.err != 0);
    CHECK(h.kept == 28u * 256u && watch_hold_verdict(&h) == WATCH_HOLD_LOST);
    CHECK(after.saved_seq == before.saved_seq + 1 && files_left() == 1); /* the 0.65 s that did arrive is kept */
    CHECK(after.note_seq == before.note_seq + 1);
    mic_script(0, -1, 0, 0, 23);
}

static void test_mic_never_opens(void)
{
    capture_view_t before, mid, after;
    watch_hold_t h;

    clean_dir();
    mic_script(1, -1, 0, 0, 23);
    capture_get_view(&before);
    hold(1500, &mid);
    CHECK(!mid.listening); /* never "I'm listening" without an open mic */
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_OPEN && h.samples == 0 && h.retries == 3);
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_MIC);
    CHECK(after.note_seq == before.note_seq + 1 && after.note == CAPTURE_NOTE_MIC);
    CHECK(after.saved_seq == before.saved_seq && files_left() == 0);
    mic_script(0, -1, 0, 0, 23);
}

static void test_first_block_fails_once(void)
{
    capture_view_t before, after;
    watch_hold_t h;

    clean_dir();
    mic_script(0, -1, 0, 1, 23);
    capture_get_view(&before);
    hold(2000, NULL);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_RELEASE && h.retries == 1 && MS_OF(h.kept) >= 1400);
    CHECK(after.saved_seq == before.saved_seq + 1 && after.note_seq == before.note_seq);
}

static void test_tap_is_said(void)
{
    capture_view_t before, after;
    watch_hold_t h;

    clean_dir();
    mic_script(0, -1, 0, 0, 23);
    capture_get_view(&before);
    hold(250, NULL);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_RELEASE && h.kept == 0 && watch_hold_verdict(&h) == WATCH_HOLD_SHORT);
    CHECK(after.saved_seq == before.saved_seq && files_left() == 0);
    CHECK(after.note_seq == before.note_seq + 1 && after.note == CAPTURE_NOTE_SHORT); /* never silent */
}

/* Audio that arrives five times too slowly (a starved audio task, a slow I2S clock): a 4 s hold makes a 0.8 s clip.
 * It is kept, and she is told it is not what she said. */
static void test_slow_audio_is_said(void)
{
    capture_view_t before, after;
    watch_hold_t h;

    clean_dir();
    mic_script(0, -1, 0, 0, 115);
    capture_get_view(&before);
    hold(4000, NULL);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_RELEASE && h.listen_ms >= 3500 && MS_OF(h.samples) < 1100 && h.kept == h.samples);
    CHECK(h.read_max_ms >= 100 && watch_hold_verdict(&h) == WATCH_HOLD_LOST);
    CHECK(after.saved_seq == before.saved_seq + 1);
    CHECK(after.note_seq == before.note_seq + 1 && after.note == CAPTURE_NOTE_LOST);
    mic_script(0, -1, 0, 0, 23);
}

static void test_ring(void)
{
    watch_hold_t h[12];
    watch_hold_t one;

    clean_dir();
    mic_script(0, -1, 0, 0, 23);
    for (int i = 0; i < 10; i++) {
        hold(100, NULL);
        CHECK(newest_hold(&one));
    }
    settle();
    uint32_t newest = one.seq;
    unsigned n = capture_holds_since(0, h, 12);
    CHECK(n == 8); /* 8 are remembered */
    for (unsigned i = 0; i < n; i++) {
        CHECK(h[i].seq == newest - 7 + i); /* oldest first, none twice */
    }
    CHECK(capture_holds_since(newest, h, 12) == 0);
    CHECK(capture_holds_since(newest - 2, h, 12) == 2 && h[0].seq == newest - 1 && h[1].seq == newest);
    CHECK(capture_holds_since(newest - 2, h, 1) == 1 && h[0].seq == newest - 1); /* the oldest unsent first */
    CHECK(capture_holds_since(newest + 5, h, 12) == 8);
}

static void wait_spk_closes(int want)
{
    for (int i = 0; i < 300; i++) {
        if (atomic_load(&s_spk_closes) >= want && !atomic_load(&s_spk_is_open)) {
            return;
        }
        sim_sleep_ms(10);
    }
}

/* 0.6.6: press/release ticks on the speaker, same I2S format as mic, PA closed after each sound, silent when quiet. */
static void test_sounds(void)
{
    watch_hold_t h;

    /* let any trailing sound from earlier scenarios finish */
    sim_sleep_ms(250);
    wait_spk_closes(atomic_load(&s_spk_opens));
    CHECK(atomic_load(&s_audio_init_calls) == 1); /* bsp_audio_init is never called a second time */
    CHECK(!atomic_load(&s_spk_is_open));

    /* normal hold: no PRESS tick in 0.6.6 (never beside a live mic); SAVED ticks after verdict FINE */
    clean_dir();
    mic_script(0, -1, 0, 0, 23);
    capture_set_quiet(false);
    int opens0 = atomic_load(&s_spk_opens);
    unsigned bytes0 = atomic_load(&s_spk_bytes);
    hold(1200, NULL);
    CHECK(newest_hold(&h));
    settle();
    wait_spk_closes(opens0 + 1);
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_FINE);
    CHECK(atomic_load(&s_spk_opens) == opens0 + 1);
    CHECK(atomic_load(&s_spk_closes) == opens0 + 1);
    CHECK(!atomic_load(&s_spk_is_open));
    CHECK(atomic_load(&s_spk_bytes) > bytes0);
    CHECK(atomic_load(&s_spk_last_rate) == WATCH_CLIP_RATE);
    CHECK(atomic_load(&s_spk_last_ch) == 2u);
    CHECK(atomic_load(&s_spk_last_bits) == 16u);
    CHECK(atomic_load(&s_spk_last_vol) == WATCH_SOUND_VOLUME);

    /* short tap: PROBLEM only */
    opens0 = atomic_load(&s_spk_opens);
    hold(250, NULL);
    CHECK(newest_hold(&h));
    settle();
    wait_spk_closes(opens0 + 1);
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_SHORT);
    CHECK(atomic_load(&s_spk_opens) == opens0 + 1 && atomic_load(&s_spk_closes) == opens0 + 1);
    CHECK(!atomic_load(&s_spk_is_open));

    /* mic never opens: no PRESS tick, only PROBLEM after verdict MIC */
    mic_script(1, -1, 0, 0, 23);
    opens0 = atomic_load(&s_spk_opens);
    hold(500, NULL);
    CHECK(newest_hold(&h));
    settle();
    wait_spk_closes(opens0 + 1);
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_MIC);
    CHECK(atomic_load(&s_spk_opens) == opens0 + 1 && atomic_load(&s_spk_closes) == opens0 + 1);
    mic_script(0, -1, 0, 0, 23);

    /* quiet mode (night): zero speaker opens, clip still saved normally */
    clean_dir();
    capture_set_quiet(true);
    opens0 = atomic_load(&s_spk_opens);
    bytes0 = atomic_load(&s_spk_bytes);
    hold(1200, NULL);
    CHECK(newest_hold(&h));
    settle();
    sim_sleep_ms(200);
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_FINE && files_left() == 1);
    CHECK(atomic_load(&s_spk_opens) == opens0 && atomic_load(&s_spk_bytes) == bytes0);
    CHECK(!atomic_load(&s_spk_is_open));
    capture_set_quiet(false);
}

/* 0.6.7: WATCH1 TEST PRESS runs the full capture path, discards the clip on watch only when simulated press
 * was injecting without any physical BOOT press, and logs test=1 or test=0. */
static void test_discard_hold(void)
{
    capture_view_t before, after;
    watch_hold_t h;
    char line[WATCH_REPLY_MAX];

    /* 1. Simulated press only -> discarded, test=1 */
    clean_dir();
    mic_script(0, -1, 0, 0, 23);
    capture_get_view(&before);
    capture_set_test_input(true, false);
    hold(1200, NULL);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(files_left() == 0);
    CHECK(after.saved_seq == before.saved_seq);
    CHECK(h.test == 1 && watch_hold_verdict(&h) == WATCH_HOLD_FINE);
    CHECK(watch_proto_hold(line, sizeof(line), &h) < (int)sizeof(line));
    CHECK(strstr(line, " test=1") != NULL);

    /* 2. Short simulated press ends without starting a hold -> next real press is KEPT, test=0 */
    capture_get_view(&before);
    capture_set_test_input(true, false);
    capture_set_test_input(false, false);
    capture_set_test_input(false, true);
    hold(1200, NULL);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(files_left() == 1);
    CHECK(after.saved_seq == before.saved_seq + 1);
    CHECK(h.test == 0);
    CHECK(watch_proto_hold(line, sizeof(line), &h) < (int)sizeof(line));
    CHECK(strstr(line, " test=0") != NULL);

    /* 3. Physical BOOT pressed at start alongside simulated press -> KEPT, test=0 */
    clean_dir();
    capture_get_view(&before);
    capture_set_test_input(true, true);
    hold(1200, NULL);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(files_left() == 1);
    CHECK(after.saved_seq == before.saved_seq + 1);
    CHECK(h.test == 0);

    /* 4. Physical BOOT pressed briefly mid-hold during a simulated press -> KEPT, test=0 */
    clean_dir();
    capture_get_view(&before);
    capture_set_test_input(true, false);
    capture_set_want(true);
    sim_sleep_ms(400);
    capture_set_test_input(true, true);
    sim_sleep_ms(50);
    capture_set_test_input(true, false);
    sim_sleep_ms(750);
    capture_set_want(false);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(files_left() == 1);
    CHECK(after.saved_seq == before.saved_seq + 1);
    CHECK(h.test == 0);
}

static void test_phys_before_hold(void)
{
    watch_hold_t h;

    clean_dir();
    capture_set_test_input(true, true);
    capture_set_test_input(true, false);
    hold(1200, NULL);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    CHECK(h.test == 0 && files_left() == 1);

    clean_dir();
    capture_set_test_input(true, false);
    hold(1200, NULL);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    CHECK(h.test == 1 && files_left() == 0);

    /* 0.6.9 review LOW: a short tap that never became a hold must not keep the NEXT test clip */
    clean_dir();
    capture_set_test_input(false, true);
    capture_set_test_input(false, false);
    capture_set_test_input(true, false);
    hold(1200, NULL);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    CHECK(h.test == 1 && files_left() == 0);
}

static void test_live_boot(void)
{
    watch_hold_t h;

    clean_dir();
    capture_set_test_input(true, false);
    capture_set_want(true);
    sim_sleep_ms(400);
    atomic_store(&s_boot_down, true); /* no cached edge */
    sim_sleep_ms(800);
    capture_set_want(false);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    atomic_store(&s_boot_down, false);
    CHECK(h.test == 0 && files_left() == 1);
}

/* The header of the one clip file left in the sim dir. false = none (or not finished). */
static bool only_clip_header(watch_clip_hdr_t *h)
{
    DIR *d = opendir(SIM_DIR);
    struct dirent *e;
    char path[300];
    uint8_t raw[WATCH_CLIP_HEADER_LEN];
    bool ok = false;

    while (d != NULL && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') {
            continue;
        }
        snprintf(path, sizeof(path), SIM_DIR "/%s", e->d_name);
        FILE *f = fopen(path, "rb");
        if (f != NULL) {
            ok = fread(raw, 1, sizeof(raw), f) == sizeof(raw) && watch_clip_unpack(raw, h);
            fclose(f);
        }
    }
    if (d != NULL) {
        closedir(d);
    }
    return ok;
}

/* 0.6.8: an ASK hold (the core held on home) is the same capture; its clip says ask (and voice), the view says so while
 * it listens and after it saved; a capture next to it is unchanged; a simulated ask is discarded; the speaker is lent to
 * the spoken answer only while the mic is shut, and a tone never takes it from the answer. */
static void test_ask_hold(void)
{
    capture_view_t before, mid, after;
    watch_hold_t h;
    watch_clip_hdr_t hdr;
    int16_t pcm[2 * 128];

    memset(pcm, 0, sizeof(pcm));
    sim_sleep_ms(250);
    wait_spk_closes(atomic_load(&s_spk_opens));
    capture_set_quiet(true); /* (no tick after the hold: the speaker stays ours to test) */

    /* an ask with voice: the clip carries both flags and its name; the view says ask while it listens */
    clean_dir();
    mic_script(0, -1, 0, 0, 23);
    capture_get_view(&before);
    CHECK(!before.ask && before.ask_saved_seq == 0 && !before.saved_ask);
    capture_set_ask(true, true);
    hold(1500, &mid);
    capture_set_ask(false, false);
    CHECK(mid.listening && mid.ask);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.ask == 1 && h.voice == 1 && h.test == 0 && watch_hold_verdict(&h) == WATCH_HOLD_FINE);
    CHECK(after.ask_saved_seq == before.ask_saved_seq + 1 && after.saved_seq == before.saved_seq + 1);
    CHECK(after.saved_ask && after.ask_flags == (WATCH_CLIP_F_ASK | WATCH_CLIP_F_VOICE) && !after.ask);
    CHECK(only_clip_header(&hdr) && hdr.flags == (WATCH_CLIP_F_ASK | WATCH_CLIP_F_VOICE));
    CHECK(after.ask_boot == hdr.boot && after.ask_id == hdr.id && after.ask_crc == hdr.crc && hdr.crc != 0);

    /* an ask without voice: only the ask flag */
    clean_dir();
    capture_get_view(&before);
    capture_set_ask(true, false);
    hold(1500, NULL);
    capture_set_ask(false, false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.ask == 1 && h.voice == 0);
    CHECK(only_clip_header(&hdr) && hdr.flags == WATCH_CLIP_F_ASK && after.ask_flags == WATCH_CLIP_F_ASK);
    CHECK(after.ask_saved_seq == before.ask_saved_seq + 1);

    /* a capture (BOOT) right after: no flag, no ask view, no ask counter, "saved_ask" false again */
    clean_dir();
    capture_get_view(&before);
    hold(1500, &mid);
    CHECK(mid.listening && !mid.ask);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.ask == 0 && h.voice == 0);
    CHECK(only_clip_header(&hdr) && hdr.flags == 0);
    CHECK(after.ask_saved_seq == before.ask_saved_seq && !after.saved_ask && after.saved_seq == before.saved_seq + 1);

    /* the ask flag is read when the hold BEGINS: dropping it mid-hold changes nothing, setting it mid-hold neither */
    clean_dir();
    capture_get_view(&before);
    capture_set_ask(true, true);
    capture_set_want(true);
    sim_sleep_ms(400);
    capture_set_ask(false, false);
    sim_sleep_ms(1100);
    capture_set_want(false);
    CHECK(newest_hold(&h));
    settle();
    CHECK(h.ask == 1 && only_clip_header(&hdr) && hdr.flags == (WATCH_CLIP_F_ASK | WATCH_CLIP_F_VOICE));
    clean_dir();
    capture_set_want(true);
    sim_sleep_ms(400);
    capture_set_ask(true, true);
    sim_sleep_ms(1100);
    capture_set_want(false);
    capture_set_ask(false, false);
    CHECK(newest_hold(&h));
    settle();
    CHECK(h.ask == 0 && only_clip_header(&hdr) && hdr.flags == 0);

    /* a simulated ask (TEST ASK): discarded like TEST PRESS, no ask clip counted, no "ask saved" */
    clean_dir();
    capture_get_view(&before);
    capture_set_test_input(true, false);
    capture_set_ask(true, true);
    hold(1500, NULL);
    capture_set_ask(false, false);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.test == 1 && h.ask == 1 && files_left() == 0);
    CHECK(after.ask_saved_seq == before.ask_saved_seq && after.saved_seq == before.saved_seq);
    /* ... but a real finger on the core during it keeps it (the same rule as BOOT's) */
    clean_dir();
    capture_get_view(&before);
    capture_set_test_input(true, true);
    capture_set_ask(true, true);
    hold(1500, NULL);
    capture_set_ask(false, false);
    capture_set_test_input(false, false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.test == 0 && files_left() == 1 && after.ask_saved_seq == before.ask_saved_seq + 1);

    /* the speaker, lent to the spoken answer */
    sim_sleep_ms(300);
    wait_spk_closes(atomic_load(&s_spk_opens));
    CHECK(!capture_mic_open());
    int opens0 = atomic_load(&s_spk_opens);
    unsigned bytes0 = atomic_load(&s_spk_bytes);
    CHECK(capture_spk_begin());
    CHECK(atomic_load(&s_spk_is_open) && atomic_load(&s_spk_last_rate) == WATCH_CLIP_RATE && atomic_load(&s_spk_last_ch) == 2u);
    CHECK(atomic_load(&s_spk_last_bits) == 16u && atomic_load(&s_spk_last_vol) == WATCH_SOUND_VOLUME);
    CHECK(!capture_spk_begin()); /* one at a time */
    CHECK(capture_spk_write(pcm, 128) && atomic_load(&s_spk_bytes) == bytes0 + 4u * 128);
    /* a tone that would play now is skipped (never waits, never takes it) */
    capture_set_quiet(false);
    mic_script(0, -1, 0, 0, 23);
    hold(1200, NULL); /* a hold ends in the SAVED tick ... */
    CHECK(newest_hold(&h));
    settle();
    sim_sleep_ms(300);
    CHECK(atomic_load(&s_spk_opens) == opens0 + 1 && atomic_load(&s_spk_is_open)); /* ... which did not open the speaker */
    capture_spk_end();
    CHECK(!atomic_load(&s_spk_is_open) && atomic_load(&s_spk_closes) >= opens0 + 1);
    /* free again: a tone plays, and the answer may have it again afterwards */
    wait_spk_closes(atomic_load(&s_spk_opens));
    CHECK(capture_spk_begin());
    capture_spk_end();
    /* never beside the microphone: while a hold is on (the mic open, or just wanted) it refuses */
    capture_set_want(true);
    CHECK(!capture_spk_begin()); /* wanted, the mic not necessarily open yet */
    sim_sleep_ms(300);
    CHECK(capture_mic_open() && !capture_spk_begin());
    capture_set_want(false);
    settle();
    sim_sleep_ms(200);
    CHECK(!capture_mic_open());
    wait_spk_closes(atomic_load(&s_spk_opens));
    CHECK(capture_spk_begin());
    capture_spk_end();
    capture_set_quiet(false);
}

/* Round 2: the microphone and the speaker are never open together. A hold that begins while the speaker has the codec
 * (the spoken answer, a tone) waits for it to be let go (the player closes at its next chunk), records from then on, and
 * never opens the mic beside it; a speaker that is not let go for 300 ms makes the open fail like any failed open. */
static void test_mic_waits_for_speaker(void)
{
    capture_view_t before, after;
    watch_hold_t h;
    int beside0 = atomic_load(&s_mic_opens_beside_spk);

    capture_set_quiet(true);
    sim_sleep_ms(300);
    wait_spk_closes(atomic_load(&s_spk_opens));
    while (capture_holds_since(s_last_seq, &h, 1) == 1) { /* holds of earlier scenarios nobody asked for */
        s_last_seq = h.seq;
    }

    /* the speaker is let go 60 ms after the press (the player sees the want rise and closes): the mic opens after it */
    clean_dir();
    mic_script(0, -1, 0, 0, 23);
    capture_get_view(&before);
    CHECK(capture_spk_begin());
    capture_set_want(true);
    sim_sleep_ms(60);
    CHECK(!capture_mic_open()); /* still waiting: the speaker has it */
    CHECK(atomic_load(&s_spk_is_open));
    capture_spk_end();
    sim_sleep_ms(1200);
    capture_set_want(false);
    CHECK(newest_hold(&h));
    settle();
    capture_get_view(&after);
    CHECK(h.end == WATCH_HOLD_END_RELEASE && h.retries == 0 && h.err == 0 && h.kept > 0);
    CHECK(h.wait_ms >= 60 && h.wait_ms <= 60 + 2 * WAU_MIC_WAIT_STEP_MS + 120); /* the wait is the speaker's, no more */
    CHECK(atomic_load(&s_mic_opens_beside_spk) == beside0);
    CHECK(after.saved_seq == before.saved_seq + 1 && watch_hold_verdict(&h) == WATCH_HOLD_FINE);

    /* a speaker that is never let go: no mic for 300 ms, the attempt fails like a failed open (retried, then said) */
    clean_dir();
    capture_get_view(&before);
    int opens0 = atomic_load(&s_opens);
    CHECK(capture_spk_begin());
    capture_set_want(true);
    sim_sleep_ms(1200); /* one attempt is 300 ms + the retry pause: three retries fit in about 1.3 s */
    CHECK(atomic_load(&s_opens) == opens0 && !capture_mic_open());
    for (int i = 0; i < 300; i++) { /* the four attempts end, and the words come while she is STILL holding */
        capture_get_view(&after);
        if (after.note_seq != before.note_seq) {
            break;
        }
        sim_sleep_ms(10);
    }
    CHECK(after.note_seq == before.note_seq + 1 && after.note == CAPTURE_NOTE_MIC && capture_wanted()); /* never silent */
    capture_set_want(false);
    CHECK(newest_hold(&h));
    CHECK(h.end == WATCH_HOLD_END_OPEN && h.retries == 3 && h.kept == 0);
    capture_spk_end();
    settle();
    CHECK(atomic_load(&s_opens) == opens0 && atomic_load(&s_mic_opens_beside_spk) == beside0);

    /* a press while a capture TONE is playing: the tone stops at its next chunk, the mic opens after it, never beside it */
    clean_dir();
    capture_set_quiet(false);
    mic_script(0, -1, 0, 0, 23);
    hold(1200, NULL); /* ends in the SAVED tone ... */
    sim_sleep_ms(15);
    int tone_opens = atomic_load(&s_spk_opens);
    capture_set_want(true); /* ... and she presses again inside it */
    sim_sleep_ms(1100);
    capture_set_want(false);
    CHECK(tone_opens >= 1);
    settle();
    sim_sleep_ms(300);
    wait_spk_closes(atomic_load(&s_spk_opens));
    CHECK(!atomic_load(&s_spk_is_open) && atomic_load(&s_mic_opens_beside_spk) == beside0);
    CHECK(newest_hold(&h) && newest_hold(&h) && h.kept > 0 && h.wait_ms <= 120); /* the tone gave way within a chunk or two */
    capture_set_quiet(true);

    /* the speaker's own begin refuses once a hold is wanted, and while the mic is open (the old rule, still) */
    mic_script(0, -1, 0, 0, 23);
    capture_set_want(true);
    CHECK(!capture_spk_begin());
    sim_sleep_ms(300);
    CHECK(capture_mic_open() && !capture_spk_begin());
    capture_set_want(false);
    settle();
    sim_sleep_ms(200);
    CHECK(capture_spk_begin());
    capture_spk_end();
    capture_set_quiet(false);
}

int main(void)
{
    s_t0 = real_us();
    clean_dir();
    CHECK(capture_init());
    test_normal_hold();
    test_mic_stops_once_mid_hold();
    test_mic_dies_mid_hold();
    test_mic_never_opens();
    test_first_block_fails_once();
    test_tap_is_said();
    test_slow_audio_is_said();
    test_ring();
    test_sounds();
    test_discard_hold();
    test_phys_before_hold();
    test_live_boot();
    test_ask_hold();
    test_mic_waits_for_speaker();
    clean_dir();
    printf("test_capture: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
