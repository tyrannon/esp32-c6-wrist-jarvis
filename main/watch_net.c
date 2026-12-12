#include "watch_net.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "ask.h"
#include "capture.h"
#include "console.h"
#include "deck.h"
#include "familiar_mdns.h"
#include "familiar_wipe.h"
#include "link.h"
#include "store.h"
#include "vlink.h"
#include "watch_netpolicy.h"
#include "watch_proto.h"
#include "watch_wifiline.h"
#include "wifi_setup.h"

/* Ultron's proven client (firmware/main/warden_net.c) in the watch's shape: the same join, the same one-shot mDNS,
 * the same non-blocking connect, the same handshake order and the same "every wait is a short slice that looks for a
 * reason to stop". What differs: the radio is off between syncs (init once, start/stop per sync; driver + netif stay
 * across syncs unless released for the cards), the task lives only as long as the sync, the reason to stop is the
 * microphone and the policy (not the cable), and the Mac drives the session with the cable protocol. */

static const char *TAG = "watch";

#define NET_TASK_STACK 8192 /* the vlink README asks for at least 6 KB for a handshake; the line handlers run here too */
#define NET_TASK_PRIORITY 1 /* with the main loop (time-sliced): a handshake's arithmetic never delays a hold */
#define KEY_TASK_STACK 7168
#define NET_SLICE_MS 50U    /* every wait looks at the microphone this often */
#define NET_JOIN_MS 15000U
#define NET_CONNECT_MS 5000U
#define NET_HANDSHAKE_MS 5000U
#define NET_SEND_MS 5000U
#define NET_MDNS_TRY_MS 1000U
#define NET_IDLE_MS 15000U  /* a session in which the Mac says nothing this long is over */
#define NET_REC_MAX 528U    /* one record = one protocol line (512 at most) + its tag; nothing longer is ours */
#define NET_HEAP_NEED (48U * 1024U)  /* less free heap than this before the radio: do not even try */
#define NET_HEAP_FLOOR (12U * 1024U) /* less than this while it runs: stop, so the minimum stays above 10 KB */
#define KEY_LOCK_WAIT_MS 5000U
#define NET_STOP_WAIT_MS 1000U /* how long radio_stop waits for STA_DISCONNECTED and STA_STOP */
/* 0.6.4 (design rule 12-05): 0 = a hold opens the mic at once and the radio stops beside it (orderly, as in 0.6.3: the
 * disconnect/stop sequence is NOT shortened, that was the 0.6.2 panic). 1 = the 0.4.0..0.6.3 wait. */
#define WNET_MIC_WAITS_FOR_RADIO 0
#define NET_HOLD_LINES 4U      /* at most this many hold records go out after one HELLO */
/* 0.6.5: 1 = a net task that is still running 2 min after it was told to stop restarts the watch (when no hold, no
 * clip being written and no cable sync is on). 0 = it is only logged. */
#define NET_STUCK_RESTART 0

#define BIT_GOT_IP BIT0
#define BIT_LOST BIT1
#define BIT_STA_STOP BIT2

#define EV_LINKED 1U
#define EV_ENDED 2U
#define EV_ENDED_LINKED 4U

typedef struct {
    familiar_wifirec_t rec; /* a copy: pairing lines never change a session under it */
    vl_session_t vl;
    uint8_t rx[2U + NET_REC_MAX];
    size_t rx_len;
    uint8_t tx[2U + NET_REC_MAX];
    uint8_t plain[NET_REC_MAX];
    char line[WATCH_LINE_MAX + 1];
} net_ctx_t;

typedef struct {
    uint8_t *priv;
    uint8_t *pub;
    wnet_key_t result;
    SemaphoreHandle_t done;
} key_job_t;

/* The hard rule's state: one critical section around every look and every change. */
static wnp_gate_t s_gate;
static portMUX_TYPE s_gate_mux = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t s_radio_lock; /* who may run the radio: the sync task or a pairing's key */
static EventGroupHandle_t s_wifi_events;
static bool s_base_ready;
static atomic_bool s_wifi_inited; /* driver + STA netif initialized once per boot (written under s_radio_lock) */
static esp_netif_t *s_netif;  /* single STA netif kept across syncs (s_radio_lock held) */
static bool s_radio_running;  /* between esp_wifi_start and radio_stop (s_radio_lock held) */
static bool s_sta_stopped;    /* true once WIFI_EVENT_STA_STOP was seen on the last stop (s_radio_lock held) */
static bool s_idle_heap_logged; /* heap_line("idle") logged once after the first orderly stop */
/* 0.6.4: the last orderly stop, for the Mac's log (written under s_radio_lock by the task that stops the radio, read
 * by the next sync's task under the same lock) */
static struct {
    uint32_t seq;     /* +1 per stop of a joined radio */
    uint32_t sent;    /* the seq the Mac was given */
    uint32_t up_ms;
    uint32_t disc_ms; /* esp_wifi_disconnect -> STA_DISCONNECTED */
    uint32_t stop_ms; /* esp_wifi_stop -> STA_STOP */
    bool disc_timeout;
    bool stop_timeout;
    bool mic;         /* a hold was on while it stopped (0.6.4: the mic was open beside it for disc_ms + stop_ms) */
} s_last_stop;

/* main loop <-> net task */
static wnp_t s_policy; /* main loop only */
static atomic_bool s_task_running;
static atomic_bool s_stop;
static atomic_bool s_key_wants; /* a pairing needs the radio for itself: the session ends */
static atomic_uint s_events;
static atomic_bool s_session_up;
static atomic_bool s_reset;
static atomic_bool s_usb;
static atomic_bool s_vbat_known;
static atomic_int s_vbat_mv;
static atomic_bool s_cards_open;
static uint32_t s_seen_saved; /* main loop only */
static uint32_t s_seen_ask;   /* main loop only: 0.6.8, the ask clips counted so far */

/* 0.6.7: boot reason + cell voltage at boot, sent once per boot on the next Wi-Fi sync */
static atomic_uint s_boot_num;
static atomic_int s_boot_reset;
static atomic_int s_boot_vbat = -1;
static bool s_boot_sent; /* net task only */

/* 0.6.5: attempts that never became a session since the Mac was last told, and why the newest did not (the net
 * task that ran it writes; the next sync's net task reads and clears: s_radio_lock orders them) */
static unsigned s_fails;
static const char *s_fail_why = "-";
static unsigned s_heals_told; /* link_heals() as the Mac last heard it */
static wnp_dog_t s_dog;       /* main loop only */

/* net task only */
static net_ctx_t *s_ctx;
static int s_sock = -1;
static const char *s_dead; /* why the session is over (NULL = it is not) */
static unsigned s_dropped;
static bool s_clip_noted;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void heap_line(const char *step)
{
    ESP_LOGI(TAG, "wifi heap %s free=%u min=%u", step, (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size());
}

/* ---- the gate ---- */

static bool gate_radio_begin(void)
{
    portENTER_CRITICAL(&s_gate_mux);
    bool ok = wnp_gate_radio_begin(&s_gate);
    portEXIT_CRITICAL(&s_gate_mux);
    return ok;
}

static void gate_radio_end(void)
{
    portENTER_CRITICAL(&s_gate_mux);
    wnp_gate_radio_end(&s_gate);
    portEXIT_CRITICAL(&s_gate_mux);
}

static bool gate_mic_wants(void)
{
    portENTER_CRITICAL(&s_gate_mux);
    bool wants = wnp_gate_radio_must_stop(&s_gate);
    portEXIT_CRITICAL(&s_gate_mux);
    return wants;
}

bool wnet_mic_claim(bool (*still_wanted)(void), bool *radio_was_on)
{
    portENTER_CRITICAL(&s_gate_mux);
    bool was_on = wnp_gate_radio_is_on(&s_gate);
    wnp_gate_mic_ask(&s_gate); /* from here no radio starts, and one that runs sees "stop" in its next slice */
    portEXIT_CRITICAL(&s_gate_mux);
    if (radio_was_on != NULL) {
        *radio_was_on = was_on;
    }
#if !WNET_MIC_WAITS_FOR_RADIO
    (void)still_wanted;
    return true;
#else
    for (;;) {
        portENTER_CRITICAL(&s_gate_mux);
        bool may = wnp_gate_mic_may_open(&s_gate);
        portEXIT_CRITICAL(&s_gate_mux);
        if (may) {
            return true;
        }
        if (still_wanted != NULL && !still_wanted()) {
            wnet_mic_release();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
#endif
}

void wnet_mic_release(void)
{
    portENTER_CRITICAL(&s_gate_mux);
    wnp_gate_mic_done(&s_gate);
    portEXIT_CRITICAL(&s_gate_mux);
}

/* Every wait in the net task ends on this: the main loop's STOP, a hold, a pairing, or the heap near its floor. */
static bool stop_wanted(void)
{
    if (atomic_load(&s_stop) || atomic_load(&s_key_wants) || gate_mic_wants()) {
        return true;
    }
    if (esp_get_free_heap_size() < NET_HEAP_FLOOR) {
        if (!atomic_exchange(&s_stop, true)) {
            ESP_LOGW(TAG, "wifi stopped: heap free=%u", (unsigned)esp_get_free_heap_size());
        }
        return true;
    }
    return false;
}

/* ---- the radio ---- */

static void close_socket(void);

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_events, BIT_GOT_IP);
        xEventGroupSetBits(s_wifi_events, BIT_LOST);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        xEventGroupClearBits(s_wifi_events, BIT_GOT_IP);
        xEventGroupSetBits(s_wifi_events, BIT_STA_STOP);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupClearBits(s_wifi_events, BIT_LOST);
        xEventGroupSetBits(s_wifi_events, BIT_GOT_IP);
    }
}

/* Once: lwIP, the event loop and our handlers (they stay for the boot). s_radio_lock held. */
static bool base_ready(void)
{
    if (s_base_ready) {
        return true;
    }
    if (s_wifi_events == NULL) {
        s_wifi_events = xEventGroupCreate();
    }
    esp_err_t loop = esp_event_loop_create_default();
    s_base_ready = s_wifi_events != NULL && esp_netif_init() == ESP_OK &&
                   (loop == ESP_OK || loop == ESP_ERR_INVALID_STATE) &&
                   esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_event, NULL) == ESP_OK &&
                   esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_STOP, wifi_event, NULL) == ESP_OK &&
                   esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL) == ESP_OK;
    return s_base_ready;
}

/* Once per boot (or again after wnet_release_ram): init the Wi-Fi driver and its single STA netif, and keep them
 * across syncs. Repeated deinit/destroy races with the C6 Wi-Fi driver (ieee80211_output_do panic). Nothing is kept
 * in NVS by the driver. s_radio_lock held. */
static bool radio_init_once(void)
{
    if (atomic_load(&s_wifi_inited)) {
        return true;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();

    cfg.nvs_enable = 0;
    if (!base_ready() || esp_wifi_init(&cfg) != ESP_OK) {
        return false;
    }
    s_netif = esp_netif_create_default_wifi_sta();
    if (s_netif == NULL || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) {
        if (s_netif != NULL) {
            esp_netif_destroy_default_wifi(s_netif);
            s_netif = NULL;
        }
        esp_wifi_deinit();
        return false;
    }
    atomic_store(&s_wifi_inited, true);
    s_sta_stopped = false;
    return true;
}

/* Up: ensure the driver is initialized once, start the RF, and keep power save off for the short sync. s_radio_lock held. */
static bool radio_up(void)
{
    if (!radio_init_once()) {
        return false;
    }
    xEventGroupClearBits(s_wifi_events, BIT_GOT_IP | BIT_LOST | BIT_STA_STOP);
    if (esp_wifi_start() != ESP_OK) {
        return false;
    }
    s_radio_running = true;
    s_sta_stopped = false;
    /* WIFI_PS_NONE: MIN_MODEM races with teardown in the C6 Wi-Fi driver. Costs a bit more battery while active,
     * which is acceptable because the radio is only up for short syncs. */
    esp_wifi_set_ps(WIFI_PS_NONE);
    return true;
}

/* Orderly stop: socket already closed. When joined (an IP was got in this attempt), clear BIT_LOST and disconnect,
 * waiting for the fresh STA_DISCONNECTED edge; when not joined (pairing key path or failed join), skip the wait.
 * Then stop and wait for STA_STOP. The driver and STA netif stay initialized for the rest of the boot (never
 * deinit/destroy in the normal path). s_radio_lock held. */
static void radio_stop(bool joined)
{
    uint32_t t0;
    esp_err_t err;
    EventBits_t bits;

    close_socket(); /* defensive: net_task closed it after attempt(), and no other task touches s_sock */
    bool mic = gate_mic_wants();
    uint32_t disc_ms = 0;
    bool disc_timeout = false;
    if (joined) {
        /* Clear any leftover BIT_LOST from an earlier failed join so we wait for this disconnect's fresh edge. */
        xEventGroupClearBits(s_wifi_events, BIT_LOST);
        t0 = now_ms();
        err = esp_wifi_disconnect();
        bits = 0;
        if (err == ESP_OK) {
            bits = xEventGroupWaitBits(s_wifi_events, BIT_LOST, pdFALSE, pdFALSE, pdMS_TO_TICKS(NET_STOP_WAIT_MS));
        }
        bool disc_ok = (bits & BIT_LOST) != 0;
        disc_ms = now_ms() - t0;
        disc_timeout = !disc_ok;
        ESP_LOGI(TAG, "wifi stop: disconnect ms=%u timeout=%d", (unsigned)disc_ms, disc_ok ? 0 : 1);
    } else {
        ESP_LOGI(TAG, "wifi stop: no session");
    }

    xEventGroupClearBits(s_wifi_events, BIT_STA_STOP);
    t0 = now_ms();
    err = esp_wifi_stop();
    bits = 0;
    if (err == ESP_OK) {
        bits = xEventGroupWaitBits(s_wifi_events, BIT_STA_STOP, pdFALSE, pdFALSE, pdMS_TO_TICKS(NET_STOP_WAIT_MS));
    }
    bool stop_ok = (bits & BIT_STA_STOP) != 0;
    ESP_LOGI(TAG, "wifi stop: stopped ms=%u timeout=%d", (unsigned)(now_ms() - t0), stop_ok ? 0 : 1);

    s_radio_running = false;
    s_sta_stopped = stop_ok;
    if (joined) {
        s_last_stop.seq++;
        s_last_stop.up_ms = t0;
        s_last_stop.disc_ms = disc_ms;
        s_last_stop.stop_ms = now_ms() - t0;
        s_last_stop.disc_timeout = disc_timeout;
        s_last_stop.stop_timeout = !stop_ok;
        s_last_stop.mic = mic || gate_mic_wants();
    }
    if (!s_idle_heap_logged) {
        s_idle_heap_logged = true;
        heap_line("idle");
    }
}

void wnet_release_ram(void)
{
    if (s_radio_lock == NULL || atomic_load(&s_task_running)) {
        return;
    }
    if (xSemaphoreTake(s_radio_lock, 0) != pdTRUE) {
        return;
    }
    /* Only tear down the driver after STA_STOP was seen and while no task is running the radio. */
    if (atomic_load(&s_wifi_inited) && !s_radio_running && s_sta_stopped) {
        esp_wifi_deinit();
        if (s_netif != NULL) {
            esp_netif_destroy_default_wifi(s_netif);
            s_netif = NULL;
        }
        atomic_store(&s_wifi_inited, false);
        s_sta_stopped = false;
        ESP_LOGI(TAG, "wifi released for the cards");
    }
    xSemaphoreGive(s_radio_lock);
}

bool wnet_driver_inited(void)
{
    return atomic_load(&s_wifi_inited);
}

bool wnet_radio_down(void)
{
    return !atomic_load(&s_task_running) && !atomic_load(&s_key_wants);
}

static bool net_send_line(const char *line, size_t length);

/* 0.6.4: the holds the Mac has not seen yet, one line each, right after HELLO (the Mac's watch_sync.py writes a line
 * that starts "W (<n>) " to ~/.local/share/watch/device.log). Numbers only. A record counts as sent once its line
 * went out; a session that dies here simply sends the rest next time. Net task only. */
static void send_hold_lines(net_ctx_t *c)
{
    static uint32_t sent_seq; /* the newest hold the Mac was given */
    static watch_hold_t holds[NET_HOLD_LINES];
    unsigned n = capture_holds_since(sent_seq, holds, NET_HOLD_LINES);

    for (unsigned i = 0; i < n; i++) {
        int head = snprintf(c->line, sizeof(c->line), WATCH_HOLD_LINE_PREFIX, (unsigned long)holds[i].up_ms);
        if (head <= 0 || head >= (int)sizeof(c->line)) {
            return;
        }
        int body = watch_proto_hold(c->line + head, sizeof(c->line) - (size_t)head, &holds[i]);
        if (body <= 0 || head + body >= (int)sizeof(c->line) || !net_send_line(c->line, (size_t)(head + body))) {
            return;
        }
        sent_seq = holds[i].seq;
    }
    if (s_last_stop.seq != s_last_stop.sent) { /* how the radio last went down, and whether a hold was on beside it */
        int len = snprintf(c->line, sizeof(c->line),
                           WATCH_HOLD_LINE_PREFIX "wifistop n=%lu disc=%lu disc_to=%d stop=%lu stop_to=%d mic=%d",
                           (unsigned long)s_last_stop.up_ms, (unsigned long)s_last_stop.seq,
                           (unsigned long)s_last_stop.disc_ms, s_last_stop.disc_timeout ? 1 : 0,
                           (unsigned long)s_last_stop.stop_ms, s_last_stop.stop_timeout ? 1 : 0, s_last_stop.mic ? 1 : 0);
        if (len > 0 && len < (int)sizeof(c->line) && net_send_line(c->line, (size_t)len)) {
            s_last_stop.sent = s_last_stop.seq;
        }
    }
    /* 0.6.7: once per boot, tell the Mac why this boot happened and the cell's voltage at boot. */
    if (!s_boot_sent) {
        int len = snprintf(c->line, sizeof(c->line),
                           WATCH_HOLD_LINE_PREFIX "boot n=%lu reset=%s vbat=%d",
                           (unsigned long)now_ms(), (unsigned long)atomic_load(&s_boot_num),
                           watch_proto_reset_word(atomic_load(&s_boot_reset)), atomic_load(&s_boot_vbat));
        if (len > 0 && len < (int)sizeof(c->line) && net_send_line(c->line, (size_t)len)) {
            s_boot_sent = true;
        }
    }
    /* 0.6.5: what stood between the watch and this sync: failed attempts (and the last reason), console driver
     * re-installs, and how long ago the cable last carried a line (-1 = never since boot). */
    if (s_fails > 0 || link_heals() != s_heals_told) {
        uint32_t ago_ms = 0;
        long cable_s = link_cable_line_ago(&ago_ms) ? (long)(ago_ms / 1000U) : -1L;
        unsigned heals = link_heals();
        int len = snprintf(c->line, sizeof(c->line),
                           WATCH_HOLD_LINE_PREFIX "link fails=%u last=%s heals=%u cable_s=%ld usb=%d",
                           (unsigned long)now_ms(), s_fails, s_fail_why, heals, cable_s, atomic_load(&s_usb) ? 1 : 0);
        if (len > 0 && len < (int)sizeof(c->line) && net_send_line(c->line, (size_t)len)) {
            s_fails = 0;
            s_fail_why = "-";
            s_heals_told = heals;
        }
    }
}

static bool wifi_join(const familiar_wifinet_t *net)
{
    wifi_config_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    size_t ssid_len = net->ssid_len < sizeof(cfg.sta.ssid) ? net->ssid_len : sizeof(cfg.sta.ssid);
    memcpy(cfg.sta.ssid, net->ssid, ssid_len);
    strlcpy((char *)cfg.sta.password, net->pass, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = (net->flags & FAMILIAR_WIFIREC_FLAG_OPEN) != 0 ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = false;
    bool configured = esp_wifi_set_config(WIFI_IF_STA, &cfg) == ESP_OK;
    familiar_wipe(&cfg, sizeof(cfg));
    if (!configured) {
        return false;
    }
    xEventGroupClearBits(s_wifi_events, BIT_GOT_IP | BIT_LOST);
    if (esp_wifi_connect() != ESP_OK) {
        return false;
    }
    uint32_t start = now_ms();
    while ((uint32_t)(now_ms() - start) < NET_JOIN_MS) {
        EventBits_t bits = xEventGroupWaitBits(s_wifi_events, BIT_GOT_IP | BIT_LOST, pdFALSE, pdFALSE,
                                               pdMS_TO_TICKS(NET_SLICE_MS));
        if ((bits & BIT_GOT_IP) != 0) {
            return true;
        }
        if ((bits & BIT_LOST) != 0 || stop_wanted()) {
            return false;
        }
    }
    return false;
}

/* ---- finding and reaching the Mac ---- */

static bool resolve_mdns(const char *name, uint8_t ip[4])
{
    uint8_t *packet = malloc(512); /* the question, then the answers: not on this task's stack */
    bool found = false;

    if (packet == NULL) {
        return false;
    }
    size_t length = familiar_mdns_build_query(name, packet, 160);
    int sock = length == 0 ? -1 : socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock >= 0) {
        struct timeval slice = {.tv_sec = 0, .tv_usec = (suseconds_t)(NET_SLICE_MS * 1000U)};
        struct sockaddr_in group;
        uint8_t ttl = 255;
        uint8_t query[160];

        memcpy(query, packet, length);
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &slice, sizeof(slice));
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        memset(&group, 0, sizeof(group));
        group.sin_family = AF_INET;
        group.sin_port = htons(5353);
        group.sin_addr.s_addr = inet_addr("224.0.0.251");
        for (unsigned attempt = 0; attempt < 3 && !found && !stop_wanted(); attempt++) {
            if (sendto(sock, query, length, 0, (struct sockaddr *)&group, sizeof(group)) < 0) {
                break;
            }
            uint32_t start = now_ms();
            while (!found && (uint32_t)(now_ms() - start) < NET_MDNS_TRY_MS && !stop_wanted()) {
                int got = recv(sock, packet, 512, 0);
                if (got > 0) {
                    found = familiar_mdns_parse_answer(packet, (size_t)got, name, ip);
                } else if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    break;
                }
            }
        }
        close(sock);
    }
    free(packet);
    return found;
}

/* A literal IPv4 address, or the Mac's ".local" name by one-shot mDNS questions; anything else is not ours. */
static bool find_host(const char *host, uint8_t ip[4])
{
    if (familiar_mdns_parse_ipv4_literal(host, ip)) {
        return true;
    }
    if (familiar_mdns_is_local_name(host)) {
        return resolve_mdns(host, ip);
    }
    return false;
}

static void close_socket(void)
{
    if (s_sock >= 0) {
        shutdown(s_sock, SHUT_RDWR);
        close(s_sock);
        s_sock = -1;
    }
}

static bool send_all(const uint8_t *bytes, size_t length)
{
    size_t sent = 0;
    uint32_t start = now_ms();

    if (s_sock < 0) {
        return false;
    }
    while (sent < length) {
        if (stop_wanted() || (uint32_t)(now_ms() - start) >= NET_SEND_MS) {
            return false;
        }
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(s_sock, &writable);
        struct timeval wait = {.tv_sec = 0, .tv_usec = (suseconds_t)(NET_SLICE_MS * 1000U)};
        int ready = select(s_sock + 1, NULL, &writable, NULL, &wait);
        if (ready < 0) {
            return false;
        }
        if (ready == 0) {
            continue;
        }
        int n = send(s_sock, bytes + sent, length - sent, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            }
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static bool tcp_connect(const uint8_t ip[4], uint16_t port)
{
    struct sockaddr_in addr;

    s_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s_sock < 0) {
        return false;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    memcpy(&addr.sin_addr, ip, 4);
    int flags = fcntl(s_sock, F_GETFL, 0);
    fcntl(s_sock, F_SETFL, flags | O_NONBLOCK);
    int started = connect(s_sock, (struct sockaddr *)&addr, sizeof(addr));
    bool connected = started == 0;
    if (started != 0 && errno != EINPROGRESS) {
        close_socket();
        return false;
    }
    uint32_t at = now_ms();
    while (!connected && (uint32_t)(now_ms() - at) < NET_CONNECT_MS && !stop_wanted()) {
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(s_sock, &writable);
        struct timeval wait = {.tv_sec = 0, .tv_usec = (suseconds_t)(NET_SLICE_MS * 1000U)};
        if (select(s_sock + 1, NULL, &writable, NULL, &wait) > 0) {
            int error = 0;
            socklen_t error_length = sizeof(error);
            if (getsockopt(s_sock, SOL_SOCKET, SO_ERROR, &error, &error_length) != 0 || error != 0) {
                break;
            }
            connected = true;
        }
    }
    if (!connected) {
        close_socket();
        return false;
    }
    fcntl(s_sock, F_SETFL, flags); /* back to blocking reads (the receive timeout ends them) */
    int one = 1;
    setsockopt(s_sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct timeval slice = {.tv_sec = 0, .tv_usec = (suseconds_t)(NET_SLICE_MS * 1000U)};
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &slice, sizeof(slice));
    setsockopt(s_sock, SOL_SOCKET, SO_SNDTIMEO, &slice, sizeof(slice));
    return true;
}

/* 1: all of it; 0: the deadline passed; -1: the peer or the socket ended it; -2: told to stop. */
static int read_exact(uint8_t *out, size_t length, uint32_t timeout_ms)
{
    size_t got = 0;
    uint32_t at = now_ms();

    if (s_sock < 0) {
        return -1;
    }
    while (got < length) {
        if (stop_wanted()) {
            return -2;
        }
        if ((uint32_t)(now_ms() - at) >= timeout_ms) {
            return 0;
        }
        int n = recv(s_sock, out + got, length - got, 0);
        if (n > 0) {
            got += (size_t)n;
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            return -1;
        }
    }
    return 1;
}

static int net_random(void *ctx, uint8_t *out, size_t n)
{
    (void)ctx;
    if (out == NULL || n == 0) {
        return -1;
    }
    esp_fill_random(out, n); /* a true source: the radio is running whenever this is called */
    return 0;
}

/* ---- the session: one record = one protocol line, both ways ---- */

/* The console's "send a line" while this task answers a command that came over Wi-Fi. */
static bool net_send_line(const char *line, size_t length)
{
    size_t written = 0;

    if (s_dead != NULL || s_ctx == NULL || length == 0 || length > NET_REC_MAX - VL_TAG_BYTES) {
        return false;
    }
    if (vl_seal(&s_ctx->vl, (const uint8_t *)line, length, s_ctx->tx, sizeof(s_ctx->tx), &written) != VL_OK) {
        s_dead = "seal";
        return false;
    }
    if (!send_all(s_ctx->tx, written)) {
        s_dead = stop_wanted() ? "stop" : "send";
        return false;
    }
    return true;
}

/* The console's "read a line" for this task: the next line the Mac sent (also a sync's CLIPACK), or -1 after
 * timeout_ms or once the session is over. */
static int net_read_line(char *buf, size_t cap, uint32_t timeout_ms)
{
    net_ctx_t *c = s_ctx;
    uint32_t at = now_ms();

    while (s_dead == NULL && c != NULL) {
        const uint8_t *body = NULL;
        size_t body_length = 0;
        size_t consumed = 0;
        vl_result_t framed = vl_unframe(c->rx, c->rx_len, NET_REC_MAX, &body, &body_length, &consumed);

        if (framed == VL_OK) {
            size_t n = 0;
            vl_result_t opened = vl_open(&c->vl, body, body_length, c->plain, sizeof(c->plain), &n);
            memmove(c->rx, c->rx + consumed, c->rx_len - consumed);
            c->rx_len -= consumed;
            if (opened != VL_OK) {
                s_dead = "open";
                break;
            }
            while (n > 0 && (c->plain[n - 1] == '\n' || c->plain[n - 1] == '\r')) {
                n--;
            }
            if (n == 0 || n >= cap || n > WATCH_LINE_MAX || memchr(c->plain, '\0', n) != NULL ||
                memchr(c->plain, '\n', n) != NULL) {
                s_dropped++;
                continue;
            }
            memcpy(buf, c->plain, n);
            buf[n] = '\0';
            return (int)n;
        }
        if (framed != VL_NEED_MORE || c->rx_len == sizeof(c->rx)) {
            s_dead = "frame";
            break;
        }
        if (stop_wanted()) {
            s_dead = "stop";
            break;
        }
        if ((uint32_t)(now_ms() - at) >= timeout_ms) {
            return -1;
        }
        if (s_sock < 0) {
            s_dead = "closed";
            break;
        }
        int got = recv(s_sock, c->rx + c->rx_len, sizeof(c->rx) - c->rx_len, 0); /* one slice at most */
        if (got > 0) {
            c->rx_len += (size_t)got;
        } else if (got == 0) {
            s_dead = "closed";
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            s_dead = "recv";
        }
    }
    return -1;
}

/* The Mac drives: TIME, STATUS, SYNC (with its CLIPACKs), RESULTS / RESACK, exactly as on the cable, through the
 * one line handler. It ends by closing, by "WATCH1 BYE", or by saying nothing for 15 s. */
static const char *session_loop(net_ctx_t *c)
{
    uint32_t last = now_ms();

    while (s_dead == NULL) {
        int n = net_read_line(c->line, sizeof(c->line), 1000);
        if (n < 0) {
            /* 0.6.8: an ask was given to the Mac: its answer (and then its voice) is waited for, up to WA_ANS_WAIT_MS and
             * WA_AUD_WAIT_MS, which the session knows; only then does silence end the session. */
            if (s_dead == NULL && (uint32_t)(now_ms() - last) >= NET_IDLE_MS && ask_keep_open_ms() == 0) {
                s_dead = "idle";
            }
            continue;
        }
        switch (wwl_net_route(c->line)) {
        case WWL_NET_HANDLE:
            link_handle_line(c->line, true);
            break;
        case WWL_NET_DECK_REFUSE:
            say("WATCH1 DECKERR wifi"); /* decks stay on the cable in 0.4.0 */
            break;
        case WWL_NET_BYE:
            s_dead = "bye";
            break;
        default:
            s_dropped++;
            break;
        }
        last = now_ms();
    }
    return s_dead;
}

/* One attempt, start to end. *linked: the session opened (HELLO went out). *joined: an IP was got in this attempt.
 * Returns why it is over. */
static const char *attempt(net_ctx_t *c, bool *linked, bool *joined)
{
    uint8_t ip[4];
    uint8_t board_id[VL_BOARD_ID_BYTES];
    uint8_t head[2];
    size_t written = 0;
    deck_info_t deck;

    *joined = false;
    for (unsigned i = 0; i < c->rec.count && !*joined; i++) {
        if (stop_wanted()) {
            return "stop";
        }
        *joined = wifi_join(&c->rec.net[i]);
        if (!*joined && i + 1 < c->rec.count) {
            esp_wifi_disconnect();
        }
    }
    if (!*joined) {
        return stop_wanted() ? "stop" : "wifi";
    }
    if (!find_host(c->rec.host, ip)) {
        return stop_wanted() ? "stop" : "find";
    }
    if (!tcp_connect(ip, c->rec.port)) {
        return stop_wanted() ? "stop" : "connect";
    }
    heap_line("connected");
    /* The prologue's board id: the base MAC from eFuse, as the Mac's side has it. */
    if (esp_read_mac(board_id, ESP_MAC_BASE) != ESP_OK) {
        return "mac";
    }
    if (vl_init(&c->vl, VL_INITIATOR, c->rec.voice.board_priv, c->rec.voice.mac_pub, c->rec.voice.psk, board_id,
                net_random, NULL) != VL_OK) {
        return "hs_init";
    }
    if (vl_write_message1(&c->vl, c->tx, sizeof(c->tx), &written) != VL_OK) {
        return "hs_msg1";
    }
    if (!send_all(c->tx, written)) {
        return stop_wanted() ? "stop" : "send";
    }
    int got = read_exact(head, sizeof(head), NET_HANDSHAKE_MS);
    if (got != 1) {
        return got == -2 ? "stop" : (got == 0 ? "hs_head_wait" : "hs_head_closed");
    }
    size_t body_length = ((size_t)head[0] << 8) | head[1];
    if (body_length == 0 || body_length > VL_MAX_HANDSHAKE) {
        return "hs_len";
    }
    got = read_exact(c->rx, body_length, NET_HANDSHAKE_MS);
    if (got != 1) {
        return got == -2 ? "stop" : (got == 0 ? "hs_body_wait" : "hs_body_closed");
    }
    if (vl_read_message2(&c->vl, c->rx, body_length) != VL_OK) {
        return "hs_msg2";
    }
    heap_line("handshake");
    /* The first record is always HELLO: the Mac starts its sync on it. */
    deck_info(&deck);
    int n = wwl_hello(c->line, sizeof(c->line), esp_app_get_description()->version, store_clip_count(), deck.results,
                      deck.have ? deck.name : NULL);
    if (n <= 0 || n >= (int)sizeof(c->line) || !net_send_line(c->line, (size_t)n)) {
        return stop_wanted() ? "stop" : "send";
    }
    *linked = true;
    atomic_store(&s_session_up, true);
    atomic_fetch_or(&s_events, EV_LINKED);
    send_hold_lines(c); /* 0.6.4: what the last holds did, for the Mac's device.log */
    console_net_bind(net_send_line, net_read_line); /* from here say() on this task answers over the session */
    const char *why = session_loop(c);
    console_net_unbind();
    atomic_store(&s_session_up, false);
    return why;
}

static void net_task(void *arg)
{
    const char *why;
    bool linked = false;
    bool joined = false;
    bool gated = false;
    bool up = false;

    (void)arg;
    xSemaphoreTake(s_radio_lock, portMAX_DELAY);
    heap_line("before");
    s_dead = NULL;
    s_dropped = 0;
    s_clip_noted = false;
    if (esp_get_free_heap_size() < NET_HEAP_NEED) {
        why = "heap";
    } else if (!gate_radio_begin()) {
        why = "mic"; /* a hold has (or waits for) the microphone: the radio stays off */
    } else {
        gated = true;
        s_ctx = calloc(1, sizeof(*s_ctx));
        if (s_ctx == NULL) {
            why = "heap";
        } else if (!wsetup_copy(&s_ctx->rec)) {
            why = "unpaired";
        } else if (!(up = radio_up())) {
            why = "radio";
        } else {
            why = attempt(s_ctx, &linked, &joined);
            close_socket(); /* the session is over; the radio stays until the policy says off (5 s later) */
        }
    }
    atomic_fetch_or(&s_events, linked ? (EV_ENDED | EV_ENDED_LINKED) : EV_ENDED);
    ESP_LOGI(TAG, "wifi %s reason=%s dropped=%u", linked ? "session over" : "no session", why, s_dropped);
    if (!linked && strcmp(why, "stop") != 0 && strcmp(why, "mic") != 0) {
        s_fails++; /* 0.6.5: told to the Mac at the next session that does link ("link fails=3 last=find") */
        s_fail_why = why;
    }
    while (up && !stop_wanted()) {
        vTaskDelay(pdMS_TO_TICKS(NET_SLICE_MS));
    }
    if (s_ctx != NULL) {
        vl_wipe(&s_ctx->vl);
        familiar_wipe(s_ctx, sizeof(*s_ctx));
        free(s_ctx);
        s_ctx = NULL;
    }
    if (up) {
        radio_stop(joined);
    }
    if (gated) {
        gate_radio_end(); /* only now may the microphone open */
    }
    heap_line("off");
    xSemaphoreGive(s_radio_lock);
    atomic_store(&s_task_running, false);
    vTaskDelete(NULL);
}

/* ---- pairing: the watch's own key, from a running radio ---- */

static void key_task(void *arg)
{
    key_job_t *job = arg;

    job->result = WNET_KEY_BUSY;
    atomic_store(&s_key_wants, true); /* a session in progress ends: its keys are about to be replaced */
    if (xSemaphoreTake(s_radio_lock, pdMS_TO_TICKS(KEY_LOCK_WAIT_MS)) == pdTRUE) {
        if (gate_radio_begin()) {
            if (radio_up()) {
                vTaskDelay(pdMS_TO_TICKS(50)); /* the RF is on: the hardware RNG is a true source now */
                esp_fill_random(job->priv, 32);
                job->result = vl_public_key(job->priv, job->pub, net_random, NULL) == VL_OK ? WNET_KEY_OK
                                                                                               : WNET_KEY_FAILED;
                radio_stop(false);
            } else {
                job->result = WNET_KEY_RADIO;
            }
            gate_radio_end();
        }
        xSemaphoreGive(s_radio_lock);
    }
    atomic_store(&s_key_wants, false);
    if (job->result != WNET_KEY_OK) {
        familiar_wipe(job->priv, 32);
        familiar_wipe(job->pub, 32);
    }
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

wnet_key_t wnet_make_key(uint8_t priv[32], uint8_t pub[32])
{
    static key_job_t job; /* the link task only */

    if (s_radio_lock == NULL) {
        return WNET_KEY_RADIO;
    }
    job.priv = priv;
    job.pub = pub;
    job.result = WNET_KEY_RADIO;
    job.done = xSemaphoreCreateBinary();
    if (job.done == NULL) {
        return WNET_KEY_RADIO;
    }
    /* Its own task: an X25519 needs more stack than the link task has to spare. */
    if (xTaskCreate(key_task, "wkey", KEY_TASK_STACK, &job, NET_TASK_PRIORITY, NULL) == pdPASS) {
        xSemaphoreTake(job.done, portMAX_DELAY);
    }
    vSemaphoreDelete(job.done);
    return job.result;
}

/* ---- the main loop's side ---- */

void wnet_init(void)
{
    wnp_init(&s_policy);
    s_radio_lock = xSemaphoreCreateMutex();
}

void wnet_set_power(bool usb, bool vbat_known, int vbat_mv)
{
    atomic_store(&s_usb, usb);
    atomic_store(&s_vbat_mv, vbat_mv);
    atomic_store(&s_vbat_known, vbat_known);
}

void wnet_set_boot_info(uint32_t boot, int reset_reason, int vbat_mv)
{
    atomic_store(&s_boot_num, (unsigned)boot);
    atomic_store(&s_boot_reset, reset_reason);
    atomic_store(&s_boot_vbat, vbat_mv);
}

void wnet_set_cards_open(bool open)
{
    atomic_store(&s_cards_open, open);
}

bool wnet_session_up(void)
{
    return atomic_load(&s_session_up);
}

void wnet_settings_changed(void)
{
    atomic_store(&s_reset, true);
}

bool wnet_stop_wanted(void)
{
    return stop_wanted();
}

void wnet_note_clip(void)
{
    if (!s_clip_noted) { /* the net task only (the sync runs on it) */
        s_clip_noted = true;
        heap_line("first clip");
    }
}

void wnet_tick(uint32_t now)
{
    capture_view_t cap;
    deck_info_t deck;
    wnp_in_t in = {.now_ms = now};

    if (s_radio_lock == NULL) {
        return;
    }
    /* radio_down first, the events after it: once the task is gone every event it made is already here. */
    in.radio_down = !atomic_load(&s_task_running);
    unsigned events = atomic_exchange(&s_events, 0);
    capture_get_view(&cap);
    deck_info(&deck);
    if (s_policy.phase == WNP_IDLE && atomic_exchange(&s_reset, false)) {
        wnp_init(&s_policy); /* a new pairing: no old backoff, and the triggers are looked at afresh */
    }
    bool cards = atomic_load(&s_cards_open);
    in.paired = wsetup_paired();
    in.mic = cap.busy || capture_wanted() || gate_mic_wants();
    in.busy = cards || deck_transfer_active();
    in.usb = atomic_load(&s_usb);
    in.cable = link_cable_is_link(); /* 0.6.5: USB power keeps Wi-Fi off only while the Mac talks over the cable */
    in.vbat_known = atomic_load(&s_vbat_known);
    in.vbat_mv = atomic_load(&s_vbat_mv);
    in.storage_ready = store_ready();
    in.clips = store_clip_count();
    in.results = deck.results;
    in.clip_saved = cap.saved_seq != s_seen_saved;
    s_seen_saved = cap.saved_seq;
    in.ask_saved = cap.ask_saved_seq != s_seen_ask; /* 0.6.8: an ask clip syncs at once (watch_netpolicy.c) */
    s_seen_ask = cap.ask_saved_seq;
    in.linked = (events & EV_LINKED) != 0;
    in.ended = (events & EV_ENDED) != 0;
    in.ended_linked = (events & EV_ENDED_LINKED) != 0;

    /* 0.6.5: the net task's watchdog (see watch_netpolicy.h). */
    bool told_to_stop = atomic_load(&s_stop) || atomic_load(&s_key_wants) || gate_mic_wants();
    if (wnp_dog_tick(&s_dog, now, !in.radio_down, told_to_stop)) {
        static bool said;
        if (!said) {
            said = true;
            ESP_LOGE(TAG, "wifi task hung: still running %u s after stop", (unsigned)(WNP_STUCK_MS / 1000U));
        }
#if NET_STUCK_RESTART
        if (!in.mic && !in.busy && !link_sync_active()) {
            ESP_LOGE(TAG, "restarting: nothing can sync until the wifi task is gone (clips stay on flash)");
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        }
#endif
    }

    switch (wnp_tick(&s_policy, &in)) {
    case WNP_START:
        atomic_store(&s_stop, false);
        atomic_store(&s_task_running, true);
        if (xTaskCreate(net_task, "wnet", NET_TASK_STACK, NULL, NET_TASK_PRIORITY, NULL) != pdPASS) {
            atomic_store(&s_task_running, false);
            atomic_fetch_or(&s_events, EV_ENDED); /* no RAM for the task: a failed attempt, tried again later */
        }
        break;
    case WNP_STOP:
        atomic_store(&s_stop, true);
        break;
    default:
        break;
    }
}
