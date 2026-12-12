#include "deck.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "console.h"
#include "rtc_pcf85063.h"
#include "store.h"
#include "watch_clip.h"
#include "watch_decode.h"

static const char *TAG = "watch";

#define ROOT BSP_SPIFFS_MOUNT_POINT
#define DECK_TXT ROOT "/d/deck.txt"
#define DECK_NEW ROOT "/d/deck.new"
#define RES_TXT ROOT "/d/res.txt"
#define RES_NEW ROOT "/d/res.new"
#define DONE_TXT ROOT "/d/done.txt"
#define LV_DRIVE "S:" /* LVGL's POSIX file driver (sdkconfig: letter 83) */

#define FREE_RESERVE (2u * 1024u * 1024u) /* a deck never takes the last 2 MB: they belong to the voice clips */
#define XBUF_LEN 1024
#define XFER_SILENCE_MS 10000
#define JOB_COUNT 12
#define CLEAN_BATCH 6
#define NO_CARD 0xFF
#define FILE_PATH_LEN 48

typedef enum { JOB_GRADE, JOB_PRIME, JOB_CLEAN } job_kind_t;

typedef struct {
    uint8_t kind;
    bool good;                  /* GRADE */
    char folder;                /* CLEAN */
    uint8_t a, b;               /* PRIME: the card on screen, and the one after it (NO_CARD = none) */
    uint32_t gen;               /* GRADE, PRIME: the deck it belongs to */
    char name[WC_NAME_LEN + 1]; /* GRADE */
    char id[WC_ID_MAX + 1];     /* GRADE */
} job_t;

/* s_mux: the deck in RAM (held for moments only: the screen takes it). */
static SemaphoreHandle_t s_mux;
static bool s_have;
static char s_name[WC_NAME_LEN + 1];
static char s_folder = 'd'; /* where the live deck's images are; a new deck goes to the other one */
static unsigned s_n;
static char s_ids[WC_MAX_CARDS][WC_ID_MAX + 1];
static wc_session_t s_sess;
static uint32_t s_gen;

/* s_fmux: res.txt, done.txt, deck.txt and the folders (held across flash work; never taken by the screen).
 * Order when both are needed: s_fmux, then s_mux. */
static SemaphoreHandle_t s_fmux;
static int s_res_fd = -1;
static int s_done_fd = -1;
static bool s_pend; /* a RESEND went out and waits for its RESACK */
static unsigned s_pend_k;
static uint32_t s_pend_crc;

static QueueHandle_t s_jobs;
static atomic_bool s_started;
static atomic_uint s_results;
static atomic_int s_clean; /* the folder the background task is emptying, or 0 */

/* The transfer in progress (link task only). */
static struct {
    bool active;
    char name[WC_NAME_LEN + 1];
    unsigned n;
    char folder;
    wc_img_t img;
    int fd; /* the image file being written, or -1 */
    char path[FILE_PATH_LEN];
    wc_a4_t a4;
    uint8_t *buf; /* XBUF_LEN, only while a transfer runs */
    size_t buf_len;
    bool listing; /* DECK END came: the DID lines are being collected */
    bool ids_bad;
    char (*ids)[WC_ID_MAX + 1]; /* n of them, only while a transfer runs */
    unsigned n_ids;
    int64_t last_ms;
} x = {.fd = -1};

static atomic_bool s_xfer_active; /* x.active, for other tasks (0.4.0: no radio while a deck comes in) */

bool deck_transfer_active(void)
{
    return atomic_load(&s_xfer_active);
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static char other_folder(char folder)
{
    return folder == 'd' ? 't' : 'd';
}

static void img_path(char *buf, size_t len, char folder, const char *id, char part)
{
    snprintf(buf, len, ROOT "/%c/%s_%c.bin", folder, id, part);
}

/* ---- reading a text file line by line ---- */

typedef struct {
    int fd;
    size_t len, at;
    char buf[96];
} lines_t;

static void lines_open(lines_t *r, int fd)
{
    r->fd = fd;
    r->len = r->at = 0;
}

/* false at the end. CR is dropped. A line longer than cap - 1 comes back empty (it is nobody's line). */
static bool lines_next(lines_t *r, char *out, size_t cap)
{
    size_t n = 0;
    bool over = false;
    bool any = false;

    for (;;) {
        if (r->at == r->len) {
            ssize_t got = r->fd >= 0 ? read(r->fd, r->buf, sizeof(r->buf)) : 0;
            if (got <= 0) {
                break;
            }
            r->len = (size_t)got;
            r->at = 0;
        }
        char c = r->buf[r->at++];
        any = true;
        if (c == '\n') {
            break;
        }
        if (c == '\r') {
            continue;
        }
        if (n + 1 < cap) {
            out[n++] = c;
        } else {
            over = true;
        }
    }
    out[over ? 0 : n] = '\0';
    return any;
}

static bool write_all(int fd, const char *data, size_t len)
{
    return write(fd, data, len) == (ssize_t)len;
}

/* ---- background jobs ---- */

static void queue_clean(char folder)
{
    job_t job = {.kind = JOB_CLEAN, .folder = folder};

    atomic_store(&s_clean, folder);
    xQueueSend(s_jobs, &job, 0);
}

/* Call with s_mux held. Asks for the files the next taps will need to be looked up ahead of time. */
static void queue_prime(void)
{
    int a = wc_session_peek(&s_sess, 0);
    int b = wc_session_peek(&s_sess, 1);
    job_t job = {.kind = JOB_PRIME, .gen = s_gen, .a = a < 0 ? NO_CARD : (uint8_t)a, .b = b < 0 ? NO_CARD : (uint8_t)b};

    if (a >= 0) {
        xQueueSend(s_jobs, &job, 0);
    }
}

/* Deletes up to CLEAN_BATCH image files of a folder. Call with s_fmux held. Returns how many it found
 * (0 = the folder is empty, or a file will not go). Never touches deck.txt, res.txt or done.txt. */
static unsigned clean_batch(char folder)
{
    char names[CLEAN_BATCH][WC_ID_MAX + 8];
    char path[FILE_PATH_LEN];
    char id[WC_ID_MAX + 1];
    char part;
    unsigned n = 0;
    struct dirent *e;

    snprintf(path, sizeof(path), ROOT "/%c", folder);
    DIR *dir = opendir(path);
    if (dir == NULL) {
        return 0;
    }
    while (n < CLEAN_BATCH && (e = readdir(dir)) != NULL) {
        if (wc_img_name_parse(e->d_name, id, &part)) {
            wc_img_name(names[n++], sizeof(names[0]), id, part);
        }
    }
    closedir(dir);
    for (unsigned i = 0; i < n; i++) {
        snprintf(path, sizeof(path), ROOT "/%c/%s", folder, names[i]);
        if (unlink(path) != 0) {
            return 0;
        }
    }
    return n;
}

static void job_clean(const job_t *job)
{
    for (;;) {
        xSemaphoreTake(s_fmux, portMAX_DELAY);
        /* A new transfer writes into this folder: it has emptied it itself and cancelled this job. */
        bool go = atomic_load(&s_clean) == job->folder && clean_batch(job->folder) > 0;
        if (!go && atomic_load(&s_clean) == job->folder) {
            atomic_store(&s_clean, 0);
        }
        xSemaphoreGive(s_fmux);
        if (!go) {
            return;
        }
        vTaskDelay(1);
    }
}

/* Looks the files up once, in the background, so the screen's own open finds them at once (SPIFFS remembers where
 * recently opened files are; the first lookup of a name scans the whole storage). */
static void job_prime(const job_t *job)
{
    char path[3][FILE_PATH_LEN];
    unsigned n = 0;

    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (s_have && job->gen == s_gen) {
        if (job->a < s_n) {
            img_path(path[n++], FILE_PATH_LEN, s_folder, s_ids[job->a], 'r');
            img_path(path[n++], FILE_PATH_LEN, s_folder, s_ids[job->a], 'm');
        }
        if (job->b < s_n) {
            img_path(path[n++], FILE_PATH_LEN, s_folder, s_ids[job->b], 'w');
        }
    }
    xSemaphoreGive(s_mux);
    for (unsigned i = 0; i < n; i++) {
        int fd = open(path[i], O_RDONLY);
        if (fd >= 0) {
            close(fd);
        }
        vTaskDelay(1);
    }
}

/* Appends one whole line and makes it durable. Call with s_fmux held. */
static bool append_line(int *fd, const char *path, const char *line, size_t len)
{
    if (*fd < 0) {
        *fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    }
    if (*fd >= 0 && write_all(*fd, line, len) && fsync(*fd) == 0) {
        return true;
    }
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
    return false;
}

static void job_grade(const job_t *job)
{
    char line[WC_RES_LINE_MAX];
    watch_time_t now;

    rtc_pcf85063_read(&now);
    int64_t at = watch_clip_time(now.valid, watch_time_to_epoch(&now), store_offset_min());
    int n = wc_res_store_line(line, sizeof(line) - 1, job->name, job->id, job->good, at);
    line[n++] = '\n';

    xSemaphoreTake(s_fmux, portMAX_DELAY);
    if (append_line(&s_res_fd, RES_TXT, line, (size_t)n)) {
        atomic_fetch_add(&s_results, 1);
    } else {
        ESP_LOGW(TAG, "cards: result not saved (%s %s)", job->name, job->id);
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool same_deck = s_have && job->gen == s_gen;
    xSemaphoreGive(s_mux);
    if (job->good && same_deck) { /* the deck cannot change here: its swap holds s_fmux */
        n = snprintf(line, sizeof(line), "%s\n", job->id);
        append_line(&s_done_fd, DONE_TXT, line, (size_t)n);
    }
    xSemaphoreGive(s_fmux);
}

static void worker_task(void *arg)
{
    job_t job;

    (void)arg;
    for (;;) {
        if (xQueueReceive(s_jobs, &job, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (job.kind) {
        case JOB_GRADE:
            job_grade(&job);
            break;
        case JOB_PRIME:
            job_prime(&job);
            break;
        default:
            job_clean(&job);
            break;
        }
    }
}

/* ---- the deck on flash ---- */

static bool file_exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

/* A rewrite is "new file complete, old one deleted, new one renamed". Whatever a power loss left: the old file if it
 * is still there, else the complete new one. */
static void recover_pair(const char *path, const char *path_new)
{
    if (file_exists(path)) {
        unlink(path_new);
    } else {
        rename(path_new, path);
    }
}

static bool write_deck_file(void)
{
    char line[32];
    int fd = open(DECK_NEW, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int n = snprintf(line, sizeof(line), "%s %c %u\n", x.name, x.folder, x.n);
    bool ok = fd >= 0 && write_all(fd, line, (size_t)n);

    for (unsigned i = 0; ok && i < x.n; i++) {
        n = snprintf(line, sizeof(line), "%s\n", x.ids[i]);
        ok = write_all(fd, line, (size_t)n);
    }
    ok = ok && fsync(fd) == 0;
    if (fd >= 0) {
        ok = close(fd) == 0 && ok;
    }
    return ok;
}

/* Fills s_name, s_folder, s_n and s_ids from deck.txt. Only before s_have is set (nobody reads them then). */
static bool load_deck_file(void)
{
    char line[32];
    char name[WC_NAME_LEN + 2] = "";
    char folder = 0;
    unsigned n = 0;
    unsigned got = 0;
    lines_t r;
    int fd = open(DECK_TXT, O_RDONLY);

    if (fd < 0) {
        return false;
    }
    lines_open(&r, fd);
    bool ok = lines_next(&r, line, sizeof(line)) && sscanf(line, "%10s %c %u", name, &folder, &n) == 3 &&
              wc_deck_name_ok(name) && (folder == 'd' || folder == 't') && n >= 1 && n <= WC_MAX_CARDS;
    while (ok && got < n && lines_next(&r, line, sizeof(line))) {
        ok = wc_id_ok(line);
        if (ok) {
            memcpy(s_ids[got++], line, strlen(line) + 1);
        }
    }
    close(fd);
    if (!ok || got != n) {
        return false;
    }
    memcpy(s_name, name, sizeof(s_name));
    s_folder = folder;
    s_n = n;
    return true;
}

static void load_done_file(void)
{
    char line[WC_ID_MAX + 4];
    lines_t r;
    int fd = open(DONE_TXT, O_RDONLY);

    if (fd < 0) {
        return;
    }
    lines_open(&r, fd);
    while (lines_next(&r, line, sizeof(line))) {
        for (unsigned i = 0; i < s_n; i++) {
            if (strcmp(line, s_ids[i]) == 0) {
                wc_session_mark_done(&s_sess, i);
                break;
            }
        }
    }
    close(fd);
}

/* Counts the grades waiting in res.txt. A last line cut short by a power loss gets its newline, so the next grade
 * does not run into it. */
static void load_results(void)
{
    char line[WC_RES_LINE_MAX];
    char rid[WC_RID_LEN + 1];
    char last = '\n';
    bool good;
    int64_t at;
    unsigned n = 0;
    lines_t r;
    int fd = open(RES_TXT, O_RDONLY);

    if (fd < 0) {
        return;
    }
    lines_open(&r, fd);
    while (lines_next(&r, line, sizeof(line))) {
        if (wc_res_store_parse(line, rid, &good, &at)) {
            n++;
        }
    }
    if (lseek(fd, -1, SEEK_END) >= 0 && read(fd, &last, 1) != 1) {
        last = '\n';
    }
    close(fd);
    if (last != '\n') {
        append_line(&s_res_fd, RES_TXT, "\n", 1);
    }
    atomic_store(&s_results, n);
}

void deck_init(void)
{
    s_mux = xSemaphoreCreateMutex();
    s_fmux = xSemaphoreCreateMutex();
    s_jobs = xQueueCreate(JOB_COUNT, sizeof(job_t));
}

void deck_start(void)
{
    recover_pair(DECK_TXT, DECK_NEW);
    recover_pair(RES_TXT, RES_NEW);
    bool have = load_deck_file();
    if (have) {
        wc_session_init(&s_sess, s_n);
        load_done_file();
    }
    load_results();

    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_have = have;
    s_gen++;
    xSemaphoreGive(s_mux);
    /* The same priority as the main loop (hold-to-talk): the two share the processor, flash work never starves it. */
    xTaskCreate(worker_task, "cards", 4096, NULL, 1, NULL);
    queue_clean(other_folder(s_folder)); /* what a broken-off transfer or an unfinished clean-up left */
    atomic_store(&s_started, true);
}

/* ---- the screen's side ---- */

void deck_info(deck_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->results = atomic_load(&s_results);
    if (!atomic_load(&s_started)) {
        return;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    out->gen = s_gen;
    out->have = s_have;
    if (s_have) {
        memcpy(out->name, s_name, sizeof(out->name));
        out->n = s_n;
        out->left = s_sess.left;
    }
    xSemaphoreGive(s_mux);
}

bool deck_open(void)
{
    bool ok = false;

    if (!atomic_load(&s_started)) {
        return false;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (s_have) {
        if (wc_session_peek(&s_sess, 0) < 0) {
            wc_session_start(&s_sess);
        }
        ok = wc_session_peek(&s_sess, 0) >= 0;
        if (ok) {
            queue_prime();
        }
    }
    xSemaphoreGive(s_mux);
    return ok;
}

bool deck_current(deck_card_t *out)
{
    int card = -1;

    if (!atomic_load(&s_started)) {
        return false;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (s_have && (card = wc_session_peek(&s_sess, 0)) >= 0) {
        snprintf(out->w, sizeof(out->w), LV_DRIVE ROOT "/%c/%s_w.bin", s_folder, s_ids[card]);
        snprintf(out->r, sizeof(out->r), LV_DRIVE ROOT "/%c/%s_r.bin", s_folder, s_ids[card]);
        snprintf(out->m, sizeof(out->m), LV_DRIVE ROOT "/%c/%s_m.bin", s_folder, s_ids[card]);
    }
    xSemaphoreGive(s_mux);
    return card >= 0;
}

bool deck_grade(bool good)
{
    job_t job = {.kind = JOB_GRADE, .good = good};
    bool ok = false;
    int card;

    if (!atomic_load(&s_started)) {
        return false;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (s_have && (card = wc_session_peek(&s_sess, 0)) >= 0) {
        job.gen = s_gen;
        memcpy(job.name, s_name, sizeof(job.name));
        memcpy(job.id, s_ids[card], sizeof(job.id));
        /* The grade counts only once it is on its way to flash: a full queue means "tap again". */
        ok = xQueueSend(s_jobs, &job, 0) == pdTRUE;
        if (ok) {
            wc_session_grade(&s_sess, good);
            queue_prime();
        }
    }
    xSemaphoreGive(s_mux);
    return ok;
}

/* ---- results over the cable ---- */

static void handle_results(void)
{
    char line[WC_RES_LINE_MAX];
    char wire[WC_RES_LINE_MAX + 16];
    char rid[WC_RID_LEN + 1];
    unsigned k = 0;
    uint32_t crc = 0;
    bool good;
    bool ok = true;
    int64_t at;
    lines_t r;

    xSemaphoreTake(s_fmux, portMAX_DELAY);
    int fd = atomic_load(&s_started) ? open(RES_TXT, O_RDONLY) : -1;
    lines_open(&r, fd);
    while (ok && lines_next(&r, line, sizeof(line))) {
        if (!wc_res_store_parse(line, rid, &good, &at)) {
            continue;
        }
        wc_res_wire(wire, sizeof(wire), rid, good, at);
        ok = say("WATCH1 RES %s", wire);
        crc = wc_res_crc_add(crc, k, wire);
        k++;
    }
    if (fd >= 0) {
        close(fd);
    }
    s_pend = ok;
    s_pend_k = k;
    s_pend_crc = crc;
    if (ok) {
        say("WATCH1 RESEND n=%u crc=%08lx", k, (unsigned long)crc);
    }
    xSemaphoreGive(s_fmux);
}

/* Takes the first k grades out of res.txt, but only if they still are the lines the ACK's crc was made of; grades
 * made since stay. Call with s_fmux held. false = nothing was removed. */
static bool results_drop(unsigned k, uint32_t crc)
{
    char line[WC_RES_LINE_MAX];
    char wire[WC_RES_LINE_MAX + 16];
    char rid[WC_RID_LEN + 1];
    unsigned seen = 0;
    unsigned kept = 0;
    uint32_t run = 0;
    bool good;
    int64_t at;
    lines_t r;

    if (s_res_fd >= 0) {
        close(s_res_fd);
        s_res_fd = -1;
    }
    int in = open(RES_TXT, O_RDONLY);
    int out = in >= 0 ? open(RES_NEW, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
    bool ok = out >= 0;

    lines_open(&r, in);
    while (ok && lines_next(&r, line, sizeof(line))) {
        if (!wc_res_store_parse(line, rid, &good, &at)) {
            continue; /* not a grade (a torn line): it goes */
        }
        if (seen < k) {
            wc_res_wire(wire, sizeof(wire), rid, good, at);
            run = wc_res_crc_add(run, seen, wire);
            seen++;
            continue;
        }
        size_t n = strlen(line);
        line[n++] = '\n';
        ok = write_all(out, line, n);
        kept++;
    }
    ok = ok && seen == k && run == crc && fsync(out) == 0;
    if (in >= 0) {
        close(in);
    }
    if (out >= 0) {
        ok = close(out) == 0 && ok;
    }
    if (!ok) {
        unlink(RES_NEW);
        return false;
    }
    unlink(RES_TXT);
    if (kept == 0) {
        unlink(RES_NEW);
    } else if (rename(RES_NEW, RES_TXT) != 0) {
        ESP_LOGW(TAG, "cards: results file not renamed"); /* the next boot finishes it (recover_pair) */
    }
    atomic_store(&s_results, kept);
    return true;
}

static void handle_resack(const wc_cmd_t *cmd)
{
    bool dropped = false;
    unsigned k = 0;

    xSemaphoreTake(s_fmux, portMAX_DELAY);
    if (s_pend && wc_resack_matches(cmd, s_pend_k, s_pend_crc)) { /* wrong n or crc: everything stays */
        k = s_pend_k;
        dropped = k == 0 || results_drop(k, s_pend_crc);
    }
    s_pend = false;
    xSemaphoreGive(s_fmux);
    if (dropped) {
        say("WATCH1 RESDONE n=%u", k);
    } else {
        say("WATCH1 RESKEEP");
    }
}

/* ---- a deck coming in ---- */

static bool xbuf_flush(void)
{
    bool ok = x.buf_len == 0 || write(x.fd, x.buf, x.buf_len) == (ssize_t)x.buf_len;

    x.buf_len = 0;
    vTaskDelay(1); /* the tasks below (hold-to-talk) get their turn; the Mac's bytes wait in the USB hardware */
    return ok;
}

/* An image that never got its IMGEND: its file goes. */
static void img_abandon(void)
{
    if (x.fd >= 0) {
        close(x.fd);
        x.fd = -1;
        unlink(x.path);
    }
    x.buf_len = 0;
}

static void xfer_close(bool clean)
{
    char folder = x.folder;
    bool was_active = x.active;

    img_abandon();
    free(x.buf);
    free(x.ids);
    memset(&x, 0, sizeof(x));
    x.fd = -1;
    atomic_store(&s_xfer_active, false);
    console_rx_hold(false);
    if (was_active && clean) {
        queue_clean(folder);
    }
}

static void xfer_begin(const wc_cmd_t *cmd)
{
    xfer_close(false);
    xSemaphoreTake(s_fmux, portMAX_DELAY);
    atomic_store(&s_clean, 0); /* this folder is ours now: a background clean-up of it stops */
    xSemaphoreTake(s_mux, portMAX_DELAY);
    char folder = other_folder(s_folder);
    xSemaphoreGive(s_mux);
    while (clean_batch(folder) > 0) {
        vTaskDelay(1);
    }
    xSemaphoreGive(s_fmux);

    x.buf = malloc(XBUF_LEN);
    x.ids = malloc((size_t)cmd->n * sizeof(x.ids[0]));
    if (x.buf == NULL || x.ids == NULL) {
        xfer_close(false);
        say("WATCH1 DECKERR mem");
        return;
    }
    memcpy(x.name, cmd->name, sizeof(x.name));
    x.n = cmd->n;
    x.folder = folder;
    x.last_ms = now_ms();
    x.active = true;
    atomic_store(&s_xfer_active, true);
    console_rx_hold(true);
    say("WATCH1 DECKREADY");
}

/* IMG (or a malformed one): the reply comes at its IMGEND. */
static void xfer_img(const wc_cmd_t *cmd)
{
    img_abandon();
    wc_img_begin(&x.img, cmd);
    if (!x.active || x.listing) {
        x.img.failed = true;
    }
    if (x.img.failed) {
        return;
    }
    if (store_free_bytes() < WC_BIN_HEADER_LEN + (unsigned long)cmd->w * cmd->h + FREE_RESERVE) {
        ESP_LOGW(TAG, "cards: no room for %s %c", cmd->id, cmd->part);
        x.img.failed = true;
        return;
    }
    img_path(x.path, sizeof(x.path), x.folder, cmd->id, cmd->part);
    x.fd = open(x.path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (x.fd < 0) {
        x.img.failed = true;
        return;
    }
    wc_bin_header(x.buf, cmd->w, cmd->h);
    x.buf_len = WC_BIN_HEADER_LEN;
    wc_a4_reset(&x.a4, cmd->w);
}

static void xfer_data(const wc_cmd_t *cmd)
{
    if (x.fd < 0 || x.img.failed) {
        return;
    }
    if (cmd->kind != WC_ID || !wc_img_data(&x.img, cmd->data, cmd->data_len)) {
        x.img.failed = true;
        return;
    }
    if (x.buf_len + 2u * cmd->data_len > XBUF_LEN && !xbuf_flush()) {
        x.img.failed = true;
        return;
    }
    x.buf_len += wc_a4_expand(&x.a4, cmd->data, cmd->data_len, x.buf + x.buf_len);
}

static void xfer_imgend(const wc_cmd_t *cmd)
{
    bool ok = x.active && x.fd >= 0 && wc_img_end_ok(&x.img, cmd);
    const char *id = cmd->id[0] != '\0' ? cmd->id : (x.img.id[0] != '\0' ? x.img.id : "?");
    char part = cmd->part != 0 ? cmd->part : (x.img.part != 0 ? x.img.part : '?');

    if (x.fd >= 0) {
        ok = ok && xbuf_flush() && fsync(x.fd) == 0;
        ok = close(x.fd) == 0 && ok;
        x.fd = -1;
        if (!ok) {
            unlink(x.path);
        }
    }
    x.buf_len = 0;
    x.img.failed = true; /* this image is over: stray ID lines after it belong to nothing */
    if (ok) {
        say("WATCH1 IMGOK id=%s part=%c", id, part);
    } else {
        say("WATCH1 DECKERR img %s %c", id, part);
    }
}

static void xfer_end(const wc_cmd_t *cmd)
{
    if (!x.active) {
        say("WATCH1 DECKERR end");
        return;
    }
    img_abandon();
    if (cmd->kind != WC_DECK_END || strcmp(cmd->name, x.name) != 0 || cmd->n != x.n) {
        say("WATCH1 DECKERR end");
        xfer_close(true);
        return;
    }
    x.listing = true;
    x.ids_bad = false;
    x.n_ids = 0;
}

static void xfer_did(const wc_cmd_t *cmd)
{
    if (!x.active || !x.listing) {
        return;
    }
    if (cmd->kind != WC_DID || x.n_ids >= x.n) {
        x.ids_bad = true;
        return;
    }
    memcpy(x.ids[x.n_ids++], cmd->id, sizeof(x.ids[0]));
}

/* Which of the listed cards' images are in the new folder: one pass over the directory. */
static void scan_parts(uint8_t *parts)
{
    char path[FILE_PATH_LEN];
    char id[WC_ID_MAX + 1];
    char part;
    struct dirent *e;

    snprintf(path, sizeof(path), ROOT "/%c", x.folder);
    DIR *dir = opendir(path);
    if (dir == NULL) {
        return;
    }
    while ((e = readdir(dir)) != NULL) {
        if (!wc_img_name_parse(e->d_name, id, &part)) {
            continue;
        }
        for (unsigned i = 0; i < x.n_ids; i++) {
            if (strcmp(id, x.ids[i]) == 0) {
                parts[i] |= (uint8_t)(1u << wc_part_index(part));
            }
        }
    }
    closedir(dir);
}

/* The new deck becomes the deck. Call with s_fmux held, and only for a complete deck. Until deck.txt is replaced
 * (its last step) the old deck is whole on flash; after it the new one is. *old_folder = what to clean up. */
static bool swap_in(char *old_folder)
{
    if (!write_deck_file()) {
        unlink(DECK_NEW);
        return false;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    *old_folder = s_folder;
    s_have = false; /* the screen leaves the cards */
    s_gen++;
    xSemaphoreGive(s_mux);

    if (s_done_fd >= 0) {
        close(s_done_fd);
        s_done_fd = -1;
    }
    unlink(DONE_TXT);
    unlink(DECK_TXT);
    if (rename(DECK_NEW, DECK_TXT) != 0) {
        ESP_LOGW(TAG, "cards: deck file not renamed"); /* the next boot finishes it (recover_pair) */
    }

    xSemaphoreTake(s_mux, portMAX_DELAY);
    memcpy(s_name, x.name, sizeof(s_name));
    s_folder = x.folder;
    s_n = x.n;
    memcpy(s_ids, x.ids, (size_t)x.n * sizeof(s_ids[0]));
    wc_session_init(&s_sess, s_n);
    s_have = true;
    s_gen++;
    xSemaphoreGive(s_mux);
    return true;
}

static void xfer_didend(void)
{
    uint8_t parts[WC_MAX_CARDS] = {0};
    wc_deck_check_t check = WC_DECK_COUNT;
    unsigned bad = 0;
    char old_folder = 0;
    bool swapped = false;

    if (!x.active || !x.listing) {
        say("WATCH1 DECKERR didend");
        xfer_close(true);
        return;
    }
    xSemaphoreTake(s_fmux, portMAX_DELAY);
    if (!x.ids_bad && x.n_ids == x.n) {
        scan_parts(parts);
        check = wc_deck_check(x.n, (const char (*)[WC_ID_MAX + 1])x.ids, x.n_ids, parts, &bad);
    }
    if (check == WC_DECK_OK) {
        swapped = swap_in(&old_folder);
    }
    xSemaphoreGive(s_fmux);

    if (swapped) {
        say("WATCH1 DECKOK name=%s n=%u", x.name, x.n);
        xfer_close(false);
        queue_clean(old_folder);
    } else if (check == WC_DECK_OK) {
        say("WATCH1 DECKERR swap");
        xfer_close(true);
    } else if (check == WC_DECK_COUNT) {
        say("WATCH1 DECKERR count");
        xfer_close(true);
    } else {
        say("WATCH1 DECKERR %s %s", wc_deck_check_text(check), x.ids[bad]);
        xfer_close(true);
    }
}

void deck_handle(const wc_cmd_t *cmd)
{
    wc_kind_t kind = cmd->kind == WC_BAD ? cmd->of : cmd->kind;
    bool bad = cmd->kind == WC_BAD;

    if (kind == WC_RESULTS) {
        handle_results();
        return;
    }
    if (kind == WC_RESACK) {
        handle_resack(cmd);
        return;
    }
    if (!atomic_load(&s_started)) {
        if (kind != WC_ID && kind != WC_IMG && kind != WC_DID) { /* one answer per step, as when it is ready */
            say("WATCH1 DECKERR notready");
        }
        return;
    }
    x.last_ms = now_ms();
    switch (kind) {
    case WC_DECK_BEGIN:
        if (bad) {
            say("WATCH1 DECKERR begin");
        } else {
            xfer_begin(cmd);
        }
        break;
    case WC_IMG:
        xfer_img(cmd);
        break;
    case WC_ID:
        xfer_data(cmd);
        break;
    case WC_IMGEND:
        xfer_imgend(cmd);
        break;
    case WC_DECK_END:
        xfer_end(cmd);
        break;
    case WC_DID:
        xfer_did(cmd);
        break;
    case WC_DIDEND:
        xfer_didend();
        break;
    default:
        break;
    }
}

void deck_idle(void)
{
    if (x.active && now_ms() - x.last_ms > XFER_SILENCE_MS) {
        say("WATCH1 DECKERR timeout");
        xfer_close(true);
    }
}
