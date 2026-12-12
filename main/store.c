#include "store.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "watch_nav.h"

static const char *TAG = "watch";

#define NVS_NAMESPACE "watch"
#define NVS_KEY_BOOT "boot"
#define NVS_KEY_OFFSET "off"
#define NVS_KEY_ROT "rot"       /* 0.5.1: the orientation, 0..3 (watch_layout.h) */
#define NVS_KEY_GLANCE "glance" /* 0.5.1: the last glance, a wg_glance_t */

static uint32_t s_boot;
static atomic_int s_offset_min;
static atomic_bool s_ready;
static atomic_uint s_clips;
static atomic_uint s_recording_id;
static atomic_uint s_rot;
static wg_glance_t s_glance; /* under s_glance_mux */
static portMUX_TYPE s_glance_mux = portMUX_INITIALIZER_UNLOCKED;
static atomic_uint s_glance_seq;
static atomic_int s_bright = WN_BRIGHT_DEFAULT; /* 0.6.0: Settings */
static atomic_bool s_nightf = true;
static atomic_bool s_voice; /* 0.6.8: Settings "Voice replies", never saved = Off */

void store_init(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_flash_init();

    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK || nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        ESP_LOGW(TAG, "nvs unavailable: boot counter not kept");
        return;
    }
    uint32_t boot = 0;
    int16_t off = 0;
    nvs_get_u32(nvs, NVS_KEY_BOOT, &boot);
    nvs_get_i16(nvs, NVS_KEY_OFFSET, &off);
    s_boot = boot + 1;
    if (off >= -WATCH_OFFSET_MAX_MIN && off <= WATCH_OFFSET_MAX_MIN) {
        atomic_store(&s_offset_min, off);
    }
    uint8_t rot = 0;
    wg_glance_t glance;
    size_t glance_len = sizeof(glance);
    if (nvs_get_u8(nvs, NVS_KEY_ROT, &rot) == ESP_OK && rot < 4) {
        atomic_store(&s_rot, rot);
    }
    if (nvs_get_blob(nvs, NVS_KEY_GLANCE, &glance, &glance_len) == ESP_OK && glance_len == sizeof(glance) &&
        wg_valid(&glance)) {
        s_glance = glance;
        atomic_store(&s_glance_seq, 1);
    }
    uint8_t bright = 0;
    uint8_t nightf = 1;
    bool bright_found = nvs_get_u8(nvs, WN_NVS_BRIGHT, &bright) == ESP_OK;
    bool nightf_found = nvs_get_u8(nvs, WN_NVS_NIGHTF, &nightf) == ESP_OK;
    atomic_store(&s_bright, wn_bright_from_saved(bright_found, bright));
    atomic_store(&s_nightf, wn_nightf_from_saved(nightf_found, nightf));
    uint8_t voice = 0;
    bool voice_found = nvs_get_u8(nvs, WN_NVS_VOICE, &voice) == ESP_OK;
    atomic_store(&s_voice, wn_voice_from_saved(voice_found, voice));
    nvs_set_u32(nvs, NVS_KEY_BOOT, s_boot);
    nvs_commit(nvs);
    nvs_close(nvs);
}

uint32_t store_boot(void)
{
    return s_boot;
}

int store_offset_min(void)
{
    return atomic_load(&s_offset_min);
}

void store_set_offset_min(int off_min)
{
    nvs_handle_t nvs;

    if (atomic_exchange(&s_offset_min, off_min) == off_min) {
        return; /* unchanged: no flash write every 20 s */
    }
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_i16(nvs, NVS_KEY_OFFSET, (int16_t)off_min);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

void store_clip_path(char *buf, size_t len, uint32_t boot, uint32_t id)
{
    char name[32];

    watch_clip_name(name, sizeof(name), boot, id);
    snprintf(buf, len, "%s/%s", BSP_SPIFFS_MOUNT_POINT, name);
}

typedef enum {
    CLIP_FINISHED,   /* a whole clip: *hdr is filled */
    CLIP_UNFINISHED, /* read fine, and it is not a clip: the header never went in (power lost mid-clip) */
    CLIP_UNREADABLE, /* could not be read, or its length disagrees with its header: kept, never sent */
} clip_state_t;

static clip_state_t read_header(const char *path, watch_clip_hdr_t *hdr)
{
    uint8_t raw[WATCH_CLIP_HEADER_LEN];
    struct stat st;
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        return CLIP_UNREADABLE;
    }
    ssize_t got = read(fd, raw, sizeof(raw));
    bool sized = fstat(fd, &st) == 0;
    close(fd);
    if (got < 0) {
        return CLIP_UNREADABLE;
    }
    /* DeepSeek 12-04: only the exact all-zero placeholder (or less) means "never finished". A header some other build
     * wrote, or one torn by a power loss, may sit on a whole recording: keep it (unreadable, not counted, not sent). */
    switch (watch_clip_classify(raw, (size_t)got, hdr)) {
    case WATCH_CLIP_UNFINISHED:
        return CLIP_UNFINISHED;
    case WATCH_CLIP_UNREADABLE:
        return CLIP_UNREADABLE;
    default:
        break;
    }
    return (sized && watch_clip_size_ok(hdr, (uint32_t)st.st_size)) ? CLIP_FINISHED : CLIP_UNREADABLE;
}

/* The smallest clip key above floor among the file names, or 0. key = boot << 32 | id. */
static uint64_t next_key(uint64_t floor)
{
    uint64_t best = 0;
    DIR *dir = opendir(BSP_SPIFFS_MOUNT_POINT);
    struct dirent *e;

    if (dir == NULL) {
        return 0;
    }
    while ((e = readdir(dir)) != NULL) {
        uint32_t boot, id;
        if (!watch_clip_parse_name(e->d_name, &boot, &id)) {
            continue;
        }
        uint64_t key = ((uint64_t)boot << 32) | id;
        if (key > floor && (best == 0 || key < best)) {
            best = key;
        }
    }
    closedir(dir);
    return best;
}

static bool next_clip(uint64_t *floor, watch_clip_hdr_t *hdr, char *path, size_t path_len)
{
    for (;;) {
        uint64_t key = next_key(*floor);
        if (key == 0) {
            return false;
        }
        uint32_t boot = (uint32_t)(key >> 32);
        uint32_t id = (uint32_t)key;
        *floor = key;
        /* Ask BEFORE reading the header: a file that exists and is not being recorded will not change any more,
         * so an unfinished header read after this point really is an abandoned file. */
        if (boot == s_boot && id == atomic_load(&s_recording_id)) {
            continue;
        }
        store_clip_path(path, path_len, boot, id);
        clip_state_t state = read_header(path, hdr);
        if (state == CLIP_FINISHED) {
            return true;
        }
        if (state == CLIP_UNFINISHED) {
            unlink(path); /* never became a clip: it is never sent, and its space comes back */
        }
    }
}

bool store_next_clip(uint64_t *floor, watch_clip_hdr_t *hdr, char *path, size_t path_len)
{
    return atomic_load(&s_ready) && next_clip(floor, hdr, path, path_len);
}

bool store_delete_clip(const char *path)
{
    if (unlink(path) != 0) {
        return false;
    }
    if (atomic_load(&s_clips) > 0) {
        atomic_fetch_sub(&s_clips, 1);
    }
    return true;
}

bool store_set_aside_clip(const char *path)
{
    char bad[STORE_PATH_LEN + 8];

    snprintf(bad, sizeof(bad), "%s.bad", path); /* ".wcl.bad" no longer parses as a clip name: kept, never sent */
    if (rename(path, bad) != 0) {
        return false;
    }
    if (atomic_load(&s_clips) > 0) {
        atomic_fetch_sub(&s_clips, 1);
    }
    return true;
}

void store_set_recording(uint32_t id)
{
    atomic_store(&s_recording_id, id);
}

void store_clip_added(void)
{
    atomic_fetch_add(&s_clips, 1);
}

/* A storage that mounts is mounted as in 0.2.0. One that does not (the first boot) is formatted by the BSP's mount,
 * which takes about two minutes of flash erasing that never blocks: at any priority above idle that starved the idle
 * task and tripped the task watchdog (0.2.0's first boot). So the format runs at the idle priority, where the
 * scheduler's time slicing gives the idle task (and its watchdog feed) every other tick. */
static bool mount_storage(void)
{
    const esp_vfs_spiffs_conf_t conf = {
        .base_path = BSP_SPIFFS_MOUNT_POINT,
        .partition_label = CONFIG_BSP_SPIFFS_PARTITION_LABEL,
        .max_files = CONFIG_BSP_SPIFFS_MAX_FILES,
        .format_if_mount_failed = false,
    };

    if (esp_vfs_spiffs_register(&conf) == ESP_OK) {
        return true;
    }
    UBaseType_t prio = uxTaskPriorityGet(NULL);
    ESP_LOGW(TAG, "storage is new: formatting (about 2 minutes)");
    vTaskPrioritySet(NULL, tskIDLE_PRIORITY);
    bool ok = bsp_spiffs_mount() == ESP_OK;
    vTaskPrioritySet(NULL, prio);
    return ok;
}

bool store_mount(void)
{
    watch_clip_hdr_t hdr;
    char path[STORE_PATH_LEN];
    uint64_t floor = 0;
    unsigned n = 0;

    if (!mount_storage()) {
        ESP_LOGW(TAG, "storage did not mount: capture is off");
        return false;
    }
    while (next_clip(&floor, &hdr, path, sizeof(path))) { /* also clears out unfinished files */
        n++;
    }
    atomic_store(&s_clips, n);
    atomic_store(&s_ready, true); /* only now may anything record or sync */
    return true;
}

bool store_ready(void)
{
    return atomic_load(&s_ready);
}

unsigned long store_free_bytes(void)
{
    size_t total = 0;
    size_t used = 0;

    if (!atomic_load(&s_ready) || esp_spiffs_info(CONFIG_BSP_SPIFFS_PARTITION_LABEL, &total, &used) != ESP_OK) {
        return 0;
    }
    return used < total ? (unsigned long)(total - used) : 0;
}

unsigned store_clip_count(void)
{
    return atomic_load(&s_clips);
}

/* ---- 0.5.1: the orientation and the last glance (NVS, namespace "watch") ---- */

uint8_t store_rot(void)
{
    return (uint8_t)atomic_load(&s_rot);
}

void store_set_rot(uint8_t rot)
{
    nvs_handle_t nvs;

    if (atomic_exchange(&s_rot, rot) == rot) {
        return;
    }
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_u8(nvs, NVS_KEY_ROT, rot);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

uint32_t store_glance_seq(void)
{
    return atomic_load(&s_glance_seq);
}

void store_glance_get(wg_glance_t *out)
{
    portENTER_CRITICAL(&s_glance_mux);
    *out = s_glance;
    portEXIT_CRITICAL(&s_glance_mux);
}

void store_glance_set(const wg_glance_t *glance)
{
    nvs_handle_t nvs;
    bool same;

    if (!wg_valid(glance)) {
        return;
    }
    portENTER_CRITICAL(&s_glance_mux);
    same = memcmp(&s_glance, glance, sizeof(s_glance)) == 0;
    s_glance = *glance;
    portEXIT_CRITICAL(&s_glance_mux);
    if (same) {
        return; /* nothing new: no flash write */
    }
    atomic_fetch_add(&s_glance_seq, 1);
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_blob(nvs, NVS_KEY_GLANCE, glance, sizeof(*glance)); /* so a reboot still shows it */
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

/* ---- 0.5.2: the crew and the day (RAM only: a reboot shows neither until the Mac says again) ---- */

static wf_crew_t s_crew; /* both under s_glance_mux */
static wf_day_t s_day;
static atomic_uint s_crew_seq;
static atomic_uint s_day_seq;

uint32_t store_crew_seq(void)
{
    return atomic_load(&s_crew_seq);
}

void store_crew_get(wf_crew_t *out)
{
    portENTER_CRITICAL(&s_glance_mux);
    *out = s_crew;
    portEXIT_CRITICAL(&s_glance_mux);
}

void store_crew_set(const wf_crew_t *crew)
{
    portENTER_CRITICAL(&s_glance_mux);
    s_crew = *crew;
    portEXIT_CRITICAL(&s_glance_mux);
    atomic_fetch_add(&s_crew_seq, 1);
}

uint32_t store_day_seq(void)
{
    return atomic_load(&s_day_seq);
}

void store_day_get(wf_day_t *out)
{
    portENTER_CRITICAL(&s_glance_mux);
    *out = s_day;
    portEXIT_CRITICAL(&s_glance_mux);
}

void store_day_set(const wf_day_t *day)
{
    portENTER_CRITICAL(&s_glance_mux);
    s_day = *day;
    portEXIT_CRITICAL(&s_glance_mux);
    atomic_fetch_add(&s_day_seq, 1);
}

/* ---- 0.6.0: Settings (NVS, namespace "watch"; the keys are watch_nav.h's) ---- */

static void save_u8(const char *key, uint8_t value)
{
    nvs_handle_t nvs;

    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_u8(nvs, key, value);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
}

int store_bright(void)
{
    return atomic_load(&s_bright);
}

void store_set_bright(int percent)
{
    percent = wn_bright_from_saved(true, percent);
    if (atomic_exchange(&s_bright, percent) != percent) {
        save_u8(WN_NVS_BRIGHT, (uint8_t)percent);
    }
}

bool store_nightf(void)
{
    return atomic_load(&s_nightf);
}

void store_set_nightf(bool on)
{
    if (atomic_exchange(&s_nightf, on) != on) {
        save_u8(WN_NVS_NIGHTF, on ? 1 : 0);
    }
}

bool store_voice(void)
{
    return atomic_load(&s_voice);
}

void store_set_voice(bool on)
{
    if (atomic_exchange(&s_voice, on) != on) {
        save_u8(WN_NVS_VOICE, on ? 1 : 0);
    }
}
