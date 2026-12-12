#include "link.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "ask.h"
#include "console.h"
#include "deck.h"
#include "esp_log.h"
#include "familiar_wipe.h"
#include "pmu_read.h"
#include "rtc_pcf85063.h"
#include "store.h"
#include "watch_cards.h"
#include "watch_clip.h"
#include "watch_faces.h"
#include "watch_glance.h"
#include "watch_nav.h"
#include "watch_net.h"
#include "watch_netpolicy.h"
#include "watch_proto.h"
#include "watch_wifiline.h"
#include "wifi_setup.h"

#define ACK_WAIT_MS 5000
#define LINES_PER_READ 16

static atomic_bool s_sync_active;
static atomic_uint s_sync_index;
static atomic_uint s_sync_total;
static atomic_bool s_time_changed;

/* 0.4.0: ONE line handler for both transports (the cable's link task and the Wi-Fi session's task). s_proto makes a
 * command and its replies one piece: a sync on one transport is never interleaved with a command from the other.
 * Replies go back where the command came from by themselves (console.h: say() on the Wi-Fi task is the session). */
static SemaphoreHandle_t s_proto;
static bool s_on_wifi; /* s_proto held: the command being handled came over Wi-Fi */
static bool s_cut;     /* s_proto held: this Wi-Fi sync was told to stop (a hold wants the microphone) */

/* A sync over Wi-Fi looks at this between flash reads, so a hold never waits for a whole clip to be read. Once
 * true it stays true for this sync: the clip in hand is left exactly as it is (no CLIPBAD, no set-aside, no delete). */
static bool sync_cut(void)
{
    if (s_on_wifi && !s_cut && wnet_stop_wanted()) {
        s_cut = true;
    }
    return s_cut;
}

static char s_line[WATCH_LINE_MAX + 1]; /* the link task's: the cable's line */
static char s_ack[WATCH_REPLY_MAX + 1]; /* s_proto held: a sync's wait for its CLIPACK (a longer line is not one) */
static char s_out[WATCH_REPLY_MAX + 1]; /* s_proto held */
static wg_glance_t s_glance_cmd;        /* s_proto held */
static wf_crew_t s_crew_cmd;            /* s_proto held */
static wf_day_t s_day_cmd;
static wc_cmd_t s_card_cmd;             /* s_proto held */

bool link_sync_active(void)
{
    return atomic_load(&s_sync_active);
}

void link_sync_progress(unsigned *index, unsigned *total)
{
    *index = atomic_load(&s_sync_index);
    *total = atomic_load(&s_sync_total);
}

bool link_take_time_changed(void)
{
    return atomic_exchange(&s_time_changed, false);
}

static void handle_time(const wp_cmd_t *cmd)
{
    watch_time_t local;

    /* The RTC keeps LOCAL time: epoch + offset. */
    if (!watch_time_from_epoch(cmd->epoch + (int64_t)cmd->off_min * 60, &local) || !rtc_pcf85063_set(&local)) {
        say("WATCH1 TIMEERR rtc");
        return;
    }
    store_set_offset_min(cmd->off_min);
    atomic_store(&s_time_changed, true);
    say("WATCH1 TIMEOK");
}

static void handle_status(void)
{
    watch_time_t now;
    watch_pmu_t pmu;
    bool pmu_ok = pmu_read_status(&pmu);
    bool bat = pmu_ok && pmu.present;

    deck_info_t deck;

    rtc_pcf85063_read(&now);
    deck_info(&deck);
    int n = watch_proto_status(s_out, sizeof(s_out), store_clip_count(), store_free_bytes(), bat,
                               (bat && pmu.adc_on) ? (int)pmu.vbat_mv : -1, now.valid,
                               esp_app_get_description()->version);
    if (n > 0 && n < (int)sizeof(s_out)) { /* 0.3.0: the cards' fields come after 0.2.0's */
        wc_status_tail(s_out + n, sizeof(s_out) - (size_t)n, deck.have ? deck.name : NULL, deck.left, deck.results);
    }
    say("%s", s_out);
}

/* 0.6.7: USB-only test mode (atomics only, no LVGL calls from the link task). */
static void handle_test_state(void)
{
    watch_test_state_t st;

    watch_get_test_state(&st);
    say("WATCH1 STATE fw=%s view=%d face=%d bright=%d night=%d boot=%lu reset=%s frames5s=%u screen=%s basics=%d "
        "voice=%d ask=%s",
        esp_app_get_description()->version, st.view, st.face, st.bright, st.night ? 1 : 0,
        (unsigned long)store_boot(), watch_proto_reset_word(st.reset_reason), st.frames5s, st.screen,
        WATCH_BASICS ? 1 : 0, st.voice ? 1 : 0, st.ask);
}

static void handle_test_press(uint32_t ms)
{
    if (!watch_test_press(ms)) {
        say("WATCH1 TESTERR busy");
        return;
    }
    say("WATCH1 TESTOK press ms=%lu", (unsigned long)ms);
}

static void handle_test_ask(uint32_t ms)
{
    if (!watch_test_ask(ms)) {
        say("WATCH1 TESTERR busy");
        return;
    }
    say("WATCH1 TESTOK ask ms=%lu", (unsigned long)ms);
}

static void handle_test_play(void)
{
    if (!watch_test_play()) {
        say("WATCH1 TESTERR busy");
        return;
    }
    say("WATCH1 TESTOK play");
}

/* 0.6.8: while the answer's audio is coming over the CABLE, the bytes the player has not taken yet wait in the USB
 * hardware (the Mac's write waits with them) instead of overflowing the driver's 1 KB ring. The cable's link task
 * only (it is the one that reads); a deck transfer holds the same way for itself and is never let go of here. */
static bool s_ask_held;

static void ask_rx_hold(void)
{
    bool want = ask_stream_wants_hold();

    if (want != s_ask_held && !(deck_transfer_active() && !want)) {
        s_ask_held = want;
        console_rx_hold(want);
    }
}

/* The CRC of the clip's ADPCM bytes as they are on flash now. false = could not read them all. */
static bool file_crc(int fd, const watch_clip_hdr_t *hdr, uint32_t *crc)
{
    static uint8_t buf[WATCH_CLIP_LINE_BYTES * LINES_PER_READ];
    uint32_t left = hdr->samples / 2;

    *crc = 0;
    if (lseek(fd, WATCH_CLIP_HEADER_LEN, SEEK_SET) != WATCH_CLIP_HEADER_LEN) {
        return false;
    }
    while (left > 0) {
        size_t want = left < sizeof(buf) ? left : sizeof(buf);
        if (sync_cut() || read(fd, buf, want) != (ssize_t)want) {
            return false;
        }
        *crc = watch_crc32(*crc, buf, want);
        left -= want;
        vTaskDelay(1); /* a long sync must not starve the tasks below it (the hold-to-talk input) */
    }
    return true;
}

/* BEGIN, the base64 lines (48 raw bytes each) and END. false = a line did not go out whole, or the bytes read
 * this time are not the ones the CRC was made of: END is not sent then, so no ACK can follow and the clip stays. */
static bool send_clip(int fd, const watch_clip_hdr_t *hdr)
{
    static uint8_t buf[WATCH_CLIP_LINE_BYTES * LINES_PER_READ];
    char b64[4 * ((WATCH_CLIP_LINE_BYTES + 2) / 3) + 1];
    uint32_t left = hdr->samples / 2;
    uint32_t crc = 0;

    watch_proto_begin(s_out, sizeof(s_out), hdr);
    if (!say("%s", s_out) || lseek(fd, WATCH_CLIP_HEADER_LEN, SEEK_SET) != WATCH_CLIP_HEADER_LEN) {
        return false;
    }
    while (left > 0) {
        size_t want = left < sizeof(buf) ? left : sizeof(buf);
        if (sync_cut() || read(fd, buf, want) != (ssize_t)want) {
            return false;
        }
        crc = watch_crc32(crc, buf, want);
        for (size_t at = 0; at < want; at += WATCH_CLIP_LINE_BYTES) {
            size_t n = want - at < WATCH_CLIP_LINE_BYTES ? want - at : WATCH_CLIP_LINE_BYTES;
            watch_b64(&buf[at], n, b64);
            if (!say("WARDEN1 CLIP %s", b64)) {
                return false;
            }
        }
        left -= want;
        vTaskDelay(1);
    }
    if (crc != hdr->crc) {
        return false;
    }
    watch_proto_end(s_out, sizeof(s_out), hdr->id, hdr->crc);
    return say("%s", s_out);
}

typedef enum { ACK_MATCH, ACK_MISMATCH, ACK_TIMEOUT } ack_t;

/* Up to 5 s for "WARDEN1 CLIPACK <id> <crc>". Other lines are ignored; a CLIPACK for anything else is a mismatch. */
static ack_t wait_ack(uint32_t id, uint32_t crc)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)ACK_WAIT_MS * 1000;

    for (;;) {
        int64_t left_ms = (deadline - esp_timer_get_time()) / 1000;
        wp_cmd_t cmd;
        /* From the transport this sync runs on (console_read_line on the Wi-Fi task reads the session). */
        if (left_ms <= 0 || console_read_line(s_ack, sizeof(s_ack), (uint32_t)left_ms) < 0) {
            return ACK_TIMEOUT;
        }
        wp_kind_t kind = watch_proto_parse(s_ack, &cmd);
        if (kind == WP_CLIPACK || kind == WP_CLIPACK_BAD) {
            return watch_proto_ack_matches(&cmd, id, crc) ? ACK_MATCH : ACK_MISMATCH;
        }
    }
}

static void handle_sync(void)
{
    watch_clip_hdr_t hdr;
    char path[STORE_PATH_LEN];
    uint64_t floor = 0;
    unsigned sent = 0;
    const char *stop = NULL;

    atomic_store(&s_sync_total, store_clip_count());
    atomic_store(&s_sync_index, 1);
    atomic_store(&s_sync_active, true);
    s_cut = false;
    while (stop == NULL && !sync_cut() && store_next_clip(&floor, &hdr, path, sizeof(path))) { /* oldest first */
        uint32_t crc = 0;
        int fd = open(path, O_RDONLY);
        bool readable = fd >= 0 && file_crc(fd, &hdr, &crc);

        if (sync_cut()) { /* the radio is going off: this clip was not judged, it simply stays */
            if (fd >= 0) {
                close(fd);
            }
            break;
        }
        if (!readable || crc != hdr.crc) {
            /* The flash no longer holds what was recorded. The Mac would refuse it; it is kept, not sent, not deleted. */
            if (fd >= 0) {
                close(fd);
            }
            say("WATCH1 CLIPBAD id=%lu boot=%lu", (unsigned long)hdr.id, (unsigned long)hdr.boot);
            if (readable) {
                store_set_aside_clip(path); /* so STATUS can reach clips=0 and the Mac stops asking */
            }
            continue;
        }
        bool went = send_clip(fd, &hdr);
        close(fd);
        if (!went) {
            stop = "cable";
            break;
        }
        switch (wait_ack(hdr.id, hdr.crc)) {
        case ACK_MATCH: /* the ONLY place a clip is deleted after recording */
            if (store_delete_clip(path)) {
                ask_clip_acked(&hdr); /* 0.6.8: an ask clip the Mac now has: its answer is awaited */
                if (s_on_wifi) {
                    wnet_note_clip(); /* the heap after the first clip of a Wi-Fi sync */
                }
                sent++;
                atomic_store(&s_sync_index, sent + 1);
            } else {
                stop = "delete";
            }
            break;
        case ACK_MISMATCH:
            stop = "mismatch";
            break;
        default:
            stop = "timeout";
            break;
        }
    }
    if (stop == NULL && s_cut) {
        stop = "radio";
    }
    ask_sync_end(); /* 0.6.8: from here the Mac has WA_ANS_WAIT_MS to answer an ask it was given */
    if (stop == NULL) {
        say("WATCH1 SYNCDONE sent=%u", sent);
    } else {
        say("WATCH1 SYNCSTOP sent=%u reason=%s", sent, stop);
    }
    atomic_store(&s_sync_active, false);
}

void link_handle_line(const char *line, bool wifi)
{
    wp_cmd_t cmd;

    if (s_proto == NULL) {
        return;
    }
    xSemaphoreTake(s_proto, portMAX_DELAY);
    s_on_wifi = wifi;
    switch (watch_proto_parse(line, &cmd)) {
    case WP_TIME:
        handle_time(&cmd);
        break;
    case WP_TIME_BAD:
        say("WATCH1 TIMEERR bad");
        break;
    case WP_STATUS:
        handle_status();
        break;
    case WP_SYNC:
        handle_sync();
        break;
    case WP_TEST_STATE:
        if (!wifi) {
            handle_test_state();
        }
        break;
    case WP_TEST_PRESS:
        if (!wifi) {
            handle_test_press(cmd.press_ms);
        }
        break;
    case WP_TEST_ASK:
        if (!wifi) {
            handle_test_ask(cmd.press_ms);
        }
        break;
    case WP_TEST_PLAY:
        if (!wifi) {
            handle_test_play();
        }
        break;
    case WP_TEST_BAD:
        if (!wifi) {
            say("WATCH1 TESTERR bad");
        }
        break;
    case WP_NONE: /* not a 0.2.0 line: a cards line (deck transfer, results), or not for us */
        if (wifi && wwl_net_route(line) != WWL_NET_HANDLE) {
            break; /* decks and settings are cable-only (watch_net answers or drops them before this) */
        }
        /* 0.6.8: the Mac's answer to an ask (cable or Wi-Fi): ANS, AUD, AUDEND. Never logged; only what was asked for
         * is taken (watch_ask.c checks the id), the rest is dropped. */
        if (ask_handle_line(line)) {
            if (!wifi) {
                ask_rx_hold();
            }
            break;
        }
        /* 0.5.1: the Calm glance (cable or Wi-Fi). Its text is never logged or echoed: only OK or bad. */
        wg_kind_t glance = wg_parse(line, &s_glance_cmd);
        if (glance == WG_OK) {
            store_glance_set(&s_glance_cmd);
            say("WATCH1 GLANCEOK");
            break;
        }
        if (glance == WG_BAD) {
            say("WATCH1 GLANCEERR bad");
            break;
        }
        /* 0.5.2: the crew's moons and the day's arc (cable or Wi-Fi, RAM only). Only OK or bad is answered. */
        wf_kind_t crew = wf_crew_parse(line, &s_crew_cmd);
        if (crew == WF_OK) {
            store_crew_set(&s_crew_cmd);
            say("WATCH1 CREWOK");
            break;
        }
        if (crew == WF_BAD) {
            say("WATCH1 CREWERR bad");
            break;
        }
        wf_kind_t day = wf_day_parse(line, &s_day_cmd);
        if (day == WF_OK) {
            store_day_set(&s_day_cmd);
            say("WATCH1 DAYOK");
            break;
        }
        if (day == WF_BAD) {
            say("WATCH1 DAYERR bad");
            break;
        }
        if (wc_parse(line, &s_card_cmd) != WC_NONE) {
            deck_handle(&s_card_cmd);
        }
        break;
    default: /* a stray CLIPACK outside a sync */
        break;
    }
    s_on_wifi = false;
    xSemaphoreGive(s_proto);
}

/* ---- 0.6.5: is the cable a link, and its watchdog ---- */

static atomic_bool s_usb;
static atomic_uint s_usb_since_ms; /* when this USB power arrived */
static atomic_uint s_heal_at_ms;   /* the last time the console driver was set up again */
static atomic_uint s_heals_plug;   /* tries since this USB power arrived */
static atomic_uint s_heals;        /* tries since boot */

static uint32_t link_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void link_set_usb(bool usb)
{
    if (usb && !atomic_load(&s_usb)) {
        atomic_store(&s_usb_since_ms, (unsigned)link_now_ms());
        atomic_store(&s_heals_plug, 0);
    }
    atomic_store(&s_usb, usb);
}

bool link_cable_is_link(void)
{
    uint32_t usb_for = link_now_ms() - atomic_load(&s_usb_since_ms);
    uint32_t ago = 0;
    bool seen = console_cable_line_ago(&ago);

    /* a line counts for this plug-in only if it came after this USB power arrived */
    return wnp_cable_is_link(atomic_load(&s_usb), usb_for, seen && ago <= usb_for, ago);
}

unsigned link_heals(void)
{
    return atomic_load(&s_heals);
}

bool link_cable_line_ago(uint32_t *ago_ms)
{
    return console_cable_line_ago(ago_ms);
}

/* The link task, whenever a second passed without a line. On USB power, nothing from the Mac for 3 min (since the
 * power arrived, the last line or the last try): set the USB console driver up again. Three tries per plug-in. */
static void cable_watch(void)
{
    uint32_t now = link_now_ms();
    uint32_t ago = 0;
    bool usb = atomic_load(&s_usb);
    bool seen = console_cable_line_ago(&ago);
    unsigned tries = atomic_load(&s_heals_plug);
    uint32_t quiet = wnp_cable_quiet_ms(now - atomic_load(&s_usb_since_ms), seen, ago, tries > 0,
                                        now - atomic_load(&s_heal_at_ms));

    if (deck_transfer_active() || !wnp_cable_heal_due(usb, quiet, tries)) {
        return;
    }
    bool ok = console_reinstall();
    atomic_store(&s_heal_at_ms, (unsigned)now);
    atomic_fetch_add(&s_heals_plug, 1);
    atomic_fetch_add(&s_heals, 1);
    ESP_LOGW("watch", "cable silent %u s on USB power: console driver set up again (%s, try %u)",
             (unsigned)(quiet / 1000), ok ? "ok" : "FAILED", (unsigned)atomic_load(&s_heals_plug));
}

static void link_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (console_read_line(s_line, sizeof(s_line), 1000) < 0) {
            deck_idle();
            wsetup_idle();
            cable_watch();
            ask_rx_hold(); /* 0.6.8: an answer whose audio never came: the bytes are let through again */
            continue;
        }
        wwl_cmd_t probe;
        if (wwl_parse(s_line, &probe) != WWL_NOT_WIFI) {
            /* Wi-Fi settings and pairing: cable only, never logged or echoed; the line may hold a password or a key
             * as hex, so every copy of it is wiped once it is handled. */
            familiar_wipe(&probe, sizeof(probe));
            wsetup_handle_line(s_line);
            familiar_wipe(s_line, sizeof(s_line));
            continue;
        }
        link_handle_line(s_line, false);
    }
}

void link_start(void)
{
    s_proto = xSemaphoreCreateMutex();
    xTaskCreate(link_task, "link", 6144, NULL, 3, NULL);
}
