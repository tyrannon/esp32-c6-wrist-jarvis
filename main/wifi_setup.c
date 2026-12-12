#include "wifi_setup.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include "console.h"
#include "familiar_wifiline.h"
#include "familiar_wipe.h"
#include "watch_net.h"
#include "watch_wifiline.h"

static const char *TAG = "watch";

#define NVS_NAMESPACE "watchnet"
#define NVS_KEY "rec"
#define BLOB_BYTES (FAMILIAR_VOICEREC_OFFSET + FAMILIAR_VOICEREC_BYTES) /* 744 */

static SemaphoreHandle_t s_lock;
static familiar_wifirec_t s_rec; /* guarded by s_lock */
static atomic_bool s_paired;
static familiar_wifistage_t s_stage; /* link task only */
static uint32_t s_stage_at;
static uint8_t s_blob[BLOB_BYTES]; /* guarded by s_lock; wiped after every use */
static bool s_new_pair;            /* link task only: this line stored a new pairing */

static bool rec_paired(const familiar_wifirec_t *rec)
{
    return rec->count > 0 && rec->host[0] != '\0' && rec->port != 0 && rec->voice.paired;
}

static bool rec_empty(const familiar_wifirec_t *rec)
{
    return rec->count == 0 && rec->host[0] == '\0' && !rec->voice.paired;
}

/* Call with s_lock held. */
static bool erase_stored(void)
{
    nvs_handle_t nvs;

    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_erase_key(nvs, NVS_KEY);
    bool ok = (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return ok;
}

/* Call with s_lock held: writes s_rec, reads it back and compares. */
static bool save_locked(void)
{
    static uint8_t back[BLOB_BYTES];
    nvs_handle_t nvs;
    size_t len = sizeof(back);
    bool ok;

    if (rec_empty(&s_rec)) {
        ok = erase_stored();
        atomic_store(&s_paired, false);
        return ok;
    }
    memset(s_blob, 0, sizeof(s_blob));
    ok = familiar_wifirec_encode(&s_rec, s_blob, FAMILIAR_WIFIREC_BYTES) == FAMILIAR_WIFIREC_BYTES &&
         (!s_rec.voice.paired ||
          familiar_voicerec_encode(&s_rec.voice, s_blob + FAMILIAR_VOICEREC_OFFSET, FAMILIAR_VOICEREC_BYTES) ==
              FAMILIAR_VOICEREC_BYTES);
    if (ok && nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK) {
        ok = nvs_set_blob(nvs, NVS_KEY, s_blob, sizeof(s_blob)) == ESP_OK && nvs_commit(nvs) == ESP_OK &&
             nvs_get_blob(nvs, NVS_KEY, back, &len) == ESP_OK && len == sizeof(back) &&
             memcmp(back, s_blob, sizeof(back)) == 0;
        nvs_close(nvs);
    } else {
        ok = false;
    }
    familiar_wipe(s_blob, sizeof(s_blob));
    familiar_wipe(back, sizeof(back));
    if (ok) {
        atomic_store(&s_paired, rec_paired(&s_rec));
    }
    return ok;
}

/* Call with s_lock held: s_rec becomes what flash holds (empty when nothing valid is there). */
static bool load_locked(void)
{
    nvs_handle_t nvs;
    size_t len = sizeof(s_blob);
    bool ok = false;

    familiar_wipe(&s_rec, sizeof(s_rec));
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        ok = nvs_get_blob(nvs, NVS_KEY, s_blob, &len) == ESP_OK && len == sizeof(s_blob) &&
             familiar_wifirec_decode(s_blob, FAMILIAR_WIFIREC_BYTES, &s_rec) == FAMILIAR_WIFIREC_OK;
        if (ok) { /* a bad or absent block = unpaired; the networks beside it still load */
            (void)familiar_voicerec_decode(s_blob, sizeof(s_blob), FAMILIAR_VOICEREC_OFFSET, &s_rec.voice);
        }
        nvs_close(nvs);
    }
    familiar_wipe(s_blob, sizeof(s_blob));
    atomic_store(&s_paired, ok && rec_paired(&s_rec));
    return ok;
}

void wsetup_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool found = load_locked();
    unsigned count = s_rec.count;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "wifi store=%s networks=%u paired=%d", found ? "ok" : "none", count, wsetup_paired() ? 1 : 0);
}

bool wsetup_paired(void)
{
    return atomic_load(&s_paired);
}

bool wsetup_copy(familiar_wifirec_t *out)
{
    bool ok = false;

    memset(out, 0, sizeof(*out));
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (rec_paired(&s_rec)) {
        *out = s_rec;
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

/* ---- the vendored engine's world (link task, s_lock held) ---- */

static bool wl_load(void *ctx, familiar_wifirec_t *out)
{
    (void)ctx;
    *out = s_rec;
    return s_rec.count > 0 || s_rec.host[0] != '\0';
}

static bool wl_save(void *ctx, const familiar_wifirec_t *rec)
{
    (void)ctx;
    s_rec = *rec;
    if (save_locked()) {
        return true;
    }
    load_locked(); /* flash still holds the old record: RAM must agree */
    return false;
}

static bool wl_forget_all(void *ctx)
{
    (void)ctx;
    familiar_wipe(&s_rec, sizeof(s_rec));
    atomic_store(&s_paired, false);
    return erase_stored();
}

static void wl_emit(void *ctx, const char *line)
{
    (void)ctx;
    say("%s", line); /* the engine's replies never hold a password or its length */
}

static void handle_link(const wwl_cmd_t *cmd)
{
    if (cmd->kind != WWL_LINK) {
        say(WWL_PREFIX "WIFI LINK ERR bad_line");
        return;
    }
    memset(s_rec.host, 0, sizeof(s_rec.host));
    memcpy(s_rec.host, cmd->host, strlen(cmd->host));
    s_rec.port = cmd->port;
    if (save_locked()) {
        say(WWL_PREFIX "WIFI LINKED");
    } else {
        load_locked();
        say(WWL_PREFIX "WIFI LINK ERR save");
    }
}

/* The watch's long-term key is made here, from the radio's random numbers (watch_net turns the radio on for it). */
static void handle_pair(const wwl_cmd_t *cmd)
{
    static uint8_t priv[WWL_KEY_BYTES];
    static uint8_t pub[WWL_KEY_BYTES];
    static char reply[96];
    const char *err = NULL;

    if (cmd->kind != WWL_PAIR) {
        err = "bad_line";
    } else {
        xSemaphoreGive(s_lock); /* the key is made without the settings lock: a radio session may be copying them */
        wnet_key_t made = wnet_make_key(priv, pub);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (made == WNET_KEY_BUSY) {
            err = "busy"; /* she is recording: the radio stays off */
        } else if (made == WNET_KEY_RADIO) {
            err = "radio";
        } else if (made != WNET_KEY_OK) {
            err = "key";
        }
    }
    if (err == NULL) {
        s_rec.voice.paired = true;
        s_rec.voice.allowed = false;
        memcpy(s_rec.voice.mac_pub, cmd->mac_pub, WWL_KEY_BYTES);
        memcpy(s_rec.voice.psk, cmd->psk, WWL_KEY_BYTES);
        memcpy(s_rec.voice.board_priv, priv, WWL_KEY_BYTES);
        if (!save_locked()) {
            load_locked();
            err = "save";
        } else {
            s_new_pair = true;
        }
    }
    if (err != NULL) {
        say(WWL_PREFIX "WIFI PAIR ERR %s", err);
    } else {
        wwl_paired_line(reply, sizeof(reply), pub); /* the PUBLIC key: the only key that ever leaves */
        say("%s", reply);
    }
    familiar_wipe(priv, sizeof(priv));
    familiar_wipe(pub, sizeof(pub));
    familiar_wipe(reply, sizeof(reply));
}

static void handle_engine(const char *line)
{
    static const familiar_wifiline_ops_t ops = {wl_load, wl_save, wl_forget_all, wl_emit, NULL, WWL_PREFIX};
    familiar_wifiline_t cmd;
    char nak[96];

    if (familiar_wifiline_parse(line, WWL_PREFIX, &cmd) != FAMILIAR_WIFIPARSE_OK) {
        familiar_wifistage_clear(&s_stage);
        familiar_wifiline_format_nak(nak, sizeof(nak), WWL_PREFIX, 0, FAMILIAR_WIFIOP_NONE, "bad_line");
        say("%s", nak);
    } else if (cmd.op == FAMILIAR_WIFIOP_SCAN) { /* the radio is off unless it is syncing: no scans in 0.4.0 */
        familiar_wifiline_format_nak(nak, sizeof(nak), WWL_PREFIX, cmd.seq, FAMILIAR_WIFIOP_SCAN, "busy");
        say("%s", nak);
    } else {
        const familiar_wifiline_env_t env = {
            .joined_index = -1,
            .reason = wnet_session_up() ? "linked" : (rec_paired(&s_rec) ? "off" : "not_paired"),
            .source = (s_rec.count > 0 || s_rec.host[0] != '\0') ? 2 : 0,
        };
        familiar_wifiline_apply(&s_stage, &cmd, &ops, &env);
    }
}

void wsetup_handle_line(const char *line)
{
    static wwl_cmd_t cmd; /* static: it holds two keys; wiped below */
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

    if (s_lock == NULL) {
        return;
    }
    bool was_paired = wsetup_paired();
    s_new_pair = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    switch (wwl_parse(line, &cmd)) {
    case WWL_LINK:
    case WWL_LINK_BAD:
        handle_link(&cmd);
        break;
    case WWL_PAIR:
    case WWL_PAIR_BAD:
        handle_pair(&cmd);
        break;
    case WWL_FORGET:
        familiar_wifistage_clear(&s_stage);
        say(wl_forget_all(NULL) ? WWL_PREFIX "WIFI FORGOT" : WWL_PREFIX "WIFI FORGET ERR save");
        break;
    case WWL_ENGINE:
        if (s_stage.begun && (uint32_t)(now - s_stage_at) >= FAMILIAR_WIFISTAGE_IDLE_MS) {
            familiar_wifistage_clear(&s_stage);
        }
        s_stage_at = now;
        handle_engine(line);
        break;
    default:
        break;
    }
    xSemaphoreGive(s_lock);
    familiar_wipe(&cmd, sizeof(cmd));
    if (s_new_pair || wsetup_paired() != was_paired) {
        wnet_settings_changed(); /* a new pairing is tried at once (a forgotten one stops the radio by itself) */
    }
}

void wsetup_idle(void)
{
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

    if (s_stage.begun && (uint32_t)(now - s_stage_at) >= FAMILIAR_WIFISTAGE_IDLE_MS) {
        familiar_wifistage_clear(&s_stage);
    }
}
