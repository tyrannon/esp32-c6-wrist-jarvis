#include "capture.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bsp/esp-bsp.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "rtc_pcf85063.h"
#include "store.h"
#include "watch_net.h"
#include "watch_audio.h"
#include "watch_clip.h"
#include "watch_nav.h"
#include "watch_proto.h"
#include "watch_sound.h"

static const char *TAG = "watch";

#define MIC_GAIN_DB 30.0f
#define FRAMES 256      /* per read: 23 ms */
#define LEVEL_FRAMES 2  /* reads per level update: ~46 ms */
#define CHUNK 256       /* ADPCM bytes per message to the writer */
#define QUEUE_LEN 40    /* about 1.8 s of audio may wait for a slow flash write */
#define MIC_RETRIES 3   /* 0.6.4: times one hold re-opens a mic that stopped giving audio */
#define HOLD_LOG 8      /* holds remembered for the Mac's log */
#define WATCH_PRESS_TICK 0 /* 0.6.6 review HIGH: opening the speaker mid-recording reclocks the shared I2S; the press tick
                            * returns in 0.6.7 with the speaker opened BEFORE the mic (then the mic open skips the reclock) */
#define SPK_CHUNK_FRAMES 128    /* 0.6.6: 128 stereo frames = 512 B (~11.6 ms) per write */
#define SPK_DRAIN_MARGIN_MS 35u /* wait past the tone's length so TX DMA drains before PA off */

typedef enum { MSG_BEGIN, MSG_DATA, MSG_END } msg_type_t;

typedef struct {
    uint8_t type;
    uint16_t len;
    uint8_t data[CHUNK];
} msg_t;

typedef struct {
    uint32_t samples;
    bool keep;
    bool discard; /* 0.6.7: WATCH1 TEST PRESS — never store on flash or sync */
} end_info_t;

static esp_codec_dev_handle_t s_mic;
static esp_codec_dev_handle_t s_spk;
static QueueHandle_t s_queue;
static TaskHandle_t s_audio_task;
static TaskHandle_t s_sound_task;

static atomic_bool s_want;
static atomic_bool s_listening;
static atomic_bool s_mic_is_open; /* 0.6.6 review: the speaker never opens while this is true */
static atomic_bool s_quiet;
static atomic_bool s_sim_injecting;  /* 0.6.7: true only while boot_button_held is injecting raw=true */
static atomic_bool s_phys_down;      /* 0.6.7: current physical BOOT GPIO state */
static atomic_bool s_phys_seen_hold; /* 0.6.7: physical BOOT GPIO seen pressed during this hold */
static atomic_bool s_ask_want;       /* 0.6.8: the hold that starts now is an ask (latched when the hold begins) */
static atomic_bool s_ask_voice;      /* ... and wants its answer spoken */
static atomic_bool s_view_ask;       /* the hold that is on is an ask */
static atomic_bool s_saved_ask;      /* the newest saved clip is an ask clip */
static atomic_uint s_ask_saved_seq;
static atomic_uint s_ask_flags;
static atomic_uint s_ask_boot;
static atomic_uint s_ask_id;
static atomic_uint s_ask_crc;
static atomic_bool s_spk_busy;       /* 0.6.8: a tone or the spoken answer has the speaker */
static atomic_bool s_mic_opening;    /* round 2: mic_open is in its hand-over with the speaker (see watch_audio.h) */
static atomic_uint s_sound_pending;
static atomic_int s_pending_ends;
static atomic_uint s_level;
static atomic_uint s_saved_seq;
static atomic_uint s_saved_samples;
static atomic_uint s_note_seq;
static atomic_uint s_note;
static atomic_uint s_hold_start_ms;
static atomic_uint s_want_at_ms; /* when the want last went up (the button went down) */
static atomic_uint s_press_seq;  /* +1 every time the want goes up: a new press is a new hold, however soon */
static unsigned s_run_press;     /* audio task only: the press the running hold belongs to */
static atomic_uint s_blips;

/* 0.6.4: the last holds, for the Mac's log (written by the audio task, read by the Wi-Fi task) */
static watch_hold_t s_holds[HOLD_LOG];
static uint32_t s_hold_seq;
static portMUX_TYPE s_holds_mux = portMUX_INITIALIZER_UNLOCKED;

/* audio task only */
static int16_t s_pcm[FRAMES * 2];
static uint8_t s_adpcm[FRAMES / 2 + 1];
static msg_t s_data_msg;
static watch_enc_t s_enc;
static uint32_t s_next_id;
static bool s_clip_open;
static bool s_ask_flagged;  /* 0.6.8: this hold's first clip already carries the ask (a 30 s split piece never does) */
static watch_hold_t s_hold; /* the hold that is on */

/* sound task only */
static int16_t s_spk_pcm[SPK_CHUNK_FRAMES * 2];

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void note(capture_note_t what)
{
    atomic_store(&s_note, (unsigned)what);
    atomic_fetch_add(&s_note_seq, 1);
}

/* Round 2: the microphone never opens beside a live speaker (a tone or the spoken answer): that is the shared duplex
 * I2S's reclock the 0.6.6 review rated HIGH, and the speaker closing under a live mic is no better. `s_mic_opening` is
 * set BEFORE s_spk_busy is looked at; capture_spk_begin / sound_play set s_spk_busy BEFORE they look at s_mic_opening,
 * s_mic_is_open and s_want. All of these are seq_cst atomics, so one total order holds: whichever of the two stores
 * came second, its thread's following load sees the other's store. The speaker refuses or the mic waits; never both
 * on. The speaker's own loops look at s_want between EVERY chunk (11.6 ms) and close at once, so the wait here is
 * normally one chunk and the close (about 20 ms). After WAU_MIC_WAIT_MAX_MS the mic is NOT opened: false, exactly like
 * a failed open, and the hold's retry / note path handles it. Audio task (and capture_init) only. */
static bool mic_open(void)
{
    esp_codec_dev_sample_info_t fs = {.sample_rate = WATCH_CLIP_RATE, .channel = 2, .bits_per_sample = 16};
    uint32_t waited = 0;
    bool ok = false;

    atomic_store(&s_mic_opening, true);
    for (;;) {
        wau_mic_t gate = wau_mic_gate(atomic_load(&s_spk_busy), waited);

        if (gate == WAU_MIC_GO) {
            ok = s_mic != NULL && esp_codec_dev_open(s_mic, &fs) == ESP_CODEC_DEV_OK;
            if (!ok && s_mic != NULL) {
                esp_codec_dev_close(s_mic); /* 0.6.8 review LOW 1: a half-open mic codec must not stay on (speaker paths do the same) */
            }
            break;
        }
        if (gate == WAU_MIC_GIVE_UP) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(WAU_MIC_WAIT_STEP_MS));
        waited += WAU_MIC_WAIT_STEP_MS;
    }
    if (ok) {
        esp_codec_dev_set_in_gain(s_mic, MIC_GAIN_DB);
        atomic_store(&s_mic_is_open, true); /* before opening is cleared: the speaker sees one or the other */
    }
    atomic_store(&s_mic_opening, false);
    return ok;
}

/* 0.6.6: plays one generated tone on ES8311 at the mic's own I2S rate/format (never reconfigures BCLK/WS), then
 * closes the speaker so the BSP turns off BSP_POWER_AMP_IO. Sound task only. */
static void sound_play_locked(watch_sound_t sound)
{
    esp_codec_dev_sample_info_t fs = {.sample_rate = WATCH_CLIP_RATE, .channel = 2, .bits_per_sample = 16};
    size_t total = watch_sound_frames(sound);

    if (s_spk == NULL || total == 0u) {
        return;
    }
    /* (s_want is not asked here: a hold whose mic already failed is still "wanted" and its tone is harmless; a NEW hold
     * is told by s_mic_opening and s_press_seq, which the loop below also watches) */
    if (!wau_spk_may_open(false, atomic_load(&s_mic_is_open), atomic_load(&s_mic_opening))) {
        return; /* review HIGH: never open the TX side beside a live recording (it reclocks the shared duplex I2S) */
    }
    unsigned press0 = atomic_load(&s_press_seq);
    if (esp_codec_dev_open(s_spk, &fs) != ESP_CODEC_DEV_OK) {
        esp_codec_dev_close(s_spk); /* review MEDIUM: a half-open codec must not leave the PA on */
        return;
    }
    esp_codec_dev_set_out_vol(s_spk, WATCH_SOUND_VOLUME); /* review LOW: after open, which may reset the DAC volume */
    uint32_t t0 = now_ms();
    size_t off = 0u;
    bool ok = true;
    while (off < total) {
        if (atomic_load(&s_mic_opening) || atomic_load(&s_press_seq) != press0) { /* round 2: a new hold: close at once */
            ok = false;
            break;
        }
        size_t n = watch_sound_render(sound, off, s_spk_pcm, SPK_CHUNK_FRAMES);
        if (n == 0u) {
            break;
        }
        if (esp_codec_dev_write(s_spk, s_spk_pcm, (int)(n * 2u * sizeof(int16_t))) != ESP_CODEC_DEV_OK) {
            ok = false;
            break;
        }
        off += n;
    }
    if (ok) {
        memset(s_spk_pcm, 0, sizeof(s_spk_pcm));
        esp_codec_dev_write(s_spk, s_spk_pcm, (int)sizeof(s_spk_pcm)); /* trailing silence into the TX DMA ring */
        uint32_t need_ms = watch_sound_ms(sound) + SPK_DRAIN_MARGIN_MS;
        uint32_t took_ms = now_ms() - t0;
        while (took_ms < need_ms && !atomic_load(&s_mic_opening) && atomic_load(&s_press_seq) == press0) { /* the drain wait, in slices that look for a hold */
            uint32_t step = need_ms - took_ms < 10u ? need_ms - took_ms : 10u;
            vTaskDelay(pdMS_TO_TICKS(step));
            took_ms = now_ms() - t0;
        }
    }
    esp_codec_dev_close(s_spk); /* PA and DAC off between sounds */
}

/* 0.6.8: a tone never takes the speaker from the spoken answer (and never waits for it): that tone is skipped. */
static void sound_play(watch_sound_t sound)
{
    if (atomic_exchange(&s_spk_busy, true)) {
        return;
    }
    sound_play_locked(sound);
    atomic_store(&s_spk_busy, false);
}

static void sound_task(void *arg)
{
    (void)arg;
    for (;;) {
        watch_sound_t sound = (watch_sound_t)atomic_exchange(&s_sound_pending, (unsigned)WATCH_SOUND_NONE);
        if (sound == WATCH_SOUND_NONE) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            continue;
        }
        sound = watch_sound_gate(sound, atomic_load(&s_quiet));
        if (sound != WATCH_SOUND_NONE) {
            sound_play(sound);
        }
    }
}

static void sound_trigger(watch_sound_t sound)
{
    sound = watch_sound_gate(sound, atomic_load(&s_quiet));
    if (sound == WATCH_SOUND_NONE || s_spk == NULL || s_sound_task == NULL) {
        return;
    }
    atomic_store(&s_sound_pending, (unsigned)sound);
    xTaskNotifyGive(s_sound_task);
}

static void send(const msg_t *msg)
{
    xQueueSend(s_queue, msg, portMAX_DELAY);
}

static void flush_data(void)
{
    if (s_data_msg.len > 0) {
        s_data_msg.type = MSG_DATA;
        send(&s_data_msg);
        s_data_msg.len = 0;
    }
}

static void push_data(const uint8_t *p, size_t n)
{
    while (n > 0) {
        size_t room = CHUNK - s_data_msg.len;
        size_t take = n < room ? n : room;
        memcpy(&s_data_msg.data[s_data_msg.len], p, take);
        s_data_msg.len = (uint16_t)(s_data_msg.len + take);
        p += take;
        n -= take;
        if (s_data_msg.len == CHUNK) {
            flush_data();
        }
    }
}

static void begin_clip(void)
{
    static msg_t msg;
    watch_clip_hdr_t hdr = {0};
    watch_time_t now;
    char path[STORE_PATH_LEN];
    struct stat st;

    do { /* never reuse a name that still holds a clip (only possible if the boot counter could not be kept) */
        hdr.id = ++s_next_id;
        store_clip_path(path, sizeof(path), store_boot(), hdr.id);
    } while (stat(path, &st) == 0);
    hdr.boot = store_boot();
    hdr.off = (int16_t)store_offset_min();
    if (s_hold.ask != 0 && !s_ask_flagged) { /* 0.6.8: an ask's clip says so (and whether she wants it spoken) */
        s_ask_flagged = true;
        hdr.flags = (uint8_t)(WATCH_CLIP_F_ASK | (s_hold.voice != 0 ? WATCH_CLIP_F_VOICE : 0u));
    }
    rtc_pcf85063_read(&now);
    hdr.t = watch_clip_time(now.valid, watch_time_to_epoch(&now), hdr.off);

    watch_enc_reset(&s_enc); /* fresh {pred 0, index 0} per clip */
    s_data_msg.len = 0;
    msg.type = MSG_BEGIN;
    msg.len = sizeof(hdr);
    memcpy(msg.data, &hdr, sizeof(hdr));
    send(&msg);
    s_clip_open = true;
}

static void refresh_hold_test(void)
{
    /* Consume this hold's edges so they cannot promote the next simulated hold. */
    bool latched = atomic_load(&s_press_seq) == s_run_press && atomic_exchange(&s_phys_seen_hold, false);
    if (s_hold.test != 0 && wn_phys_seen(atomic_load(&s_phys_down), latched, capture_boot_down())) {
        s_hold.test = 0; /* 0.6.7: physical BOOT pressed during a test hold -> keep the clip */
    }
}

static void end_clip(void)
{
    static msg_t msg;
    end_info_t info;

    if (!s_clip_open) {
        return;
    }
    s_clip_open = false;
    flush_data();
    refresh_hold_test();
    info.samples = watch_enc_samples(&s_enc); /* even: a last odd sample is dropped */
    info.keep = watch_clip_keep(info.samples);
    info.discard = s_hold.test != 0;
    s_hold.samples += info.samples;
    if (info.keep) {
        s_hold.kept += info.samples;
    }
    msg.type = MSG_END;
    msg.len = sizeof(info);
    memcpy(msg.data, &info, sizeof(info));
    atomic_fetch_add(&s_pending_ends, 1);
    send(&msg);
}

/* false = the hold cannot go on (storage filled up at a 30 s split). */
static bool feed(const int16_t *pcm, uint32_t n)
{
    while (n > 0) {
        uint32_t take = watch_clip_take(s_enc.samples, n);
        if (take == 0) { /* 30.0 s: this clip is done, the next one starts with the very next sample */
            end_clip();
            if (store_free_bytes() < WATCH_CLIP_FREE_MIN) {
                note(CAPTURE_NOTE_FULL);
                return false;
            }
            begin_clip();
            continue;
        }
        push_data(s_adpcm, watch_enc_feed(&s_enc, pcm, take, s_adpcm));
        pcm += take;
        n -= take;
    }
    return true;
}

static bool hold_wanted(void)
{
    return atomic_load(&s_want);
}

/* 0.6.4 (design rule 12-05: the mic records from the instant the button goes down, every time, with no wait of
 * any length). A hold asks for the air and opens the mic AT ONCE; a radio that is on is told to stop in the same moment
 * and goes down beside it (watch_net.c). Two more rules:
 *  - "I'm listening" (s_listening) is true only while the mic is open AND its first block has really been read;
 *  - a hold never ends silently without a usable clip: every hold gets a record, and anything but a clip about as
 *    long as the hold is said on screen (note()) and goes to the Mac's log at the next sync. */
static void run_hold_with_mic(void);

static void hold_finish(void)
{
    static char line[WATCH_REPLY_MAX]; /* audio task only */
    unsigned blips = atomic_load(&s_blips);
    watch_hold_verdict_t verdict = watch_hold_verdict(&s_hold);

    s_hold.blips = (uint8_t)(blips > 255u ? 255u : blips);
    if (verdict == WATCH_HOLD_LOST) {
        note(CAPTURE_NOTE_LOST); /* the screen keeps these words even when the kept part's "saved" comes after them */
    } else if (verdict == WATCH_HOLD_MIC) {
        note(CAPTURE_NOTE_MIC);
    } else if (verdict == WATCH_HOLD_SHORT) {
        note(CAPTURE_NOTE_SHORT);
    }
    sound_trigger(watch_sound_for_verdict(verdict));
    portENTER_CRITICAL(&s_holds_mux);
    s_hold.seq = ++s_hold_seq;
    s_holds[s_hold.seq % HOLD_LOG] = s_hold;
    portEXIT_CRITICAL(&s_holds_mux);
    if (watch_proto_hold(line, sizeof(line), &s_hold) < (int)sizeof(line)) {
        if (verdict == WATCH_HOLD_FINE) {
            ESP_LOGI(TAG, "%s", line);
        } else {
            ESP_LOGW(TAG, "%s", line);
        }
    }
}

/* 0.6.4 review: the hold is on while the button is down AND it is still the same press (a release + re-press inside
 * one blocked read or queue send must start a new hold, not run on into the old clip). Audio task only. */
static bool hold_on(void)
{
    return atomic_load(&s_want) && atomic_load(&s_press_seq) == s_run_press;
}

static void run_hold(void)
{
    bool radio_was_on = false;

    memset(&s_hold, 0, sizeof(s_hold));
    s_hold.up_ms = atomic_load(&s_want_at_ms);
    s_hold.end = WATCH_HOLD_END_GONE;
    s_hold.ask = atomic_load(&s_ask_want) ? 1 : 0; /* 0.6.8: latched now, whatever the finger does next */
    s_hold.voice = (s_hold.ask != 0 && atomic_load(&s_ask_voice)) ? 1 : 0;
    s_ask_flagged = false;
    atomic_store(&s_view_ask, s_hold.ask != 0);
    bool phys_now = atomic_load(&s_phys_down);
    bool sim_now = atomic_load(&s_sim_injecting);
    /* Consume the old latch even when down, without erasing a concurrent new press. */
    bool phys_seen = wn_phys_seen(phys_now, atomic_exchange(&s_phys_seen_hold, false), false);
    s_hold.test = wn_hold_is_test(sim_now, phys_seen) ? 1 : 0; /* 0.6.7: test only while sim injects & no physical press */
    if (wnet_mic_claim(hold_wanted, &radio_was_on)) { /* 0.6.4: returns at once */
        s_hold.radio = radio_was_on ? 1 : 0;
        run_hold_with_mic();
        wnet_mic_release(); /* after the mic is closed */
    }
    refresh_hold_test();
    hold_finish();
}

/* One opening of the mic: open, the first block (the codec's power-up click, thrown away), then blocks into a clip
 * until she lets go, the storage fills at a 30 s split, or a read fails. true = the mic stopped giving audio (the
 * caller may open it again); the reason is in s_hold.err. */
static bool listen_once(bool *opened)
{
    unsigned level_reads = 0;
    unsigned level_peak = 0;
    bool mic_lost = false;
    int rc;

    *opened = false;
    if (!mic_open()) {
        s_hold.err = -1;
        return true;
    }
    rc = esp_codec_dev_read(s_mic, s_pcm, sizeof(s_pcm)); /* the first block holds the codec's power-up click */
    if (rc != ESP_CODEC_DEV_OK) {
        s_hold.err = rc;
        esp_codec_dev_close(s_mic); atomic_store(&s_mic_is_open, false);
        return true;
    }
    *opened = true;
    uint32_t t_open = now_ms();
    bool first_open = (s_hold.reads == 0 && s_hold.listen_ms == 0);
    if (first_open) { /* the first time in this hold */
        s_hold.wait_ms = t_open - s_hold.up_ms;
        atomic_store(&s_hold_start_ms, (unsigned)t_open);
    }
    atomic_store(&s_listening, true); /* only now: the mic is open and audio is really coming */
    if (first_open && WATCH_PRESS_TICK) {
        sound_trigger(WATCH_SOUND_PRESS); /* async on clip_snd: never delays mic_open or the first read */
    }
    begin_clip();
    while (hold_on()) {
        refresh_hold_test();
        uint32_t t0 = now_ms();
        rc = esp_codec_dev_read(s_mic, s_pcm, sizeof(s_pcm));
        uint32_t took = now_ms() - t0;
        s_hold.read_max_ms = took > s_hold.read_max_ms ? took : s_hold.read_max_ms;
        if (rc != ESP_CODEC_DEV_OK) {
            s_hold.err = rc;
            mic_lost = true;
            break;
        }
        s_hold.reads++;
        for (int i = 0; i < FRAMES; i++) { /* two mics, interleaved: their average, in place */
            s_pcm[i] = (int16_t)(((int32_t)s_pcm[2 * i] + (int32_t)s_pcm[2 * i + 1]) / 2);
        }
        unsigned level = watch_level(s_pcm, FRAMES);
        level_peak = level > level_peak ? level : level_peak;
        s_hold.peak = level > s_hold.peak ? (uint8_t)level : s_hold.peak;
        if (++level_reads >= LEVEL_FRAMES) {
            atomic_store(&s_level, level_peak);
            level_reads = 0;
            level_peak = 0;
        }
        if (!feed(s_pcm, FRAMES)) {
            s_hold.end = WATCH_HOLD_END_FULL;
            break;
        }
    }
    end_clip();
    atomic_store(&s_listening, false);
    atomic_store(&s_level, 0);
    esp_codec_dev_close(s_mic); atomic_store(&s_mic_is_open, false); /* the mic is open only while recording */
    s_hold.listen_ms += now_ms() - t_open;
    return mic_lost;
}

static void run_hold_with_mic(void)
{
    bool opened_once = false;

    if (!store_ready()) {
        note(CAPTURE_NOTE_STORAGE);
        s_hold.end = WATCH_HOLD_END_STORAGE;
        return;
    }
    if (store_free_bytes() < WATCH_CLIP_FREE_MIN) {
        note(CAPTURE_NOTE_FULL);
        s_hold.end = WATCH_HOLD_END_FULL;
        return;
    }
    /* 0.6.3 gave up on the first failed read and then sat until the release: whatever she said after that moment was
     * never recorded, and nothing told her. Now the mic is opened again (a new clip) while she is still holding. */
    while (hold_on()) {
        bool opened = false;
        bool mic_lost = listen_once(&opened);

        opened_once = opened_once || opened;
        if (!mic_lost) {
            if (s_hold.end != WATCH_HOLD_END_FULL) {
                s_hold.end = WATCH_HOLD_END_RELEASE;
            }
            return;
        }
        if (s_hold.retries >= MIC_RETRIES) {
            break;
        }
        s_hold.retries++;
        ESP_LOGW(TAG, "mic %s (err=%ld): opening it again (%u)", opened ? "stopped" : "did not open", (long)s_hold.err,
                 (unsigned)s_hold.retries);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (s_hold.err != 0 && (s_hold.retries >= MIC_RETRIES || !atomic_load(&s_want))) {
        /* the mic's trouble is how this hold ended (also when she let go during a re-open) */
        s_hold.end = opened_once ? WATCH_HOLD_END_MIC : WATCH_HOLD_END_OPEN;
    }
}

static void audio_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!atomic_load(&s_want)) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }
        unsigned press = atomic_load(&s_press_seq);
        s_run_press = press;
        run_hold();
        /* refused or failed: wait for the release (or for a new press), do not retry in a loop */
        while (atomic_load(&s_want) && atomic_load(&s_press_seq) == press) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

/* ---- the writer task: the only code that creates clip files ---- */

typedef struct {
    int fd;
    bool ok;
    watch_clip_hdr_t hdr;
    uint32_t bytes;
    char path[STORE_PATH_LEN];
} writer_t;

static bool write_all(int fd, const void *p, size_t n)
{
    return write(fd, p, n) == (ssize_t)n;
}

static void writer_begin(writer_t *w, const msg_t *msg)
{
    static const uint8_t placeholder[WATCH_CLIP_HEADER_LEN] = {0}; /* no magic = "unfinished" to every reader */

    memcpy(&w->hdr, msg->data, sizeof(w->hdr));
    w->hdr.crc = 0;
    w->bytes = 0;
    store_clip_path(w->path, sizeof(w->path), w->hdr.boot, w->hdr.id);
    store_set_recording(w->hdr.id); /* before the file exists: the sync must never touch it */
    w->fd = open(w->path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    w->ok = w->fd >= 0 && write_all(w->fd, placeholder, sizeof(placeholder));
}

static void writer_data(writer_t *w, const msg_t *msg)
{
    if (!w->ok) {
        return;
    }
    if (!write_all(w->fd, msg->data, msg->len)) {
        w->ok = false;
        return;
    }
    w->hdr.crc = watch_crc32(w->hdr.crc, msg->data, msg->len);
    w->bytes += msg->len;
}

/* The header goes in LAST, then fsync: a power loss before this leaves a file every reader sees as unfinished. */
static bool writer_finish(writer_t *w)
{
    uint8_t raw[WATCH_CLIP_HEADER_LEN];

    watch_clip_pack(&w->hdr, raw);
    return lseek(w->fd, 0, SEEK_SET) == 0 && write_all(w->fd, raw, sizeof(raw)) && fsync(w->fd) == 0;
}

static void writer_end(writer_t *w, const msg_t *msg)
{
    end_info_t info;
    bool saved = false;
    bool header_tried = false;

    memcpy(&info, msg->data, sizeof(info));
    w->hdr.samples = info.samples;
    if (!info.discard && w->ok && info.keep && w->bytes == info.samples / 2) {
        header_tried = true;
        saved = writer_finish(w);
    }
    if (w->fd >= 0) {
        close(w->fd); /* a close error alone never throws away a clip whose header and data are written */
        w->fd = -1;
    }
    if (saved) {
        store_clip_added();
        if ((w->hdr.flags & WATCH_CLIP_F_ASK) != 0) { /* 0.6.8: before saved_seq, so a reader that sees one sees the other */
            atomic_store(&s_ask_flags, w->hdr.flags);
            atomic_store(&s_ask_boot, w->hdr.boot);
            atomic_store(&s_ask_id, w->hdr.id);
            atomic_store(&s_ask_crc, w->hdr.crc);
            atomic_fetch_add(&s_ask_saved_seq, 1);
        }
        atomic_store(&s_saved_ask, (w->hdr.flags & WATCH_CLIP_F_ASK) != 0);
        atomic_store(&s_saved_samples, info.samples);
        atomic_fetch_add(&s_saved_seq, 1);
    } else if (header_tried) {
        ESP_LOGW(TAG, "clip %u kept: its header write was not confirmed (checked by CRC at sync)", (unsigned)w->hdr.id);
    } else {
        unlink(w->path); /* too short (under 0.6 s), test hold discarded, or the data write failed before any header */
        if (!info.discard && info.keep) {
            ESP_LOGW(TAG, "clip %u not saved (storage write failed)", (unsigned)w->hdr.id);
            note(CAPTURE_NOTE_STORAGE);
        }
    }
    store_set_recording(0); /* after the file is finished or gone */
    w->ok = false;
    atomic_fetch_sub(&s_pending_ends, 1);
}

static void writer_task(void *arg)
{
    static msg_t msg;
    static writer_t w = {.fd = -1};

    (void)arg;
    for (;;) {
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (msg.type == MSG_BEGIN) {
            writer_begin(&w, &msg);
        } else if (msg.type == MSG_DATA) {
            writer_data(&w, &msg);
        } else {
            writer_end(&w, &msg);
        }
    }
}

bool capture_init(void)
{
    const i2s_std_config_t i2s = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(WATCH_CLIP_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = BSP_I2S_MCLK, .bclk = BSP_I2S_SCLK, .ws = BSP_I2S_LCLK, .dout = BSP_I2S_DOUT,
                     .din = BSP_I2S_DSIN},
    };

    s_queue = xQueueCreate(QUEUE_LEN, sizeof(msg_t));
    if (s_queue == NULL) {
        return false;
    }
    if (bsp_audio_init(&i2s) == ESP_OK) {
        s_mic = bsp_audio_codec_microphone_init();
        s_spk = bsp_audio_codec_speaker_init(); /* shares the duplex I2S initialised above; never calls bsp_audio_init again */
    }
    if (s_mic == NULL) {
        ESP_LOGW(TAG, "mic did not start: capture will say so");
    } else if (mic_open()) {
        esp_codec_dev_close(s_mic); atomic_store(&s_mic_is_open, false); /* one open/close leaves the ES7210 powered down until she records */
    }
    if (s_spk == NULL) {
        ESP_LOGW(TAG, "speaker did not start: capture sounds off");
    } else {
        esp_codec_dev_sample_info_t fs = {.sample_rate = WATCH_CLIP_RATE, .channel = 2, .bits_per_sample = 16};
        esp_codec_dev_set_out_vol(s_spk, WATCH_SOUND_VOLUME);
        if (esp_codec_dev_open(s_spk, &fs) == ESP_CODEC_DEV_OK) {
            esp_codec_dev_close(s_spk); /* leaves ES8311 and PA powered down until a sound plays */
        }
    }
    xTaskCreate(writer_task, "clip_wr", 6144, NULL, 5, NULL);
    xTaskCreate(audio_task, "clip_mic", 5120, NULL, 6, &s_audio_task); /* 0.6.4: +1 KB, it formats the hold's line */
    if (s_spk != NULL) {
        xTaskCreate(sound_task, "clip_snd", 3072, NULL, 5, &s_sound_task);
    }
    return s_mic != NULL;
}

void capture_set_want(bool want)
{
    if (want && !atomic_load(&s_want)) {
        atomic_store(&s_want_at_ms, (unsigned)now_ms()); /* before the want: the audio task reads it after */
        atomic_fetch_add(&s_press_seq, 1);
    }
    if (atomic_exchange(&s_want, want) != want && want && s_audio_task != NULL) {
        xTaskNotifyGive(s_audio_task);
    }
}

void capture_set_blips(unsigned blips)
{
    atomic_store(&s_blips, blips);
}

void capture_set_quiet(bool quiet)
{
    atomic_store(&s_quiet, quiet);
}

void capture_set_ask(bool ask, bool voice)
{
    atomic_store(&s_ask_voice, voice);
    atomic_store(&s_ask_want, ask);
}

bool capture_mic_open(void)
{
    return atomic_load(&s_mic_is_open);
}

bool capture_spk_begin(void)
{
    esp_codec_dev_sample_info_t fs = {.sample_rate = WATCH_CLIP_RATE, .channel = 2, .bits_per_sample = 16};

    if (s_spk == NULL || atomic_exchange(&s_spk_busy, true)) {
        return false;
    }
    /* 0.6.6: never open the TX side beside a live (or just wanted) recording: it reclocks the shared duplex I2S.
     * Round 2: s_spk_busy is taken FIRST (above), and only then are the mic's flags looked at; mic_open does the
     * reverse (see its comment), so one of the two always sees the other. */
    if (!wau_spk_may_open(atomic_load(&s_want), atomic_load(&s_mic_is_open), atomic_load(&s_mic_opening))) {
        atomic_store(&s_spk_busy, false);
        return false;
    }
    if (esp_codec_dev_open(s_spk, &fs) != ESP_CODEC_DEV_OK) {
        esp_codec_dev_close(s_spk); /* a half-open codec must not leave the PA on */
        atomic_store(&s_spk_busy, false);
        return false;
    }
    esp_codec_dev_set_out_vol(s_spk, WATCH_SOUND_VOLUME); /* after open, which may reset the DAC volume */
    return true;
}

bool capture_spk_write(const int16_t *stereo, size_t frames)
{
    return esp_codec_dev_write(s_spk, (void *)stereo, (int)(frames * 2u * sizeof(int16_t))) == ESP_CODEC_DEV_OK;
}

void capture_spk_end(void)
{
    esp_codec_dev_close(s_spk); /* PA and DAC off between sounds */
    atomic_store(&s_spk_busy, false);
}

void capture_set_test_input(bool sim_injecting, bool phys_pressed)
{
    atomic_store(&s_sim_injecting, sim_injecting);
    atomic_store(&s_phys_down, phys_pressed);
    if (phys_pressed) {
        atomic_store(&s_phys_seen_hold, true);
    } else if (!sim_injecting && !atomic_load(&s_want)) {
        /* 0.6.9 review LOW: idle (no press, no injection, no hold wanted) ages the latch, so a short tap that never
         * became a hold cannot keep a later TEST clip */
        atomic_store(&s_phys_seen_hold, false);
    }
}

unsigned capture_holds_since(uint32_t after_seq, watch_hold_t *out, unsigned max)
{
    unsigned n = 0;

    portENTER_CRITICAL(&s_holds_mux);
    uint32_t newest = s_hold_seq;
    uint32_t first = after_seq + 1;
    if (after_seq > newest) {
        first = 1; /* (never: the counter only grows within a boot) */
    }
    if (newest >= HOLD_LOG && first + HOLD_LOG <= newest) {
        first = newest - HOLD_LOG + 1; /* older ones are gone */
    }
    for (uint32_t seq = first; seq <= newest && n < max; seq++) {
        out[n++] = s_holds[seq % HOLD_LOG];
    }
    portEXIT_CRITICAL(&s_holds_mux);
    return n;
}

bool capture_wanted(void)
{
    return atomic_load(&s_want);
}

void capture_get_view(capture_view_t *out)
{
    out->listening = atomic_load(&s_listening);
    out->busy = out->listening || atomic_load(&s_pending_ends) > 0;
    out->hold_ms = out->listening ? (uint32_t)(esp_timer_get_time() / 1000) - atomic_load(&s_hold_start_ms) : 0;
    out->level = (uint8_t)atomic_load(&s_level);
    out->saved_seq = atomic_load(&s_saved_seq);
    out->saved_samples = atomic_load(&s_saved_samples);
    out->note_seq = atomic_load(&s_note_seq);
    out->note = (capture_note_t)atomic_load(&s_note);
    out->ask = out->listening && atomic_load(&s_view_ask);
    out->ask_saved_seq = atomic_load(&s_ask_saved_seq);
    out->saved_ask = atomic_load(&s_saved_ask);
    out->ask_flags = (uint8_t)atomic_load(&s_ask_flags);
    out->ask_boot = atomic_load(&s_ask_boot);
    out->ask_id = atomic_load(&s_ask_id);
    out->ask_crc = atomic_load(&s_ask_crc);
}
