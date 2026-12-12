/* Host tests for 0.4.0 (Wi-Fi capture sync): the WIFI lines and the COMMIT CRC against the Mac's own pairing script
 * (net_vectors.h, made by make_net_vectors.py from tools/warden/wifi_setup.py with a FAKE network), the watch's own
 * LINK / PAIR / FORGET lines, the radio policy state machine, the radio/microphone gate, the HELLO line, and what a
 * line that came over Wi-Fi may do (a deck command is refused). */

#include <stdio.h>
#include <string.h>

#include "familiar_wifiline.h"
#include "familiar_wifirec.h"
#include "net_vectors.h"
#include "watch_netpolicy.h"
#include "watch_wifiline.h"

static int s_checks;
static int s_failed;

#define CHECK(cond)                                                     \
    do {                                                                \
        s_checks++;                                                     \
        if (!(cond)) {                                                  \
            s_failed++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                               \
    } while (0)

/* ---- the vendored engine with the watch's prefix, a record in RAM ---- */

static familiar_wifirec_t s_saved;
static bool s_have;
static int s_saves;
static char s_last[256];
static int s_emits;

static bool t_load(void *ctx, familiar_wifirec_t *out)
{
    (void)ctx;
    *out = s_saved;
    return s_have;
}

static bool t_save(void *ctx, const familiar_wifirec_t *rec)
{
    (void)ctx;
    s_saved = *rec;
    s_have = true;
    s_saves++;
    return true;
}

static bool t_forget(void *ctx)
{
    (void)ctx;
    memset(&s_saved, 0, sizeof(s_saved));
    s_have = false;
    return true;
}

static void t_emit(void *ctx, const char *line)
{
    (void)ctx;
    snprintf(s_last, sizeof(s_last), "%s", line);
    s_emits++;
}

static const familiar_wifiline_ops_t OPS = {t_load, t_save, t_forget, t_emit, NULL, WWL_PREFIX};
static const familiar_wifiline_env_t ENV = {.joined_index = -1};

/* Feeds the Mac's lines; every one must parse with the prefix "WATCH1 " and be ACKed with its seq. */
static void feed(familiar_wifistage_t *stage, const char *const *lines, size_t n, bool expect_ack_last)
{
    for (size_t i = 0; i < n; i++) {
        familiar_wifiline_t cmd;
        wwl_cmd_t own;
        char want[64];

        CHECK(wwl_parse(lines[i], &own) == WWL_ENGINE); /* the watch hands these to the engine */
        CHECK(familiar_wifiline_is_wifi(lines[i], WWL_PREFIX));
        CHECK(familiar_wifiline_parse(lines[i], WWL_PREFIX, &cmd) == FAMILIAR_WIFIPARSE_OK);
        CHECK(cmd.seq == i + 1);
        s_last[0] = '\0';
        familiar_wifiline_apply(stage, &cmd, &OPS, &ENV);
        snprintf(want, sizeof(want), "WATCH1 WIFI%s seq=%u op=", (i + 1 < n || expect_ack_last) ? "ACK" : "NAK",
                 (unsigned)(i + 1));
        CHECK(strncmp(s_last, want, strlen(want)) == 0);
    }
}

static void test_wifi_lines(void)
{
    familiar_wifistage_t stage;
    size_t n = sizeof(vec_net_lines) / sizeof(vec_net_lines[0]);
    size_t n_long = sizeof(vec_long_lines) / sizeof(vec_long_lines[0]);

    /* the CRC itself: the standard check value, and the Mac's input bytes */
    CHECK(vec_crc16_check == 0x29b1);
    CHECK(familiar_wifirec_crc16((const uint8_t *)"123456789", 9) == vec_crc16_check);
    CHECK(familiar_wifirec_crc16(vec_net_crc_input, sizeof(vec_net_crc_input)) == vec_net_crc);
    CHECK(familiar_wifirec_crc16(vec_long_crc_input, sizeof(vec_long_crc_input)) == vec_long_crc);

    /* the Mac's staged lines for "TestNet": accepted, and the saved network is exactly that */
    memset(&stage, 0, sizeof(stage));
    memset(&s_saved, 0, sizeof(s_saved));
    s_have = false;
    s_saves = 0;
    feed(&stage, vec_net_lines, n, true);
    CHECK(strstr(s_last, "op=COMMIT") != NULL);
    CHECK(s_saves == 1 && s_saved.count == 1);
    CHECK(s_saved.net[0].ssid_len == sizeof(vec_net_ssid));
    CHECK(memcmp(s_saved.net[0].ssid, vec_net_ssid, sizeof(vec_net_ssid)) == 0);
    CHECK(strcmp(s_saved.net[0].pass, vec_net_pass) == 0);
    CHECK(familiar_wifistage_crc(&s_saved.net[0], 0) == vec_net_crc);
    CHECK(!stage.begun); /* the stage (and its password) is cleared after a commit */
    /* no reply ever holds the password, as text or as hex */
    CHECK(strstr(s_last, vec_net_pass) == NULL && strstr(s_last, "70617373") == NULL);

    /* a 32-byte name and a 63-character password (two PUT chunks): the same */
    memset(&stage, 0, sizeof(stage));
    feed(&stage, vec_long_lines, n_long, true);
    CHECK(s_saved.count == 2);
    CHECK(s_saved.net[0].ssid_len == 32 && memcmp(s_saved.net[0].ssid, vec_long_ssid, 32) == 0);
    CHECK(strcmp(s_saved.net[0].pass, vec_long_pass) == 0);
    CHECK(familiar_wifistage_crc(&s_saved.net[0], 0) == vec_long_crc);

    /* a COMMIT with any other CRC is refused and nothing is saved */
    {
        const char *bad[8];
        char commit[64];
        int saves = s_saves;

        memset(&stage, 0, sizeof(stage));
        memset(&s_saved, 0, sizeof(s_saved));
        s_have = false;
        for (size_t i = 0; i + 1 < n; i++) {
            bad[i] = vec_net_lines[i];
        }
        snprintf(commit, sizeof(commit), "WATCH1 WIFI COMMIT seq=%u c=%04x", (unsigned)n, vec_net_crc ^ 0x0001u);
        bad[n - 1] = commit;
        feed(&stage, bad, n, false);
        CHECK(strstr(s_last, "r=bad_crc") != NULL);
        CHECK(s_saves == saves && s_saved.count == 0);
        CHECK(!stage.begun);
    }

    /* Ultron's prefix is not the watch's; a COMMIT with no BEGIN is refused */
    {
        familiar_wifiline_t cmd;
        CHECK(familiar_wifiline_parse("WARDEN1 WIFI BEGIN seq=1", WWL_PREFIX, &cmd) == FAMILIAR_WIFIPARSE_NOT_WIFI);
        CHECK(familiar_wifiline_parse("WATCH1 WIFI BEGIN", WWL_PREFIX, &cmd) == FAMILIAR_WIFIPARSE_BAD);
        memset(&stage, 0, sizeof(stage));
        CHECK(familiar_wifiline_parse(vec_net_lines[n - 1], WWL_PREFIX, &cmd) == FAMILIAR_WIFIPARSE_OK);
        familiar_wifiline_apply(&stage, &cmd, &OPS, &ENV);
        CHECK(strstr(s_last, "WATCH1 WIFINAK") != NULL && strstr(s_last, "r=not_started") != NULL);
    }
}

/* ---- the watch's own lines ---- */

#define KEY_A "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20"
#define KEY_B "a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3b4b5b6b7b8b9babbbcbdbebfc0"
#define KEY_0 "0000000000000000000000000000000000000000000000000000000000000000"

static bool zeroed(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != 0) {
            return false;
        }
    }
    return true;
}

static void test_own_lines(void)
{
    wwl_cmd_t c;
    char buf[128];

    /* LINK: the host as hex, the port as sent (4840 for the watch's listener: stored, not hard-coded) */
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d792d6d61632e6c6f63616c 4840", &c) == WWL_LINK);
    CHECK(strcmp(c.host, "my-mac.local") == 0 && c.port == 4840);
    CHECK(wwl_parse("WATCH1 WIFI LINK 3139322e302e322e3230 4839", &c) == WWL_LINK);
    CHECK(strcmp(c.host, "192.0.2.20") == 0 && c.port == 4839);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79 65535", &c) == WWL_LINK && c.port == 65535);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79 1023", &c) == WWL_LINK_BAD && c.host[0] == '\0' && c.port == 0);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79 65536", &c) == WWL_LINK_BAD);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79 484000", &c) == WWL_LINK_BAD);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79", &c) == WWL_LINK_BAD);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79 ", &c) == WWL_LINK_BAD);
    CHECK(wwl_parse("WATCH1 WIFI LINK  4840", &c) == WWL_LINK_BAD);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d7 4840", &c) == WWL_LINK_BAD);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d20 4840", &c) == WWL_LINK_BAD); /* a space in the name */
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d7f 4840", &c) == WWL_LINK_BAD); /* not printable */
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79 48x0", &c) == WWL_LINK_BAD);
    CHECK(wwl_parse("WATCH1 WIFI LINK 6d79 4840 1", &c) == WWL_LINK_BAD);
    { /* 64 bytes is the longest name; 65 is refused */
        char line[200] = "WATCH1 WIFI LINK ";
        for (int i = 0; i < 64; i++) {
            strcat(line, "61");
        }
        strcat(line, " 4840");
        CHECK(wwl_parse(line, &c) == WWL_LINK && strlen(c.host) == 64);
        memmove(line + 19, line + 17, strlen(line + 17) + 1);
        line[17] = '6';
        line[18] = '1';
        CHECK(wwl_parse(line, &c) == WWL_LINK_BAD);
    }

    /* PAIR: two 64-digit keys, exact; all-zero keys refused; a refusal leaves no key behind */
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_A " " KEY_B, &c) == WWL_PAIR);
    CHECK(c.mac_pub[0] == 0x01 && c.mac_pub[31] == 0x20 && c.psk[0] == 0xa1 && c.psk[31] == 0xc0);
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_A " " KEY_0, &c) == WWL_PAIR_BAD);
    CHECK(zeroed(c.mac_pub, 32) && zeroed(c.psk, 32));
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_0 " " KEY_B, &c) == WWL_PAIR_BAD);
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_A, &c) == WWL_PAIR_BAD);
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_A "  " KEY_B, &c) == WWL_PAIR_BAD);
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_A " " KEY_B " ", &c) == WWL_PAIR_BAD);
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_A " " KEY_B "00", &c) == WWL_PAIR_BAD);
    CHECK(wwl_parse("WATCH1 WIFI PAIR " KEY_A "x" KEY_B, &c) == WWL_PAIR_BAD);
    CHECK(wwl_parse("WATCH1 WIFI PAIR g102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20 " KEY_B, &c) ==
          WWL_PAIR_BAD);
    CHECK(zeroed(c.mac_pub, 32) && zeroed(c.psk, 32));

    /* FORGET is exact; everything else that is a WIFI line is the engine's; other lines are not ours */
    CHECK(wwl_parse("WATCH1 WIFI FORGET", &c) == WWL_FORGET);
    CHECK(wwl_parse("WATCH1 WIFI FORGET seq=3 i=all", &c) == WWL_ENGINE);
    CHECK(wwl_parse("WATCH1 WIFI", &c) == WWL_ENGINE);
    CHECK(wwl_parse("WATCH1 WIFI LINKS", &c) == WWL_ENGINE);
    CHECK(wwl_parse("WATCH1 WIFIX", &c) == WWL_NOT_WIFI);
    CHECK(wwl_parse("WATCH1 STATUS", &c) == WWL_NOT_WIFI);
    CHECK(wwl_parse("WARDEN1 WIFI LINK 6d79 4840", &c) == WWL_NOT_WIFI);
    CHECK(wwl_parse("", &c) == WWL_NOT_WIFI);
    CHECK(wwl_parse(NULL, &c) == WWL_NOT_WIFI);

    /* the reply carries the PUBLIC key as 64 hex digits, the form the Mac's script reads back */
    {
        uint8_t pub[32];
        for (int i = 0; i < 32; i++) {
            pub[i] = (uint8_t)(i + 1);
        }
        int n = wwl_paired_line(buf, sizeof(buf), pub);
        CHECK(n == (int)strlen(buf));
        CHECK(strcmp(buf, "WATCH1 WIFI PAIRED " KEY_A) == 0);
    }
}

static void test_hello(void)
{
    char buf[128];
    int n = wwl_hello(buf, sizeof(buf), "0.4.0+abc123", 3, 12, "D20261204");

    CHECK(n == (int)strlen(buf));
    CHECK(strcmp(buf, "WATCH1 HELLO fw=0.4.0+abc123 clips=3 results=12 deck=D20261204") == 0);
    wwl_hello(buf, sizeof(buf), "0.4.0", 0, 0, NULL);
    CHECK(strcmp(buf, "WATCH1 HELLO fw=0.4.0 clips=0 results=0 deck=-") == 0);
    wwl_hello(buf, sizeof(buf), "0.4.0", 1, 0, "");
    CHECK(strcmp(buf, "WATCH1 HELLO fw=0.4.0 clips=1 results=0 deck=-") == 0);
    CHECK(wwl_hello(buf, 8, "0.4.0", 1, 0, "") >= 8); /* too small a buffer is reported, never overrun */
}

static void test_net_route(void)
{
    /* the cable protocol, as it is */
    CHECK(wwl_net_route("WATCH1 TIME 1796440000 -480") == WWL_NET_HANDLE);
    CHECK(wwl_net_route("WATCH1 STATUS") == WWL_NET_HANDLE);
    CHECK(wwl_net_route("WATCH1 SYNC") == WWL_NET_HANDLE);
    CHECK(wwl_net_route("WARDEN1 CLIPACK 3 0a1b2c3d") == WWL_NET_HANDLE);
    CHECK(wwl_net_route("WATCH1 RESULTS") == WWL_NET_HANDLE);
    CHECK(wwl_net_route("WATCH1 RESACK n=2 crc=0a1b2c3d") == WWL_NET_HANDLE);
    /* a deck transfer over Wi-Fi is refused: one "WATCH1 DECKERR wifi" per step, nothing for its data lines */
    CHECK(wwl_net_route("WATCH1 DECK BEGIN name=D20261204 n=3") == WWL_NET_DECK_REFUSE);
    CHECK(wwl_net_route("WATCH1 DECK END name=D20261204 n=3") == WWL_NET_DECK_REFUSE);
    CHECK(wwl_net_route("WATCH1 DECK") == WWL_NET_DECK_REFUSE);
    CHECK(wwl_net_route("WATCH1 IMGEND id=i150 part=w crc=0a1b2c3d") == WWL_NET_DECK_REFUSE);
    CHECK(wwl_net_route("WATCH1 DIDEND") == WWL_NET_DECK_REFUSE);
    CHECK(wwl_net_route("WATCH1 IMG id=i150 part=w w=10 h=2 bytes=10 crc=0a1b2c3d") == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 ID AAAA") == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 DID i150") == WWL_NET_DROP);
    /* settings and keys never come over the radio */
    CHECK(wwl_net_route("WATCH1 WIFI FORGET") == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 WIFI PAIR " KEY_A " " KEY_B) == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 WIFI BEGIN seq=1") == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 WIFI LINK 6d79 4840") == WWL_NET_DROP);
    CHECK(wwl_net_route(NULL) == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 BYE") == WWL_NET_BYE);
    CHECK(wwl_net_route("WATCH1 BYEBYE") == WWL_NET_HANDLE); /* (the handler ignores what it does not know) */
    /* 0.6.8: the Mac's answer to an ask comes over the session like any other line ... */
    CHECK(wwl_net_route("WATCH1 ANS id=5-3-deadbeef text=It is 3 pm.") == WWL_NET_HANDLE);
    CHECK(wwl_net_route("WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8ee cHd3d8+qGFNDEpDLraoQU0MSmLy8myA1JQKYzLuKMDU=") == WWL_NET_HANDLE);
    CHECK(wwl_net_route("WATCH1 AUDEND id=5-3-deadbeef n=3 smp=160 crc=da0f4de5") == WWL_NET_HANDLE);
    /* ... and the USB test mode never does (dropped here, refused again in link_handle_line) */
    CHECK(wwl_net_route("WATCH1 TEST ASK ms=700") == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 TEST PLAY") == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 TEST PRESS ms=700") == WWL_NET_DROP);
    CHECK(wwl_net_route("WATCH1 DECKS") == WWL_NET_HANDLE);
}

/* ---- the radio policy ---- */

/* A paired watch on battery at 3.9 V, storage ready, nothing waiting, nothing happening. (cable = true only
 * matters once a test sets usb: "on USB power and the Mac is talking over the cable", the 0.6.3 meaning of usb.) */
static wnp_in_t quiet_in(uint32_t now)
{
    wnp_in_t in = {.now_ms = now, .paired = true, .vbat_known = true, .vbat_mv = 3900, .storage_ready = true,
                   .radio_down = true, .cable = true};
    return in;
}

/* Ticks every 100 ms from *now for ms with the same inputs; returns the first command that is not NONE (and stops
 * there), or NONE. */
static wnp_cmd_t run(wnp_t *p, wnp_in_t in, uint32_t *now, uint32_t ms)
{
    uint32_t end = *now + ms;

    in.clip_saved = false;
    in.ask_saved = false;
    in.linked = false;
    in.ended = false;
    while ((int32_t)(end - *now) > 0) {
        *now += 100;
        in.now_ms = *now;
        wnp_cmd_t cmd = wnp_tick(p, &in);
        if (cmd != WNP_NONE) {
            return cmd;
        }
    }
    return WNP_NONE;
}

static wnp_cmd_t tick1(wnp_t *p, wnp_in_t in, uint32_t *now)
{
    *now += 100;
    in.now_ms = *now;
    return wnp_tick(p, &in);
}

static void test_policy_default_off(void)
{
    wnp_t p;
    uint32_t now = 1000;
    wnp_in_t in = quiet_in(now);

    /* paired, nothing waiting, on battery: the radio never starts */
    wnp_init(&p);
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);
    CHECK(p.phase == WNP_IDLE);

    /* not paired: never, whatever else is true */
    wnp_init(&p);
    in = quiet_in(now);
    in.paired = false;
    in.usb = true;
    in.clips = 5;
    in.results = 2;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = false;
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);
}

static void test_policy_saved(void)
{
    wnp_t p;
    uint32_t now = 5000;
    wnp_in_t in = quiet_in(now);

    /* a clip was saved: ON exactly 5 s later, not before */
    wnp_init(&p);
    in.clips = 1;
    p.boot_checked = true; /* (the at-boot trigger is tested on its own) */
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    uint32_t saved_at = now;
    CHECK(run(&p, in, &now, 4800) == WNP_NONE);
    CHECK(run(&p, in, &now, 400) == WNP_START);
    CHECK(now - saved_at >= WNP_SAVED_DELAY_MS && now - saved_at <= WNP_SAVED_DELAY_MS + 100);
    CHECK(p.phase == WNP_CONNECTING);

    /* a second clip inside the 5 s restarts them */
    wnp_init(&p);
    p.boot_checked = true;
    in = quiet_in(now);
    in.clips = 1;
    in.clip_saved = true;
    tick1(&p, in, &now);
    CHECK(run(&p, in, &now, 3000) == WNP_NONE);
    in.clips = 2;
    in.clip_saved = true;
    tick1(&p, in, &now);
    CHECK(run(&p, in, &now, 4800) == WNP_NONE);
    CHECK(run(&p, in, &now, 400) == WNP_START);

    /* the cable took the clip in those 5 s: nothing is waiting, no radio */
    wnp_init(&p);
    p.boot_checked = true;
    in = quiet_in(now);
    in.clips = 1;
    in.clip_saved = true;
    tick1(&p, in, &now);
    in.clips = 0;
    CHECK(run(&p, in, &now, 60000) == WNP_NONE);
    CHECK(!p.saved_armed);
}

/* 0.6.8: an ASK clip syncs at once: no 5 s, no backoff. Everything else still holds. */
static void test_policy_ask(void)
{
    wnp_t p;
    uint32_t now = 5000;
    wnp_in_t in = quiet_in(now);

    /* at once: the very tick it was saved, where an ordinary clip waits 5 s */
    wnp_init(&p);
    p.boot_checked = true;
    in.clips = 1;
    in.clip_saved = true;
    in.ask_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_START && p.phase == WNP_CONNECTING && !p.ask_armed && !p.saved_armed);

    /* the capture is still finishing the clip on flash: it starts the moment that is over (not 5 s after) */
    wnp_init(&p);
    p.boot_checked = true;
    in = quiet_in(now);
    in.clips = 1;
    in.mic = true;
    in.clip_saved = true;
    in.ask_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = in.ask_saved = false;
    CHECK(run(&p, in, &now, 3000) == WNP_NONE);
    in.mic = false;
    CHECK(tick1(&p, in, &now) == WNP_START);
    /* an ordinary clip in the same spot waits its 5 s */
    wnp_init(&p);
    p.boot_checked = true;
    in = quiet_in(now);
    in.clips = 1;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE && run(&p, in, &now, 4000) == WNP_NONE);

    /* a backoff does not hold it back (she is waiting for the answer); it does hold an ordinary clip back */
    wnp_init(&p);
    p.boot_checked = true;
    p.failures = 3;
    p.retry_at = now + 600000;
    in = quiet_in(now);
    in.clips = 1;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE && run(&p, in, &now, 60000) == WNP_NONE);
    in.ask_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_START);
    /* ... and an attempt that fails is a failure like any other: the backoff goes on from there, the ask is spent */
    in.ask_saved = false;
    in.ended = true;
    in.ended_linked = false;
    CHECK(tick1(&p, in, &now) == WNP_STOP && p.failures == 4 && p.phase == WNP_IDLE && !p.ask_armed);
    in.ended = false;
    in.clip_saved = false;
    in.clips = 1;
    CHECK(run(&p, in, &now, 100000) == WNP_NONE);

    /* the rules that stay: not paired, a cable that is the link, a flat battery, nothing waiting (the cable took it) */
    static const struct {
        bool paired, usb, cable, vbat_known;
        int vbat_mv;
        unsigned clips;
    } blocked[] = {
        {false, false, true, true, 3900, 1}, {true, true, true, true, 3900, 1},  {true, false, true, true, 3400, 1},
        {true, false, true, true, 3900, 0},
    };
    for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++) {
        wnp_init(&p);
        p.boot_checked = true;
        in = quiet_in(now);
        in.paired = blocked[i].paired;
        in.usb = blocked[i].usb;
        in.cable = blocked[i].cable;
        in.vbat_mv = blocked[i].vbat_mv;
        in.clips = blocked[i].clips;
        in.clip_saved = true;
        in.ask_saved = true;
        CHECK(tick1(&p, in, &now) == WNP_NONE);
        in.clip_saved = in.ask_saved = false;
        CHECK(run(&p, in, &now, 20000) == WNP_NONE);
    }
    /* the cable stops being the link (and the clip is still there) within the ask's 90 s: it goes at once */
    wnp_init(&p);
    p.boot_checked = true;
    in = quiet_in(now);
    in.usb = true;
    in.cable = true;
    in.clips = 1;
    in.clip_saved = true;
    in.ask_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = in.ask_saved = false;
    CHECK(run(&p, in, &now, 30000) == WNP_NONE);
    in.usb = false;
    CHECK(tick1(&p, in, &now) == WNP_START);
    /* ... but its "now" is not for ever: after WNP_ASK_ARM_MS the usual 5 s apply again (and a backoff holds) */
    wnp_init(&p);
    p.boot_checked = true;
    p.failures = 2;
    p.retry_at = now + 3600000;
    in = quiet_in(now);
    in.clips = 1;
    in.usb = true;
    in.cable = true;
    in.clip_saved = true;
    in.ask_saved = true;
    tick1(&p, in, &now);
    in.clip_saved = in.ask_saved = false;
    CHECK(run(&p, in, &now, WNP_ASK_ARM_MS + 5000) == WNP_NONE);
    in.usb = false;
    CHECK(tick1(&p, in, &now) == WNP_NONE && !p.ask_armed);
    CHECK(run(&p, in, &now, 60000) == WNP_NONE);
}

static void test_policy_usb(void)
{
    wnp_t p;
    uint32_t now = 9000;
    wnp_in_t in = quiet_in(now);

    /* 0.6.3: on USB power the cable is the link — never start a Wi-Fi sync in any state */
    wnp_init(&p);
    in.usb = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    CHECK(run(&p, in, &now, 3 * WNP_USB_PERIOD_MS) == WNP_NONE);
    CHECK(p.phase == WNP_IDLE);

    /* even at boot, with clips, results and clip_saved: usb=true never starts */
    wnp_init(&p);
    in = quiet_in(now);
    in.usb = true;
    in.clips = 3;
    in.results = 2;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = false;
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);
    CHECK(p.phase == WNP_IDLE);
    /* unplugging onto battery lets the normal triggers run */
    in.usb = false;
    CHECK(tick1(&p, in, &now) == WNP_START);

    /* plugging USB while CONNECTING, SESSION or LINGER stops the radio at once and never restarts on USB */
    in.usb = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
    CHECK(p.phase == WNP_IDLE && p.failures == 0);
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);

    /* during SESSION */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = false;
    CHECK(p.phase == WNP_SESSION);
    in.usb = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
    CHECK(p.phase == WNP_IDLE);
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);

    /* during LINGER */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = in.ended = in.ended_linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = in.ended = in.ended_linked = false;
    CHECK(p.phase == WNP_LINGER);
    in.usb = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
    CHECK(p.phase == WNP_IDLE);

    /* after a failure + expired backoff with clips waiting: usb=true still never starts, usb=false retries */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    CHECK(run(&p, in, &now, WNP_CONNECT_MS + 100) == WNP_STOP);
    CHECK(p.failures == 1);
    in.usb = true;
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);
    CHECK(p.phase == WNP_IDLE);
    in.usb = false;
    CHECK(tick1(&p, in, &now) == WNP_START);

    /* on battery with nothing waiting: still stays off */
    wnp_init(&p);
    in = quiet_in(now);
    CHECK(run(&p, in, &now, 3 * WNP_USB_PERIOD_MS) == WNP_NONE);
}

static void test_policy_boot(void)
{
    wnp_t p;
    uint32_t now = 100;
    wnp_in_t in = quiet_in(now);

    /* at boot with clips waiting: once the storage is ready */
    wnp_init(&p);
    in.storage_ready = false;
    in.clips = 0; /* (not counted yet) */
    CHECK(run(&p, in, &now, 120000) == WNP_NONE);
    in.storage_ready = true;
    in.clips = 2;
    CHECK(tick1(&p, in, &now) == WNP_START);

    /* at boot with only card results waiting */
    wnp_init(&p);
    in = quiet_in(now);
    in.results = 4;
    CHECK(tick1(&p, in, &now) == WNP_START);

    /* at boot with nothing waiting: no radio, and clips that appear later do not count as "boot" */
    wnp_init(&p);
    in = quiet_in(now);
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clips = 1;
    CHECK(run(&p, in, &now, 600000) == WNP_NONE);
}

static void test_policy_mic(void)
{
    wnp_t p;
    uint32_t now = 700;
    wnp_in_t in = quiet_in(now);

    /* no radio start while recording, whatever is due */
    wnp_init(&p);
    in.clips = 3;
    in.mic = true;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    CHECK(run(&p, in, &now, 120000) == WNP_NONE);
    CHECK(p.phase == WNP_IDLE);
    /* once the capture is over, the waiting at-boot trigger starts at once */
    in.mic = false;
    CHECK(tick1(&p, in, &now) == WNP_START);

    /* on battery: the 5 s count from the END of the capture (the flash write included), not from "Saved" */
    wnp_init(&p);
    p.boot_checked = true;
    in = quiet_in(now);
    in.clips = 1;
    in.mic = true;
    in.clip_saved = true;
    tick1(&p, in, &now);
    CHECK(run(&p, in, &now, 20000) == WNP_NONE); /* a long hold after the first clip of a 30 s split */
    in.mic = false;
    uint32_t over = now;
    CHECK(run(&p, in, &now, 4800) == WNP_NONE);
    CHECK(run(&p, in, &now, 400) == WNP_START);
    CHECK(now - over >= WNP_SAVED_DELAY_MS);

    /* a hold while CONNECTING: STOP in that very tick, and it is not a failure */
    in.mic = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
    CHECK(p.phase == WNP_IDLE && p.failures == 0);
    /* nothing while she holds; 5 s after she lets go the sync that was cut short is tried again, even if that hold
     * saved no clip */
    in.radio_down = false; /* the radio is still going down */
    CHECK(run(&p, in, &now, 3000) == WNP_NONE);
    in.mic = false;
    CHECK(run(&p, in, &now, 10000) == WNP_NONE); /* not while the old radio task is still there */
    in.radio_down = true;
    CHECK(run(&p, in, &now, 200) == WNP_START);

    /* a hold during a SESSION: STOP at once */
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = false;
    CHECK(p.phase == WNP_SESSION);
    in.mic = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
    CHECK(p.phase == WNP_IDLE && p.failures == 0 && p.saved_armed);

    /* a hold during the 5 s after a session: STOP at once */
    in.mic = false;
    CHECK(run(&p, in, &now, 6000) == WNP_START);
    in.linked = true;
    tick1(&p, in, &now);
    in.linked = false;
    in.ended = in.ended_linked = true;
    tick1(&p, in, &now);
    in.ended = in.ended_linked = false;
    CHECK(p.phase == WNP_LINGER);
    in.mic = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP);

    /* the cards on screen (or a deck coming in) hold the radio off the same way */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    in.busy = true;
    CHECK(run(&p, in, &now, 60000) == WNP_NONE);
    in.busy = false;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.busy = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
}

/* DeepSeek 12-04: a session that linked but left a clip unsent (no CLIPACK in time) must still be retried on battery. */
static void test_policy_unfinished_session_retries(void)
{
    wnp_t p;
    uint32_t now = 1000;
    wnp_init(&p);
    wnp_in_t in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE); /* SESSION */
    in.linked = false;
    in.ended = in.ended_linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE); /* LINGER, the clip still on the watch */
    in.ended = in.ended_linked = false;
    CHECK(run(&p, in, &now, 6000) == WNP_STOP);
    CHECK(p.failures == 1 && p.phase == WNP_IDLE);
    CHECK(run(&p, in, &now, 59000) == WNP_NONE);
    CHECK(run(&p, in, &now, 2000) == WNP_START); /* tried again after the 1 min backoff */

    /* and a session that DID take everything ends clean: no retry */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = false;
    in.clips = 0;
    in.ended = in.ended_linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.ended = in.ended_linked = false;
    CHECK(run(&p, in, &now, 6000) == WNP_STOP);
    CHECK(p.failures == 0);
    CHECK(run(&p, in, &now, 4u * 3600000u) == WNP_NONE);
}

static void test_policy_backoff(void)
{
    static const uint32_t want_min[] = {1, 2, 4, 8, 16, 30, 30, 30};
    wnp_t p;
    uint32_t now = 4000;
    wnp_in_t in = quiet_in(now);

    CHECK(wnp_backoff_ms(0) == 60000);
    for (unsigned i = 0; i < 8; i++) {
        CHECK(wnp_backoff_ms(i + 1) == want_min[i] * 60000u);
    }
    CHECK(wnp_backoff_ms(1000) == 30u * 60000u);
    CHECK(wnp_backoff_ms(0xFFFFFFFFu) == 30u * 60000u);

    /* no connection for 20 s: give up (STOP), then 1, 2, 4, 8, 16, 30, 30 min between attempts */
    wnp_init(&p);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START); /* the at-boot trigger */
    for (unsigned i = 0; i < 8; i++) {
        uint32_t started = now;
        CHECK(run(&p, in, &now, WNP_CONNECT_MS - 200) == WNP_NONE);
        CHECK(run(&p, in, &now, 400) == WNP_STOP);
        CHECK(now - started >= WNP_CONNECT_MS && now - started <= WNP_CONNECT_MS + 100);
        CHECK(p.failures == i + 1 && p.phase == WNP_IDLE);
        uint32_t stopped = now;
        CHECK(run(&p, in, &now, want_min[i] * 60000u - 200) == WNP_NONE);
        CHECK(run(&p, in, &now, 400) == WNP_START);
        CHECK(now - stopped >= want_min[i] * 60000u);
    }

    /* a new clip does not jump the wait (battery first) */
    CHECK(run(&p, in, &now, 20100) == WNP_STOP);
    in.clips = 2;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = false;
    CHECK(run(&p, in, &now, 29u * 60000u) == WNP_NONE);
    CHECK(run(&p, in, &now, 60000) == WNP_START);

    /* an attempt that ends by itself before a session (wrong password, the Mac not listening) is a failure too */
    wnp_init(&p);
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.ended = true;
    in.ended_linked = false;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
    in.ended = false;
    CHECK(p.failures == 1);
    CHECK(run(&p, in, &now, 59000) == WNP_NONE);
    CHECK(run(&p, in, &now, 1500) == WNP_START);

    /* a session resets the count: the next failure waits 1 min again */
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = false;
    in.ended = in.ended_linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.ended = in.ended_linked = false;
    CHECK(p.failures == 0 && p.phase == WNP_LINGER);

    /* nothing waiting after a failure on battery: no retry at all */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    CHECK(run(&p, in, &now, 20100) == WNP_STOP);
    in.clips = 0; /* the cable took it meanwhile */
    CHECK(run(&p, in, &now, 4u * 3600000u) == WNP_NONE);

    /* a session that connects just inside the 20 s is not cut */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    CHECK(run(&p, in, &now, 19500) == WNP_NONE);
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = false;
    CHECK(run(&p, in, &now, 600000) == WNP_NONE); /* a long sync is not timed out (0.6.5: only after 20 min) */
    CHECK(p.phase == WNP_SESSION);

    /* the clock wrapping (49 days) breaks nothing */
    wnp_init(&p);
    now = 0xFFFFFFFFu - 30000u;
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    CHECK(run(&p, in, &now, 20100) == WNP_STOP);
    uint32_t stopped = now;
    CHECK(run(&p, in, &now, 59500) == WNP_NONE);
    CHECK(run(&p, in, &now, 1000) == WNP_START);
    CHECK((uint32_t)(now - stopped) >= 60000u);
}

static void test_policy_battery(void)
{
    wnp_t p;
    uint32_t now = 2500;
    wnp_in_t in = quiet_in(now);

    CHECK(wnp_power_ok(false, true, 3500));
    CHECK(!wnp_power_ok(false, true, 3499));
    CHECK(wnp_power_ok(true, true, 3000)); /* on USB the cell's voltage does not matter */
    CHECK(wnp_power_ok(true, false, 0));
    CHECK(wnp_power_ok(false, false, 0));  /* a voltage that cannot be read is not "under 3.5 V" */

    /* under 3.5 V on battery: no radio at all, whatever is waiting */
    wnp_init(&p);
    in.vbat_mv = 3499;
    in.clips = 4;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = false;
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);
    /* at exactly 3.5 V it may run */
    in.vbat_mv = 3500;
    CHECK(tick1(&p, in, &now) == WNP_START);
    /* the cell sags under 3.5 V while the radio is on: off at once (not counted as a failure) */
    in.vbat_mv = 3400;
    CHECK(tick1(&p, in, &now) == WNP_STOP);
    CHECK(p.phase == WNP_IDLE && p.failures == 0);
    CHECK(run(&p, in, &now, 600000) == WNP_NONE);
    /* on USB power the cable is the link: no Wi-Fi sync even with a low cell and clips waiting */
    in.usb = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    CHECK(run(&p, in, &now, 600000) == WNP_NONE);
}

static void test_policy_session_end(void)
{
    wnp_t p;
    uint32_t now = 3000;
    wnp_in_t in = quiet_in(now);

    /* OFF 5 s after the session ends, not before; then nothing more */
    wnp_init(&p);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = false;
    CHECK(run(&p, in, &now, 30000) == WNP_NONE);
    in.clips = 0; /* synced */
    in.ended = in.ended_linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.ended = in.ended_linked = false;
    uint32_t ended = now;
    CHECK(run(&p, in, &now, WNP_LINGER_MS - 200) == WNP_NONE);
    CHECK(run(&p, in, &now, 400) == WNP_STOP);
    CHECK(now - ended >= WNP_LINGER_MS && now - ended <= WNP_LINGER_MS + 100);
    CHECK(p.phase == WNP_IDLE);
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);

    /* a whole session between two ticks (linked and ended together) is a session, not a failure */
    wnp_init(&p);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = in.ended = in.ended_linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    CHECK(p.phase == WNP_LINGER && p.failures == 0);
    in.linked = in.ended = in.ended_linked = false;
    CHECK(run(&p, in, &now, 5200) == WNP_STOP);

    /* the pairing is forgotten while the radio is on: off at once */
    wnp_init(&p);
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.paired = false;
    CHECK(tick1(&p, in, &now) == WNP_STOP);

    /* no new start until the last radio task is really gone */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    in.radio_down = false;
    CHECK(run(&p, in, &now, 60000) == WNP_NONE);
    in.radio_down = true;
    CHECK(tick1(&p, in, &now) == WNP_START);
}

static void test_gate(void)
{
    wnp_gate_t g = {0};

    /* the radio starts only while no hold wants the microphone */
    CHECK(!wnp_gate_mic_may_open(&g)); /* nobody asked */
    CHECK(wnp_gate_radio_begin(&g));
    CHECK(!wnp_gate_radio_begin(&g)); /* one radio owner at a time */
    CHECK(!wnp_gate_radio_must_stop(&g));
    /* a hold during a radio session: the radio is told to stop; the mic may NOT open until it is off */
    wnp_gate_mic_ask(&g);
    CHECK(wnp_gate_radio_must_stop(&g));
    CHECK(!wnp_gate_mic_may_open(&g));
    wnp_gate_radio_end(&g);
    CHECK(wnp_gate_mic_may_open(&g));
    /* while she records, no radio */
    CHECK(!wnp_gate_radio_begin(&g));
    CHECK(wnp_gate_mic_may_open(&g));
    wnp_gate_mic_done(&g);
    CHECK(!wnp_gate_mic_may_open(&g));
    CHECK(wnp_gate_radio_begin(&g));
    wnp_gate_radio_end(&g);
    /* a hold with the radio off opens at once */
    wnp_gate_mic_ask(&g);
    CHECK(wnp_gate_mic_may_open(&g));
    wnp_gate_mic_done(&g);
    /* never both, in any order of the six calls (every sequence of length 8) */
    for (unsigned seq = 0; seq < 6u * 6u * 6u * 6u * 6u * 6u * 6u * 6u; seq++) {
        wnp_gate_t t = {0};
        bool mic_open = false;
        bool radio = false;
        unsigned s = seq;
        for (int step = 0; step < 8; step++, s /= 6) {
            switch (s % 6) {
            case 0:
                wnp_gate_mic_ask(&t);
                break;
            case 1: /* the capture opens the mic only when this says so */
                if (wnp_gate_mic_may_open(&t)) {
                    mic_open = true;
                }
                break;
            case 2: /* the capture closes the mic, then says done */
                mic_open = false;
                wnp_gate_mic_done(&t);
                break;
            case 3:
                if (wnp_gate_radio_begin(&t)) {
                    radio = true;
                }
                break;
            case 4: /* the net task turns the radio off, then says so (only its owner does) */
                if (radio) {
                    radio = false;
                    wnp_gate_radio_end(&t);
                }
                break;
            default:
                (void)wnp_gate_radio_must_stop(&t);
                break;
            }
            if (mic_open && radio) {
                s_failed++;
                printf("FAIL gate: mic and radio together (seq %u step %d)\n", seq, step);
                return;
            }
        }
    }
    s_checks++;
}

/* 0.6.4 (design rule 12-05: the mic records from the instant the button goes down, every time, with no wait of
 * any length). The mic no longer asks wnp_gate_mic_may_open: it opens the moment it has asked. What the gate still
 * promises, in any order of the calls: from the ask until the mic is done, no radio STARTS, and a radio that was on
 * is told to stop for the whole time. So the two overlap only while a radio that was already on goes down. */
static void test_gate_mic_never_waits(void)
{
    wnp_gate_t g = {0};

    CHECK(!wnp_gate_radio_is_on(&g));
    CHECK(wnp_gate_radio_begin(&g) && wnp_gate_radio_is_on(&g));
    wnp_gate_mic_ask(&g); /* she pressed during a sync: the mic is open from here */
    CHECK(wnp_gate_radio_is_on(&g) && wnp_gate_radio_must_stop(&g));
    wnp_gate_radio_end(&g); /* the orderly stop finished beside the open mic */
    CHECK(!wnp_gate_radio_is_on(&g) && wnp_gate_radio_must_stop(&g) && !wnp_gate_radio_begin(&g));
    wnp_gate_mic_done(&g);
    CHECK(!wnp_gate_radio_must_stop(&g) && wnp_gate_radio_begin(&g));
    wnp_gate_radio_end(&g);

    for (unsigned seq = 0; seq < 5u * 5u * 5u * 5u * 5u * 5u * 5u * 5u; seq++) {
        wnp_gate_t t = {0};
        bool mic_open = false;
        bool radio = false;
        bool started_with_mic = false;
        unsigned s = seq;
        for (int step = 0; step < 8; step++, s /= 5) {
            switch (s % 5) {
            case 0: /* a press: ask, and the mic is open at once */
                wnp_gate_mic_ask(&t);
                mic_open = true;
                break;
            case 1: /* the capture closes the mic, then says done */
                mic_open = false;
                wnp_gate_mic_done(&t);
                break;
            case 2:
                if (wnp_gate_radio_begin(&t)) {
                    started_with_mic = started_with_mic || mic_open;
                    radio = true;
                }
                break;
            case 3:
                if (radio) {
                    radio = false;
                    wnp_gate_radio_end(&t);
                }
                break;
            default:
                break;
            }
            if (started_with_mic || (mic_open && radio && !wnp_gate_radio_must_stop(&t)) ||
                wnp_gate_radio_is_on(&t) != radio) {
                s_failed++;
                printf("FAIL gate 0.6.4: a radio started or kept running with the mic (seq %u step %d)\n", seq, step);
                return;
            }
        }
    }
    s_checks++;
}

/* 0.6.5. 12-05: the cable stopped answering at 16:15 and stayed dead until the 20:24 reboot; from 19:35 the watch
 * sat on that cable with 10 clips and 0.6.3's "never Wi-Fi on USB power" kept them there. USB power stands in for
 * Wi-Fi only while the Mac really talks over the cable. */
static void test_policy_dead_cable_and_charger(void)
{
    wnp_t p;
    uint32_t now = 5000;
    wnp_in_t in;

    /* the rule itself */
    CHECK(!wnp_cable_is_link(false, 0, true, 0));                         /* no USB power: never */
    CHECK(wnp_cable_is_link(true, 0, false, 0));                          /* just plugged in: give the Mac a minute */
    CHECK(wnp_cable_is_link(true, WNP_CABLE_GRACE_MS - 1, false, 0));
    CHECK(!wnp_cable_is_link(true, WNP_CABLE_GRACE_MS, false, 0));        /* a charger, or a dead cable */
    CHECK(!wnp_cable_is_link(true, 3600000, false, 100));                 /* line_ago means nothing without a line */
    CHECK(wnp_cable_is_link(true, 3600000, true, WNP_CABLE_FRESH_MS - 1)); /* the Mac asked 2 min ago at most */
    CHECK(!wnp_cable_is_link(true, 3600000, true, WNP_CABLE_FRESH_MS));    /* it went quiet */
    CHECK(wnp_cable_is_link(true, 10, true, 4000000000u));                /* the grace needs no line */
    CHECK(WNP_CABLE_GRACE_MS >= 30000U && WNP_CABLE_FRESH_MS >= 2U * 27000U); /* the Mac asks every ~27 s */

    /* on USB power with a dead cable (or on a charger): a saved clip syncs over Wi-Fi as on battery */
    wnp_init(&p);
    in = quiet_in(now);
    in.usb = true;
    in.cable = false;
    in.clips = 10;
    CHECK(tick1(&p, in, &now) == WNP_START); /* at boot with clips waiting */
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE && p.phase == WNP_SESSION);
    in.linked = false;
    in.ended = in.ended_linked = true;
    in.clips = 0;
    CHECK(tick1(&p, in, &now) == WNP_NONE && p.phase == WNP_LINGER);
    in.ended = in.ended_linked = false;
    CHECK(run(&p, in, &now, WNP_LINGER_MS + 200) == WNP_STOP && p.failures == 0);
    in.clip_saved = true;
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = false;
    CHECK(run(&p, in, &now, WNP_SAVED_DELAY_MS + 200) == WNP_START);
    /* the Mac starts talking over the cable mid-attempt: the radio goes off at once, no failure, none on the cable */
    in.cable = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP && p.phase == WNP_IDLE && p.failures == 0);
    CHECK(run(&p, in, &now, 3600000) == WNP_NONE);
    /* the cable dies again (plugged in, no line for 2 min): Wi-Fi takes over, the clip is not stuck */
    in.cable = false;
    in.clip_saved = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.clip_saved = false;
    CHECK(run(&p, in, &now, WNP_SAVED_DELAY_MS + 200) == WNP_START);
    /* 0.6.5 review: a live cable cuts a sync, then dies before it took the clip: Wi-Fi tries again, no new save needed */
    wnp_init(&p);
    in = quiet_in(now);
    in.usb = true;
    in.cable = false;
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START); /* clips waiting at boot */
    in.cable = true;
    CHECK(tick1(&p, in, &now) == WNP_STOP && p.phase == WNP_IDLE);
    CHECK(run(&p, in, &now, 1000) == WNP_NONE);
    in.cable = false;
    CHECK(run(&p, in, &now, WNP_SAVED_DELAY_MS + 200) == WNP_START);
    /* a low cell on USB power with a dead cable: USB power still feeds the radio */
    wnp_init(&p);
    in = quiet_in(now);
    in.usb = true;
    in.cable = false;
    in.vbat_mv = 3300;
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    /* a mic hold and the cards still win on a dead cable */
    wnp_init(&p);
    in = quiet_in(now);
    in.usb = true;
    in.cable = false;
    in.clips = 1;
    in.mic = true;
    CHECK(run(&p, in, &now, 60000) == WNP_NONE);
}

/* 0.6.5: no session is longer than WNP_SESSION_MAX_MS; what is left is retried with the backoff. */
static void test_policy_session_cap(void)
{
    wnp_t p;
    uint32_t now = 7000;
    wnp_in_t in = quiet_in(now);

    wnp_init(&p);
    in.clips = 3;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE && p.phase == WNP_SESSION);
    in.linked = false;
    CHECK(run(&p, in, &now, WNP_SESSION_MAX_MS - 1000) == WNP_NONE && p.phase == WNP_SESSION);
    CHECK(run(&p, in, &now, 2000) == WNP_STOP);
    CHECK(p.phase == WNP_IDLE && p.failures == 1);
    in.radio_down = false; /* the task is still going down */
    CHECK(run(&p, in, &now, 2 * WNP_BACKOFF_MIN_MS) == WNP_NONE);
    in.radio_down = true;
    CHECK(tick1(&p, in, &now) == WNP_START); /* retried once the task is gone and the minute is over */
    /* a session that ends in time is not cut */
    wnp_init(&p);
    in = quiet_in(now);
    in.clips = 1;
    CHECK(tick1(&p, in, &now) == WNP_START);
    in.linked = true;
    CHECK(tick1(&p, in, &now) == WNP_NONE);
    in.linked = false;
    CHECK(run(&p, in, &now, WNP_SESSION_MAX_MS - 5000) == WNP_NONE);
    in.ended = in.ended_linked = true;
    in.clips = 0;
    CHECK(tick1(&p, in, &now) == WNP_NONE && p.phase == WNP_LINGER && p.failures == 0);
    CHECK(WNP_SESSION_MAX_MS >= 5U * 60U * 1000U);
}

/* 0.6.5: the two watchdogs' rules. */
static void test_watchdogs(void)
{
    wnp_dog_t d = {0};
    uint32_t now = 0xFFFFF000u; /* across the clock's wrap */

    /* the cable: on USB power, silent for 3 min, three tries per plug-in */
    CHECK(!wnp_cable_heal_due(false, 4000000000u, 0)); /* on battery: never */
    CHECK(!wnp_cable_heal_due(true, WNP_HEAL_QUIET_MS - 1, 0));
    CHECK(wnp_cable_heal_due(true, WNP_HEAL_QUIET_MS, 0));
    CHECK(wnp_cable_heal_due(true, WNP_HEAL_QUIET_MS, WNP_HEAL_MAX - 1));
    CHECK(!wnp_cable_heal_due(true, 4000000000u, WNP_HEAL_MAX)); /* a charger: three tries, then nothing */
    CHECK(WNP_HEAL_QUIET_MS > WNP_CABLE_FRESH_MS && WNP_HEAL_QUIET_MS >= 4U * 27000U); /* never between two cycles */
    /* how long it has been silent: the newest of "power arrived", "a line", "a try" */
    CHECK(wnp_cable_quiet_ms(200000, false, 0, false, 0) == 200000);        /* nothing yet in this plug-in */
    CHECK(wnp_cable_quiet_ms(200000, true, 30000, false, 0) == 30000);      /* the Mac asked 30 s ago */
    CHECK(wnp_cable_quiet_ms(200000, true, 3600000, false, 0) == 200000);   /* that line was before this plug-in */
    CHECK(wnp_cable_quiet_ms(400000, false, 0, true, 150000) == 150000);    /* a try 150 s ago: wait for its 3 min */
    CHECK(wnp_cable_quiet_ms(400000, true, 20000, true, 150000) == 20000);
    CHECK(wnp_cable_quiet_ms(400000, false, 12345, false, 99) == 400000);   /* unset fields are not looked at */
    /* 12-05 as it would go now: plugged in at 16:15 after 3 h of Wi-Fi, the Mac's lines never arrive */
    {
        unsigned tries = 0;
        uint32_t try_at = 0;
        uint32_t first = 0, last = 0;
        for (uint32_t t = 0; t <= 18u * 60u * 1000u; t += 1000) { /* 16:15 .. 16:33, the link task's 1 s pass */
            uint32_t quiet = wnp_cable_quiet_ms(t, true, t + 3u * 3600u * 1000u, tries > 0, t - try_at);
            if (wnp_cable_heal_due(true, quiet, tries)) {
                tries++;
                try_at = t;
                first = first == 0 ? t : first;
                last = t;
            }
            /* and Wi-Fi is no longer held off by the dead cable once the first minute is over */
            CHECK(wnp_cable_is_link(true, t, false, 0) == (t < WNP_CABLE_GRACE_MS));
        }
        CHECK(tries == WNP_HEAL_MAX && first == WNP_HEAL_QUIET_MS && last == 3u * WNP_HEAL_QUIET_MS);
    }

    /* the net task: hung only when told to stop AND still running for 2 min without a break */
    CHECK(!wnp_dog_tick(&d, now, false, false));
    CHECK(!wnp_dog_tick(&d, now, true, false)); /* a long session is not a hang */
    now += 10u * 60u * 1000u;
    CHECK(!wnp_dog_tick(&d, now, true, false));
    CHECK(!wnp_dog_tick(&d, now, true, true)); /* told to stop: the clock starts */
    now += WNP_STUCK_MS - 1;
    CHECK(!wnp_dog_tick(&d, now, true, true));
    now += 1;
    CHECK(wnp_dog_tick(&d, now, true, true));
    CHECK(wnp_dog_tick(&d, now + 5000, true, true)); /* and stays so (the restart waits for a hold to end) */
    CHECK(!wnp_dog_tick(&d, now + 6000, false, true)); /* the task went: all is well */
    CHECK(!wnp_dog_tick(&d, now + 7000, true, true));  /* a new task told to stop starts a new clock */
    CHECK(!wnp_dog_tick(&d, now + 7000 + WNP_STUCK_MS - 1, true, true));
    CHECK(!wnp_dog_tick(&d, now + 7000 + WNP_STUCK_MS, true, false)); /* the stop was taken back: not hung */
    CHECK(!wnp_dog_tick(&d, now + 8000 + WNP_STUCK_MS, true, true));
    /* the orderly stop (2 x 1 s), a send (5 s) and the CLIPACK wait (5 s) all fit many times over */
    CHECK(WNP_STUCK_MS >= 60000U);
}

int main(void)
{
    test_watchdogs();
    test_policy_dead_cable_and_charger();
    test_policy_session_cap();
    test_gate_mic_never_waits();
    test_wifi_lines();
    test_own_lines();
    test_hello();
    test_net_route();
    test_policy_default_off();
    test_policy_saved();
    test_policy_ask();
    test_policy_usb();
    test_policy_boot();
    test_policy_mic();
    test_policy_backoff();
    test_policy_unfinished_session_retries();
    test_policy_battery();
    test_policy_session_end();
    test_gate();
    printf("test_net: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed == 0 ? 0 : 1;
}
