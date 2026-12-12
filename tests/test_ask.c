/* 0.6.8, "Ask JARVIS from the wrist": every decision of the feature, on the host. The gesture and its test injection,
 * the session's waits, the Mac's ANS / AUD / AUDEND lines (parsed, and checked against lines the Mac's own
 * tools/watch/watch_ask.py made: ask_vectors.h), the per-record ADPCM decode against the Mac's decoder, the ring, the
 * stream's holes, the player's start / underrun / end, the play gates and the answer's word wrap. */
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ask_vectors.h"
#include "watch_ask.h"
#include "watch_audio.h"
#include "watch_clip.h"
#include "watch_nav.h"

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

#define CHECK_STR(a, b)                                                                          \
    do {                                                                                         \
        s_checks++;                                                                              \
        if (strcmp((a), (b)) != 0) {                                                             \
            s_failures++;                                                                        \
            printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b));              \
        }                                                                                        \
    } while (0)

/* ---- the gesture ---- */

static bool gstep(wa_gest_t *g, bool real, bool sim, bool ok, uint32_t t)
{
    wa_gin_t in = {.real = real, .sim = sim, .ok = ok};

    return wa_gest_step(g, &in, t);
}

/* A finger from t0 for ms, stepped every 50 ms like the view timer. Returns the first moment the ask was on (or 0). */
static uint32_t finger(wa_gest_t *g, bool real, bool sim, uint32_t t0, uint32_t ms, uint32_t *last_want)
{
    uint32_t first = 0;

    for (uint32_t t = 0; t <= ms; t += 50) {
        bool want = gstep(g, real, sim, true, t0 + t);
        if (want && first == 0) {
            first = t0 + t;
        }
        if (want && last_want != NULL) {
            *last_want = t0 + t;
        }
    }
    return first;
}

static void test_gesture(void)
{
    wa_gest_t g;

    CHECK(WA_HOLD_MS == 600u);
    /* held: nothing before 0.6 s, the ask at 0.6 s, and it ends with the lift */
    wa_gest_init(&g);
    CHECK(!gstep(&g, true, false, true, 1000));
    CHECK(g.phase == WA_G_ARMING && wa_gest_owns_touch(&g));
    CHECK(!gstep(&g, true, false, true, 1599));
    CHECK(gstep(&g, true, false, true, 1600));
    CHECK(g.phase == WA_G_ASKING && gstep(&g, true, false, true, 5000));
    CHECK(!gstep(&g, false, false, true, 5020) && g.phase == WA_G_IDLE && !wa_gest_owns_touch(&g));
    CHECK(!wa_gest_test(&g)); /* a real finger */

    /* let go before 0.6 s: nothing ever happens (not once, whenever it was let go) */
    for (uint32_t up = 10; up < 600; up += 37) {
        wa_gest_init(&g);
        bool seen = false;
        for (uint32_t t = 0; t < up; t += 10) {
            seen = gstep(&g, true, false, true, 100 + t) || seen;
        }
        seen = gstep(&g, false, false, true, 100 + up) || seen;
        CHECK(!seen && g.phase == WA_G_IDLE);
    }

    /* an ask may only begin when home allows it (ok), and it never begins from a touch that started when it did not */
    wa_gest_init(&g);
    CHECK(!gstep(&g, true, false, false, 0) && g.phase == WA_G_IDLE);
    CHECK(!gstep(&g, true, false, false, 700) && g.phase == WA_G_IDLE);
    CHECK(!gstep(&g, true, false, true, 710) && g.phase == WA_G_ARMING); /* ok came later: the 0.6 s count from here */
    CHECK(!gstep(&g, true, false, true, 1300) && gstep(&g, true, false, true, 1310));
    /* home goes away while the finger is on (a screen opened): this touch is nobody's, whatever comes after */
    wa_gest_init(&g);
    CHECK(!gstep(&g, true, false, true, 0) && !gstep(&g, true, false, false, 300) && g.phase == WA_G_SPENT);
    CHECK(!gstep(&g, true, false, true, 900) && !gstep(&g, true, false, true, 5000) && g.phase == WA_G_SPENT);
    CHECK(!gstep(&g, false, false, true, 5100) && g.phase == WA_G_IDLE && wa_gest_owns_touch(&g) == false);
    CHECK(!gstep(&g, true, false, true, 5200) && gstep(&g, true, false, true, 5800)); /* the next touch is a fresh one */
    /* BOOT (or a capture) running: ok is false, so the core never starts a second recording on top of it */
    wa_gest_init(&g);
    bool ever = false;
    for (uint32_t t = 0; t <= 3000; t += 50) {
        ever = gstep(&g, true, false, false, t) || ever;
    }
    CHECK(!ever && g.phase == WA_G_IDLE);

    /* the ask ends at WA_ASK_MAX_MS even if the finger stays, and the same touch cannot ask again */
    wa_gest_init(&g);
    uint32_t last = 0;
    uint32_t first = finger(&g, true, false, 0, 40000, &last);
    CHECK(first == 600 && last < 600 + WA_ASK_MAX_MS && last >= 600 + WA_ASK_MAX_MS - 50);
    CHECK(g.phase == WA_G_SPENT && !gstep(&g, true, false, true, 41000));
    CHECK(WA_ASK_MAX_MS < (uint32_t)(WATCH_CLIP_MAX_SAMPLES * 1000ull / WATCH_CLIP_RATE)); /* before the 30 s split */

    /* TEST ASK: the same path, and it is marked as a test only while nothing real came into it */
    wa_gest_init(&g);
    first = finger(&g, false, true, 0, 1500, NULL);
    CHECK(first == 600 && wa_gest_test(&g) == true);
    CHECK(!gstep(&g, false, false, true, 1600) && g.phase == WA_G_IDLE && wa_gest_test(&g) == true); /* kept for its record */
    first = finger(&g, true, false, 10000, 1500, NULL); /* a REAL hold next: the test mark is gone */
    CHECK(first == 10600 && wa_gest_test(&g) == false);
    wa_gest_init(&g);
    gstep(&g, false, true, true, 0); /* injection, a real finger joins during the arming */
    gstep(&g, true, true, true, 300);
    gstep(&g, false, true, true, 400);
    CHECK(gstep(&g, false, true, true, 600) && wa_gest_test(&g) == false);
    wa_gest_init(&g);
    gstep(&g, false, true, true, 0); /* ... or after the ask began */
    CHECK(gstep(&g, false, true, true, 700) && wa_gest_test(&g) == true);
    gstep(&g, true, true, true, 1000);
    gstep(&g, false, true, true, 1050);
    CHECK(wa_gest_test(&g) == false); /* a real touch at any moment: the clip is kept */
    wa_gest_init(&g);
    gstep(&g, true, true, true, 0); /* both at once from the start: a real hold */
    CHECK(gstep(&g, true, true, true, 600) && wa_gest_test(&g) == false);
    CHECK(!gstep(&g, false, false, true, 700) && wa_gest_test(&g) == false);
    /* the injection ending ends the ask */
    wa_gest_init(&g);
    finger(&g, false, true, 0, 1000, NULL);
    CHECK(g.phase == WA_G_ASKING && !gstep(&g, false, false, true, 1050) && g.phase == WA_G_IDLE);

    /* uptime wraps: the 0.6 s count survives it */
    wa_gest_init(&g);
    CHECK(!gstep(&g, true, false, true, 0xFFFFFF00u) && !gstep(&g, true, false, true, 0xFFFFFF00u + 500));
    CHECK(gstep(&g, true, false, true, 0xFFFFFF00u + 600) && g.phase == WA_G_ASKING);

    /* BOOT is not touched by any of it: its capture rule is the 0.6.x one */
    CHECK(wn_capture_want(true, false, false) && !wn_capture_want(false, false, false));
    CHECK(wn_capture_want(false, true, false) && wn_capture_want(true, true, false));
    CHECK(!wn_hold_records(WN_SCR_HOME, false, false)); /* a screen touch as such still never records */
    CHECK(wn_hold_is_test(true, false) && !wn_hold_is_test(true, true) && !wn_hold_is_test(false, false));
}

/* ---- her setting and the gates ---- */

static void test_gates(void)
{
    CHECK(wa_voice_flag(true, false, false));
    CHECK(!wa_voice_flag(false, false, false) && !wa_voice_flag(true, true, false) && !wa_voice_flag(true, false, true));

    for (unsigned m = 0; m < 128; m++) {
        wa_gate_t g = {.voice_on = m & 1, .voice_clip = m & 2, .night = m & 4, .quiet = m & 8, .mic_open = m & 16,
                       .hold_on = m & 32, .test = m & 64};
        bool want = !g.mic_open && !g.hold_on && (g.test || (g.voice_on && g.voice_clip && !g.night && !g.quiet));

        CHECK(wa_play_ok(&g) == want);
    }
}

/* ---- the ask's id: the same as the Mac's _ask_id_from_path ---- */

static void test_ids(void)
{
    char id[WA_ID_MAX + 1];

    wa_ask_id(ASK_ID_BOOT1, ASK_ID_ID1, ASK_ID_CRC1, id);
    CHECK_STR(id, ASK_ID_WANT1);
    wa_ask_id(ASK_ID_BOOT2, ASK_ID_ID2, ASK_ID_CRC2, id);
    CHECK_STR(id, ASK_ID_WANT2);
    CHECK(strlen(id) == 16);
    wa_ask_id(ASK_ID_BOOT3, ASK_ID_ID3, ASK_ID_CRC3, id);
    CHECK_STR(id, ASK_ID_WANT3);
    wa_ask_id(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, id); /* the longest: cut at 16, still a legal id */
    CHECK(strlen(id) == 16);
    wa_msg_t m;
    char line[64];
    snprintf(line, sizeof(line), "WATCH1 ANS id=%s text=hi", id);
    CHECK(wa_parse(line, &m) == WA_L_ANS); /* the Mac's id pattern takes it */
}

/* ---- the lines ---- */

static void test_parse(void)
{
    wa_msg_t m;

    CHECK(wa_parse(ASK_LINE1, &m) == WA_L_AUD);
    CHECK_STR(m.id, ASK_VEC_ID);
    CHECK(m.n == 1 && m.of == 3 && m.crc == ASK_CRC1 && m.b64_len == strlen(m.b64) && m.b64_len == 44);
    CHECK(wa_parse(ASK_LINE3, &m) == WA_L_AUD && m.n == 3 && m.of == 3 && m.crc == ASK_CRC3);
    CHECK(wa_parse(ASK_LINE_END, &m) == WA_L_AUDEND);
    CHECK_STR(m.id, ASK_VEC_ID);
    CHECK(m.n == 3 && m.smp == ASK_ALL_SAMPLES && m.crc == ASK_ALL_CRC);

    CHECK(wa_parse(ASK_ANS_SHORT, &m) == WA_L_ANS);
    CHECK_STR(m.id, ASK_VEC_ID);
    CHECK_STR(m.text, "It is 3 pm. You have a call at four.");
    CHECK(wa_parse(ASK_ANS_UNI, &m) == WA_L_ANS);
    CHECK_STR(m.text, "Caf? at 5 ? bring the umbrella"); /* the Mac already made it ASCII */
    CHECK(wa_parse(ASK_ANS_PUNCT, &m) == WA_L_ANS);
    CHECK_STR(m.text, "Yes; no? a=b, c: d (e) 'f' 100% ok\\z");
    CHECK(strlen(ASK_ANS_LONG) <= 360 && strlen(ASK_ANS_LONG) > 330); /* the longest line the Mac sends */
    CHECK(wa_parse(ASK_ANS_LONG, &m) == WA_L_ANS && strlen(m.text) <= WA_TEXT_MAX && strlen(m.text) > 300);

    /* not ours */
    CHECK(wa_parse("WATCH1 TIME 1796400000 7", &m) == WA_L_NONE);
    CHECK(wa_parse("WATCH1 ANSWER id=5-3-deadbeef text=x", &m) == WA_L_NONE);
    CHECK(wa_parse("WATCH1 AUDIO id=5-3-deadbeef", &m) == WA_L_NONE);
    CHECK(wa_parse("WARDEN1 CLIPACK 7 1ed218e4", &m) == WA_L_NONE);
    CHECK(wa_parse("", &m) == WA_L_NONE && wa_parse(NULL, &m) == WA_L_NONE);

    /* malformed: ours, and never used */
    static const char *const bad[] = {
        "WATCH1 ANS",
        "WATCH1 ANS id=5-3-deadbeef",
        "WATCH1 ANS id=5-3-deadbeef text=",
        "WATCH1 ANS id=5-3-deadbeef text",
        "WATCH1 ANS id= text=hi",
        "WATCH1 ANS id=12345678901234567 text=hi",   /* 17 characters */
        "WATCH1 ANS id=5_3 text=hi",                 /* outside [A-Za-z0-9-] */
        "WATCH1 ANS id=5-3-deadbeef  text=hi",       /* two spaces */
        "WATCH1 ANS id=5-3-deadbeef text=caf\xc3\xa9",
        "WATCH1 ANS id=5-3-deadbeef text=tab\there",
        "WATCH1 ANS text=hi id=5-3-deadbeef",
        "WATCH1 AUD id=5-3-deadbeef n=0 of=3 crc=eef8e8ee AAAA",   /* n 0 */
        "WATCH1 AUD id=5-3-deadbeef n=1 of=0 crc=eef8e8ee AAAA",
        "WATCH1 AUD id=5-3-deadbeef n=4 of=3 crc=eef8e8ee AAAA",   /* n > of */
        "WATCH1 AUD id=5-3-deadbeef n=01 of=3 crc=eef8e8ee AAAA",  /* leading zero */
        "WATCH1 AUD id=5-3-deadbeef n=1 of=1001 crc=eef8e8ee AAAA",/* more records than any answer has */
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=EEF8E8EE AAAA",   /* upper case hex */
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8e AAAA",    /* 7 digits */
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8eeX AAAA",
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8ee",        /* no payload */
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8ee ",
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8ee AAA",    /* not a multiple of 4 */
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8ee AA!A",
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8ee AAAA AAAA",
        "WATCH1 AUD id=5-3-deadbeef n=1 of=3 crc=eef8e8ee AAAA ",
        "WATCH1 AUD id=5-3-deadbeef of=3 n=1 crc=eef8e8ee AAAA",   /* order */
        "WATCH1 AUDEND id=5-3-deadbeef n=3 smp=160",
        "WATCH1 AUDEND id=5-3-deadbeef n=3 smp=160 crc=da0f4de5 x",
        "WATCH1 AUDEND id=5-3-deadbeef n=0 smp=160 crc=da0f4de5",
        "WATCH1 AUDEND id=5-3-deadbeef n=3 smp=0 crc=da0f4de5",
        "WATCH1 AUDEND id=5-3-deadbeef n=1001 smp=160 crc=da0f4de5",
        "WATCH1 AUDEND id=5-3-deadbeef n=3 smp=1234567890 crc=da0f4de5", /* ten digits */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(wa_parse(bad[i], &m) == WA_L_BAD);
        CHECK(m.id[0] == '\0' && m.text[0] == '\0' && m.b64 == NULL); /* nothing half-read is left in it */
    }
    /* over-long: more text than the Mac's cap, a payload longer than a line holds */
    char big[WA_TEXT_MAX + 80];
    int n = snprintf(big, sizeof(big), "WATCH1 ANS id=a text=");
    memset(big + n, 'x', WA_TEXT_MAX + 1);
    big[n + WA_TEXT_MAX + 1] = '\0';
    CHECK(wa_parse(big, &m) == WA_L_BAD);
    big[n + WA_TEXT_MAX] = '\0';
    CHECK(wa_parse(big, &m) == WA_L_ANS && strlen(m.text) == WA_TEXT_MAX);
    char aud[600];
    n = snprintf(aud, sizeof(aud), "WATCH1 AUD id=a n=1 of=1 crc=00000000 ");
    memset(aud + n, 'A', WA_AUD_B64_MAX + 4);
    aud[n + WA_AUD_B64_MAX + 4] = '\0';
    CHECK(wa_parse(aud, &m) == WA_L_BAD);
    aud[n + WA_AUD_B64_MAX] = '\0';
    CHECK(wa_parse(aud, &m) == WA_L_AUD && m.b64_len == WA_AUD_B64_MAX);
    /* a payload that fits a 360 byte line (the Mac's own limit) fits ours */
    CHECK(360 - (int)strlen("WATCH1 AUD id=1234567890123456 n=999 of=999 crc=00000000 ") >= 4 * ((180 + 2) / 3));
}

/* ---- one record: base64, CRC, a fresh ADPCM state ---- */

static void test_records(void)
{
    uint8_t raw[WAU_REC_BYTES_MAX];
    int16_t pcm[2 * WAU_REC_BYTES_MAX];
    uint32_t samples;
    wa_msg_t m;
    static const struct {
        const char *line;
        const uint8_t *raw;
        size_t raw_len;
        const int16_t *pcm;
        uint32_t crc;
    } rec[3] = {
        {ASK_LINE1, ASK_RAW1, sizeof(ASK_RAW1), ASK_PCM1, ASK_CRC1},
        {ASK_LINE2, ASK_RAW2, sizeof(ASK_RAW2), ASK_PCM2, ASK_CRC2},
        {ASK_LINE3, ASK_RAW3, sizeof(ASK_RAW3), ASK_PCM3, ASK_CRC3},
    };

    /* the three golden records: the Mac's lines, its bytes, its decode */
    for (int k = 0; k < 3; k++) {
        char b64[400];

        CHECK(watch_crc32(0, rec[k].raw, rec[k].raw_len) == rec[k].crc);
        watch_b64(rec[k].raw, rec[k].raw_len, b64); /* our encoder writes what the Mac wrote */
        CHECK(wa_parse(rec[k].line, &m) == WA_L_AUD && strcmp(m.b64, b64) == 0);
        CHECK(wau_decode_record(m.b64, m.b64_len, m.crc, raw, pcm, &samples) == WAU_REC_OK);
        CHECK(samples == 2u * rec[k].raw_len && memcmp(raw, rec[k].raw, rec[k].raw_len) == 0);
        CHECK(memcmp(pcm, rec[k].pcm, samples * sizeof(int16_t)) == 0); /* sample for sample the Mac's decoder */
        /* and the plain decoder, alone */
        int16_t again[2 * WAU_REC_BYTES_MAX];
        CHECK(watch_adpcm_decode(rec[k].raw, rec[k].raw_len, again) == samples);
        CHECK(memcmp(again, rec[k].pcm, samples * sizeof(int16_t)) == 0);
    }
    CHECK(sizeof(ASK_RAW1) == 32 && sizeof(ASK_RAW2) == 32 && sizeof(ASK_RAW3) == 16);

    /* every record stands alone: the second decoded after the first is the second decoded by itself, and a decoder that
     * carried its state over would not be (the loud square starts far from where the first one stopped) */
    uint8_t both[64];
    int16_t joined[128];
    memcpy(both, ASK_RAW1, 32);
    memcpy(both + 32, ASK_RAW2, 32);
    watch_adpcm_decode(both, 64, joined);
    CHECK(memcmp(joined + 64, ASK_PCM2, 64 * sizeof(int16_t)) != 0);
    CHECK(wa_parse(ASK_LINE2, &m) == WA_L_AUD);
    CHECK(wau_decode_record(m.b64, m.b64_len, m.crc, raw, pcm, &samples) == WAU_REC_OK && memcmp(pcm, ASK_PCM2, 128) == 0);

    /* a wrong CRC: the length is known, the audio is not trusted */
    CHECK(wa_parse(ASK_LINE1, &m) == WA_L_AUD);
    CHECK(wau_decode_record(m.b64, m.b64_len, m.crc ^ 1u, raw, pcm, &samples) == WAU_REC_BAD_CRC && samples == 64);
    /* a flipped bit in the payload: the CRC says so */
    char flipped[100];
    snprintf(flipped, sizeof(flipped), "%s", m.b64);
    flipped[5] = flipped[5] == 'A' ? 'B' : 'A';
    CHECK(wau_decode_record(flipped, m.b64_len, m.crc, raw, pcm, &samples) == WAU_REC_BAD_CRC && samples == 64);
    /* not base64 at all: not even the length */
    CHECK(wau_decode_record("AA!A", 4, 0, raw, pcm, &samples) == WAU_REC_BAD_B64 && samples == 0);
    CHECK(wau_decode_record("", 0, 0, raw, pcm, &samples) == WAU_REC_BAD_B64 && samples == 0);
    CHECK(wau_decode_record("AAA", 3, 0, raw, pcm, &samples) == WAU_REC_BAD_B64);
    /* longer than any record: refused, never an overrun */
    char longb[4 * 100 + 1];
    memset(longb, 'A', sizeof(longb) - 1);
    longb[sizeof(longb) - 1] = '\0';
    CHECK(wau_decode_record(longb, 400, 0, raw, pcm, &samples) == WAU_REC_BAD_B64);

    /* the strict base64 (the Mac's validate=True) */
    uint8_t out[8];
    CHECK(watch_b64_decode("AAAA", 4, out, 8) == 3 && out[0] == 0 && out[1] == 0 && out[2] == 0);
    CHECK(watch_b64_decode("AA==", 4, out, 8) == 1);
    CHECK(watch_b64_decode("AAA=", 4, out, 8) == 2);
    CHECK(watch_b64_decode("Zm9v", 4, out, 8) == 3 && memcmp(out, "foo", 3) == 0);
    CHECK(watch_b64_decode("Zm8=", 4, out, 8) == 2 && memcmp(out, "fo", 2) == 0);
    CHECK(watch_b64_decode("Zg==", 4, out, 8) == 1 && out[0] == 'f');
    CHECK(watch_b64_decode("+/+/", 4, out, 8) == 3 && out[0] == 0xFB && out[1] == 0xFF && out[2] == 0xBF);
    CHECK(watch_b64_decode("A===", 4, out, 8) == -1);
    CHECK(watch_b64_decode("====", 4, out, 8) == -1);
    CHECK(watch_b64_decode("AA=A", 4, out, 8) == -1);
    CHECK(watch_b64_decode("AA==AAAA", 8, out, 8) == -1); /* padding in the middle */
    CHECK(watch_b64_decode("AAAA", 3, out, 8) == -1 && watch_b64_decode("AAAAA", 5, out, 8) == -1);
    CHECK(watch_b64_decode("AA A", 4, out, 8) == -1 && watch_b64_decode("AA-A", 4, out, 8) == -1);
    CHECK(watch_b64_decode("AAAAAAAA", 8, out, 5) == -1); /* does not fit */
    CHECK(watch_b64_decode(NULL, 0, out, 8) == -1 && watch_b64_decode("", 0, out, 8) == -1);
    /* round trip with the encoder, every length */
    for (size_t len = 1; len <= 7; len++) {
        uint8_t src[7] = {0xFF, 0x00, 0x7F, 0x80, 0x01, 0xFE, 0x55};
        char enc[16];
        size_t el = watch_b64(src, len, enc);

        CHECK(watch_b64_decode(enc, el, out, 8) == (int)len && memcmp(out, src, len) == 0);
    }
}

/* ---- the stream: holes are silence ---- */

static void test_stream(void)
{
    wau_stream_t s;
    wau_plan_t p;
    uint8_t raw[4] = {1, 2, 3, 4};

    wau_stream_init(&s);
    p = wau_stream_plan(&s, 1, 5, WAU_REC_OK, 360, raw, 4);
    CHECK(p.take && p.gap_silence == 0 && p.audio && p.count == 360 && s.of == 5 && s.next == 2);
    p = wau_stream_plan(&s, 2, 5, WAU_REC_OK, 360, raw, 4);
    CHECK(p.take && p.gap_silence == 0 && p.audio && s.next == 3);
    /* a repeat, and one that came too late: ignored */
    p = wau_stream_plan(&s, 2, 5, WAU_REC_OK, 360, raw, 4);
    CHECK(!p.take);
    p = wau_stream_plan(&s, 1, 5, WAU_REC_OK, 360, raw, 4);
    CHECK(!p.take && s.next == 3);
    /* record 3 never came: 4 arrives, and the hole is as much silence as a record is */
    p = wau_stream_plan(&s, 4, 5, WAU_REC_OK, 100, raw, 4);
    CHECK(p.take && p.gap_silence == 360 && p.audio && p.count == 100 && s.missing == 1 && s.next == 5);
    /* a record that fails its CRC: its length of silence, never its audio */
    p = wau_stream_plan(&s, 5, 5, WAU_REC_BAD_CRC, 360, raw, 0);
    CHECK(p.take && p.gap_silence == 0 && !p.audio && p.count == 360 && s.bad == 1);
    CHECK(s.samples == 360 + 360 + (360 + 100) + 360); /* two records, a hole and the record after it, a bad one */
    /* a different `of` mid-stream, a record past the end, number 0: ignored */
    CHECK(!wau_stream_plan(&s, 6, 5, WAU_REC_OK, 360, raw, 4).take);
    wau_stream_init(&s);
    wau_stream_plan(&s, 1, 5, WAU_REC_OK, 360, raw, 4);
    CHECK(!wau_stream_plan(&s, 2, 6, WAU_REC_OK, 360, raw, 4).take);
    CHECK(!wau_stream_plan(&s, 0, 5, WAU_REC_OK, 360, raw, 4).take);
    /* base64 that did not decode: as long as the last good one, silence */
    p = wau_stream_plan(&s, 2, 5, WAU_REC_BAD_B64, 0, raw, 0);
    CHECK(p.take && !p.audio && p.count == 360);
    /* a gap too large to be a stream: given up, every later line ignored */
    wau_stream_init(&s);
    p = wau_stream_plan(&s, 1 + WAU_MAX_GAP + 1, 100, WAU_REC_OK, 360, raw, 4);
    CHECK(!p.take && s.dead);
    CHECK(!wau_stream_plan(&s, 1, 100, WAU_REC_OK, 360, raw, 4).take);
    wau_stream_init(&s);
    p = wau_stream_plan(&s, 1 + WAU_MAX_GAP, 100, WAU_REC_OK, 360, raw, 4); /* exactly the most it forgives */
    CHECK(p.take && p.gap_silence == WAU_MAX_GAP * WAU_REC_SAMPLES_TYPICAL);
    /* never more audio than the Mac sends (20 s) */
    wau_stream_init(&s);
    uint32_t total = 0;
    uint32_t n = 1;
    while (n <= 1000) {
        p = wau_stream_plan(&s, n, 1000, WAU_REC_OK, 360, raw, 4);
        if (!p.take) {
            break;
        }
        total += p.count;
        n++;
    }
    CHECK(s.dead && total <= WAU_MAX_SAMPLES && total + 360 > WAU_MAX_SAMPLES);

    /* AUDEND: whole only when nothing was lost and everything adds up */
    wau_stream_init(&s);
    wau_stream_plan(&s, 1, 3, WAU_REC_OK, 64, ASK_RAW1, 32);
    wau_stream_plan(&s, 2, 3, WAU_REC_OK, 64, ASK_RAW2, 32);
    wau_stream_plan(&s, 3, 3, WAU_REC_OK, 32, ASK_RAW3, 16);
    CHECK(s.crc == ASK_ALL_CRC && wau_stream_complete(&s, 3, ASK_ALL_SAMPLES, ASK_ALL_CRC));
    CHECK(!wau_stream_complete(&s, 3, ASK_ALL_SAMPLES + 2, ASK_ALL_CRC));
    CHECK(!wau_stream_complete(&s, 3, ASK_ALL_SAMPLES, ASK_ALL_CRC ^ 1u));
    CHECK(!wau_stream_complete(&s, 4, ASK_ALL_SAMPLES, ASK_ALL_CRC));
    wau_stream_init(&s);
    wau_stream_plan(&s, 1, 3, WAU_REC_OK, 64, ASK_RAW1, 32);
    wau_stream_plan(&s, 3, 3, WAU_REC_OK, 32, ASK_RAW3, 16); /* 2 never came */
    CHECK(!wau_stream_complete(&s, 3, ASK_ALL_SAMPLES, ASK_ALL_CRC));
}

/* ---- the ring ---- */

static int16_t s_buf[WAU_RING_SAMPLES];

static void fill(int16_t *dst, size_t n, int start)
{
    for (size_t i = 0; i < n; i++) {
        dst[i] = (int16_t)(start + (int)i);
    }
}

static int s_delay_calls;
static uint32_t s_delay_total;
static wau_ring_t *s_delay_ring;
static size_t s_delay_drain_per_step; /* the consumer, simulated: each wait lets this many samples go */

static void sim_delay(uint32_t ms, void *ctx)
{
    (void)ctx;
    s_delay_calls++;
    s_delay_total += ms;
    if (s_delay_ring != NULL && s_delay_drain_per_step > 0) {
        int16_t sink[512];
        wau_ring_read(s_delay_ring, sink, s_delay_drain_per_step < 512 ? s_delay_drain_per_step : 512);
    }
}

static void test_ring_basic(void)
{
    wau_ring_t r;
    int16_t in[300];
    int16_t out[300];

    CHECK(WAU_RING_SAMPLES * sizeof(int16_t) == 16384 && (WAU_RING_SAMPLES & (WAU_RING_SAMPLES - 1)) == 0);
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    CHECK(wau_ring_avail(&r) == 0 && wau_ring_free(&r) == WAU_RING_SAMPLES);
    CHECK(wau_ring_read(&r, out, 10) == 0);
    fill(in, 300, 1);
    CHECK(wau_ring_write(&r, in, 300) == 300 && wau_ring_avail(&r) == 300);
    CHECK(wau_ring_read(&r, out, 100) == 100 && out[0] == 1 && out[99] == 100 && wau_ring_avail(&r) == 200);
    CHECK(wau_ring_read(&r, out, 300) == 200 && out[0] == 101 && out[199] == 300 && wau_ring_avail(&r) == 0);

    /* fill it exactly, then one more sample does not go in */
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    size_t total = 0;
    int16_t v = 0;
    while (total < WAU_RING_SAMPLES) {
        size_t n = WAU_RING_SAMPLES - total < 300 ? WAU_RING_SAMPLES - total : 300;
        fill(in, n, v);
        CHECK(wau_ring_write(&r, in, n) == n);
        total += n;
        v = (int16_t)(v + (int)n);
    }
    CHECK(wau_ring_avail(&r) == WAU_RING_SAMPLES && wau_ring_free(&r) == 0);
    CHECK(wau_ring_write(&r, in, 1) == 0);
    CHECK(wau_ring_write(&r, in, 0) == 0);

    /* wrap: read a piece, write a piece, and the order is still the order */
    CHECK(wau_ring_read(&r, out, 100) == 100 && out[0] == 0 && out[99] == 99);
    fill(in, 100, 20000);
    CHECK(wau_ring_write(&r, in, 150) == 100 && wau_ring_avail(&r) == WAU_RING_SAMPLES);
    int16_t *all = malloc(sizeof(int16_t) * WAU_RING_SAMPLES);
    CHECK(wau_ring_read(&r, all, WAU_RING_SAMPLES) == WAU_RING_SAMPLES);
    CHECK(all[0] == 100 && all[WAU_RING_SAMPLES - 101] == 8191 && all[WAU_RING_SAMPLES - 100] == 20000 &&
          all[WAU_RING_SAMPLES - 1] == 20099);
    free(all);

    /* an exact wrap check on a small run of numbers */
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    for (int round = 0; round < 40; round++) { /* many times round the ring */
        fill(in, 300, round * 300);
        CHECK(wau_ring_write(&r, in, 300) == 300);
        CHECK(wau_ring_read(&r, out, 300) == 300);
        CHECK(memcmp(in, out, sizeof(in)) == 0);
    }
    CHECK(atomic_load(&r.head) == 12000u && atomic_load(&r.tail) == 12000u);

    /* the counters wrap at 2^32 without a seam */
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    atomic_store(&r.head, 0xFFFFFFF0u);
    atomic_store(&r.tail, 0xFFFFFFF0u);
    fill(in, 40, 7);
    CHECK(wau_ring_write(&r, in, 40) == 40 && wau_ring_avail(&r) == 40);
    CHECK(wau_ring_read(&r, out, 40) == 40 && memcmp(in, out, 40 * sizeof(int16_t)) == 0 && atomic_load(&r.head) == 24u);

    /* drop the oldest */
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    fill(in, 300, 1);
    wau_ring_write(&r, in, 300);
    CHECK(wau_ring_drop(&r, 100) == 100 && atomic_load(&r.dropped) == 100 && wau_ring_avail(&r) == 200);
    CHECK(wau_ring_read(&r, out, 10) == 10 && out[0] == 101);
    CHECK(wau_ring_drop(&r, 5000) == 190 && wau_ring_avail(&r) == 0 && atomic_load(&r.dropped) == 290);
    CHECK(wau_ring_drop(&r, 5) == 0);
    /* clear forgets it all */
    wau_ring_write(&r, in, 300);
    wau_ring_clear(&r);
    CHECK(wau_ring_avail(&r) == 0 && wau_ring_read(&r, out, 10) == 0);
}

static void test_ring_put(void)
{
    wau_ring_t r;
    int16_t in[400];
    int16_t out[WAU_RING_SAMPLES];

    /* room: it goes in at once, no wait at all */
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    s_delay_calls = 0;
    s_delay_total = 0;
    s_delay_ring = NULL;
    fill(in, 360, 1);
    CHECK(wau_ring_put(&r, in, 360, sim_delay, NULL) == 0 && s_delay_calls == 0 && wau_ring_avail(&r) == 360);

    /* full and nobody listening: it waits 10 ms steps, 50 ms in all, then drops the oldest to make room, and counts */
    while (wau_ring_free(&r) > 0) {
        wau_ring_write(&r, in, wau_ring_free(&r) < 360 ? wau_ring_free(&r) : 360);
    }
    CHECK(wau_ring_avail(&r) == WAU_RING_SAMPLES);
    fill(in, 360, 30000);
    s_delay_calls = 0;
    s_delay_total = 0;
    CHECK(wau_ring_put(&r, in, 360, sim_delay, NULL) == 360);
    CHECK(s_delay_calls == 5 && s_delay_total == 50 && s_delay_total == WAU_WAIT_MAX_MS);
    CHECK(atomic_load(&r.dropped) == 360 && wau_ring_avail(&r) == WAU_RING_SAMPLES);
    /* the newest 360 are the new record, the oldest went */
    size_t got = wau_ring_read(&r, out, WAU_RING_SAMPLES);
    CHECK(got == WAU_RING_SAMPLES && out[WAU_RING_SAMPLES - 360] == 30000 && out[WAU_RING_SAMPLES - 1] == 30359);
    CHECK(out[0] != 30000);

    /* a consumer that frees room while it waits: nothing is dropped, and it waited only as long as it had to */
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    while (wau_ring_free(&r) > 0) {
        fill(in, 1, 1);
        wau_ring_write(&r, in, 1);
    }
    s_delay_ring = &r;
    s_delay_drain_per_step = 128 * 1; /* ~11.6 ms of audio per 10 ms: a player on time */
    s_delay_calls = 0;
    s_delay_total = 0;
    CHECK(wau_ring_put(&r, in, 360, sim_delay, NULL) == 0);
    CHECK(s_delay_calls == 3 && atomic_load(&r.dropped) == 0); /* 360 samples need three steps of 128 */
    /* a slow consumer: it waits the 50 ms, then drops only what it still lacks room for */
    wau_ring_init(&r, s_buf, WAU_RING_SAMPLES);
    while (wau_ring_free(&r) > 0) {
        wau_ring_write(&r, in, 1);
    }
    s_delay_drain_per_step = 40;
    s_delay_calls = 0;
    CHECK(wau_ring_put(&r, in, 360, sim_delay, NULL) == 360 - 5 * 40);
    CHECK(s_delay_calls == 5 && atomic_load(&r.dropped) == 160);
    s_delay_ring = NULL;
    s_delay_drain_per_step = 0;
}

/* a real producer and a real consumer on two threads, the producer dropping the oldest when the ring is full: the
 * consumer sees a strictly increasing run of numbers (the dropped ones are missing; none is garbled or repeated), and
 * read + dropped = written. 30000 samples a round keeps the counter inside an int16, so "increasing" is exact. */
#define RACE_SAMPLES 30000u
#define RACE_ROUNDS 300

static wau_ring_t s_race_ring;
static atomic_bool s_race_done;
static atomic_uint s_race_bad;
static atomic_uint s_race_read;

static void race_delay(uint32_t ms, void *ctx)
{
    (void)ms;
    (void)ctx;
    sched_yield(); /* no sleeping: the drop path is what is being raced */
}

static void *race_producer(void *arg)
{
    int16_t rec[240];
    int next = 1;

    (void)arg;
    for (unsigned round = 0; round < RACE_SAMPLES / 240; round++) {
        for (size_t i = 0; i < 240; i++) {
            rec[i] = (int16_t)next++;
        }
        wau_ring_put(&s_race_ring, rec, 240, race_delay, NULL);
    }
    atomic_store(&s_race_done, true);
    return NULL;
}

static void *race_consumer(void *arg)
{
    int16_t chunk[128];
    int last = 0;

    (void)arg;
    for (;;) {
        bool done = atomic_load(&s_race_done);
        size_t n = wau_ring_read(&s_race_ring, chunk, 32);

        for (volatile int spin = 0; spin < 600; spin++) { /* a player that is slower than the line: the ring fills */
        }

        for (size_t i = 0; i < n; i++) {
            if (chunk[i] <= last) {
                atomic_fetch_add(&s_race_bad, 1);
            }
            last = chunk[i];
        }
        atomic_fetch_add(&s_race_read, (unsigned)n);
        if (done && n == 0 && wau_ring_avail(&s_race_ring) == 0) {
            return NULL;
        }
        if (n == 0) {
            sched_yield();
        }
    }
}

static void test_ring_threads(void)
{
    unsigned bad = 0;
    unsigned accounted = 0;
    unsigned dropped_any = 0;

    for (int round = 0; round < RACE_ROUNDS; round++) {
        pthread_t p, c;

        wau_ring_init(&s_race_ring, s_buf, WAU_RING_SAMPLES);
        atomic_store(&s_race_done, false);
        atomic_store(&s_race_bad, 0);
        atomic_store(&s_race_read, 0);
        pthread_create(&c, NULL, race_consumer, NULL);
        pthread_create(&p, NULL, race_producer, NULL);
        pthread_join(p, NULL);
        pthread_join(c, NULL);
        bad += atomic_load(&s_race_bad);
        accounted += atomic_load(&s_race_read) + atomic_load(&s_race_ring.dropped) == RACE_SAMPLES ? 1u : 0u;
        dropped_any += atomic_load(&s_race_ring.dropped) > 0 ? 1u : 0u;
    }
    CHECK(bad == 0);
    CHECK(accounted == RACE_ROUNDS);
    CHECK(dropped_any > RACE_ROUNDS / 2); /* the drop-oldest path really was raced against the reader */
    printf("  (ring race: %u of %d rounds had to drop)\n", dropped_any, RACE_ROUNDS);
}

/* ---- the player ---- */

static void test_player(void)
{
    wap_t p;
    size_t take, pad;

    CHECK(WAU_START_SAMPLES == 4410 && WAU_UNDERRUN_MAX == 22050 && WAU_CHUNK == 128);
    /* not started: waits for 0.4 s buffered */
    wap_init(&p);
    CHECK(wap_step(&p, 0, false, &take, &pad) == WAP_WAIT && take == 0 && pad == 0);
    CHECK(wap_step(&p, WAU_START_SAMPLES - 1, false, &take, &pad) == WAP_WAIT && !p.started);
    CHECK(wap_step(&p, WAU_START_SAMPLES, false, &take, &pad) == WAP_PLAY && take == 128 && pad == 0 && p.started);
    /* AUDEND before 0.4 s: it starts with what there is, and plays it out */
    wap_init(&p);
    CHECK(wap_step(&p, 300, true, &take, &pad) == WAP_PLAY && take == 128 && pad == 0);
    CHECK(wap_step(&p, 172, true, &take, &pad) == WAP_PLAY && take == 128);
    CHECK(wap_step(&p, 44, true, &take, &pad) == WAP_PLAY && take == 44 && pad == 84); /* the short last chunk */
    CHECK(wap_step(&p, 0, true, &take, &pad) == WAP_FINISH);
    /* AUDEND with nothing: nothing to play, and no speaker opened for it */
    wap_init(&p);
    CHECK(wap_step(&p, 0, true, &take, &pad) == WAP_FINISH && !p.started);
    /* playing: full chunks, no underrun counted */
    wap_init(&p);
    wap_step(&p, 5000, false, &take, &pad);
    for (int i = 0; i < 20; i++) {
        CHECK(wap_step(&p, 500, false, &take, &pad) == WAP_PLAY && take == 128 && pad == 0);
    }
    CHECK(p.underrun == 0);
    /* underrun: silence keeps the time, counted, and the budget is 2 s in all (not in a row) */
    unsigned silent = 0;
    unsigned steps = 0;
    wap_act_t act;
    while ((act = wap_step(&p, 0, false, &take, &pad)) == WAP_PLAY) {
        CHECK(take == 0 && pad == 128);
        silent += (unsigned)pad;
        steps++;
        if (steps % 7 == 0) {
            wap_step(&p, 4000, false, &take, &pad); /* audio comes back in between: the budget is NOT refilled */
        }
        CHECK(steps < 1000);
    }
    CHECK(act == WAP_ABORT && silent == steps * WAU_CHUNK && p.underrun >= WAU_UNDERRUN_MAX && p.underrun < WAU_UNDERRUN_MAX + WAU_CHUNK);
    /* a partly late chunk: the audio there is, then silence for the rest */
    wap_init(&p);
    wap_step(&p, 5000, false, &take, &pad);
    CHECK(wap_step(&p, 100, false, &take, &pad) == WAP_PLAY && take == 100 && pad == 28 && p.underrun == 28);
    /* just under the budget still plays; the step that reaches it stops */
    wap_init(&p);
    wap_step(&p, 5000, false, &take, &pad);
    p.underrun = WAU_UNDERRUN_MAX - WAU_CHUNK - 1;
    CHECK(wap_step(&p, 0, false, &take, &pad) == WAP_PLAY);
    CHECK(wap_step(&p, 0, false, &take, &pad) == WAP_ABORT);
}

/* ---- round 2: the microphone and the speaker never open together ---- */

static void test_mic_speaker(void)
{
    /* the speaker may open only with no hold wanted, no mic open and no mic opening */
    for (unsigned m = 0; m < 8; m++) {
        CHECK(wau_spk_may_open(m & 1, m & 2, m & 4) == (m == 0));
    }
    /* the mic waits for a busy speaker in 10 ms steps and gives up at 300 ms: it is then NOT opened */
    CHECK(WAU_MIC_WAIT_MAX_MS == 300u && WAU_MIC_WAIT_STEP_MS == 10u);
    CHECK(wau_mic_gate(false, 0) == WAU_MIC_GO && wau_mic_gate(false, 290) == WAU_MIC_GO);
    CHECK(wau_mic_gate(true, 0) == WAU_MIC_WAIT && wau_mic_gate(true, 290) == WAU_MIC_WAIT);
    CHECK(wau_mic_gate(true, 300) == WAU_MIC_GIVE_UP && wau_mic_gate(true, 5000) == WAU_MIC_GIVE_UP);
    unsigned steps = 0;
    for (uint32_t waited = 0; wau_mic_gate(true, waited) == WAU_MIC_WAIT; waited += WAU_MIC_WAIT_STEP_MS) {
        steps++;
    }
    CHECK(steps == 30);

    /* every interleaving of the two threads' steps (seq_cst: one total order that keeps each thread's own order):
     *   speaker: S1 busy = 1;           S2 reads want, mic_open, mic_opening  -> goes on only if all clear
     *   mic:     M1 opening = 1;        M2 reads busy                         -> goes on only if clear
     * Both going on must be impossible. The speaker may already be busy before the mic starts (a tone / the answer
     * playing) or the mic may be open or wanted before the speaker starts: those are the other starting states. */
    static const int orders[6][4] = { /* which thread each of the 4 slots belongs to: 0 = speaker, 1 = mic */
        {0, 0, 1, 1}, {0, 1, 0, 1}, {0, 1, 1, 0}, {1, 0, 0, 1}, {1, 0, 1, 0}, {1, 1, 0, 0},
    };
    unsigned both_backed_off = 0;
    for (int o = 0; o < 6; o++) {
        for (unsigned start = 0; start < 8; start++) {
            bool busy = start & 1;      /* the speaker already had it (so S1 is a refused exchange there) */
            bool want = start & 2;      /* a hold is wanted */
            bool mic_is_open = start & 4;
            bool opening = false;
            int s_step = 0, m_step = 0;
            bool spk_go = false, mic_go = false, spk_took = false;
            for (int k = 0; k < 4; k++) {
                if (orders[o][k] == 0) {
                    if (s_step++ == 0) {
                        spk_took = !busy; /* exchange: only the one that found it free owns it */
                        busy = true;
                    } else {
                        spk_go = spk_took && wau_spk_may_open(want, mic_is_open, opening);
                    }
                } else {
                    if (m_step++ == 0) {
                        opening = true;
                    } else {
                        mic_go = wau_mic_gate(busy, 0) == WAU_MIC_GO;
                    }
                }
            }
            CHECK(!(spk_go && mic_go)); /* never both */
            if (!spk_go && !mic_go) {
                both_backed_off++; /* both refused: the mic looks again 10 ms later, the speaker has let go by then */
            }
        }
    }
    CHECK(both_backed_off > 0);
    /* and the retry resolves it: once the speaker owner has let go (busy = false) the mic's next look goes on */
    CHECK(wau_mic_gate(false, WAU_MIC_WAIT_STEP_MS) == WAU_MIC_GO);
}

/* ---- the answer on screen ---- */

static unsigned count_lines(const char *s)
{
    unsigned n = 1;

    for (; *s != '\0'; s++) {
        n += *s == '\n';
    }
    return n;
}

static bool lines_within(const char *s, unsigned cols)
{
    unsigned len = 0;

    for (; *s != '\0'; s++) {
        if (*s == '\n') {
            len = 0;
        } else if (++len > cols) {
            return false;
        }
    }
    return true;
}

static void test_wrap(void)
{
    char out[WA_TEXT_MAX + 40];

    CHECK(wa_wrap("It is 3 pm.", 28, 15, out, sizeof(out)) == 1);
    CHECK_STR(out, "It is 3 pm.");
    CHECK(wa_wrap("", 28, 15, out, sizeof(out)) == 0 && out[0] == '\0');
    CHECK(wa_wrap("   ", 28, 15, out, sizeof(out)) == 0 && out[0] == '\0');
    CHECK(wa_wrap(NULL, 28, 15, out, sizeof(out)) == 0 && out[0] == '\0');
    CHECK(wa_wrap("hello", 28, 0, out, sizeof(out)) == 0);
    CHECK(wa_wrap("hello", 2, 5, out, sizeof(out)) == 0); /* a line too short to be one */
    CHECK(wa_wrap("hello", 28, 5, out, 0) == 0);

    /* words are not split, spaces collapse, a line holds up to `cols` characters */
    CHECK(wa_wrap("the quick brown fox jumps over", 10, 10, out, sizeof(out)) == 3);
    CHECK_STR(out, "the quick\nbrown fox\njumps over");
    CHECK(count_lines(out) == 3);
    CHECK(wa_wrap("aaaa  bbbb   cccc", 9, 10, out, sizeof(out)) == 2);
    CHECK_STR(out, "aaaa bbbb\ncccc");
    CHECK(wa_wrap("  leading and trailing  ", 28, 5, out, sizeof(out)) == 1);
    CHECK_STR(out, "leading and trailing");
    /* exactly cols fits; one more does not */
    CHECK(wa_wrap("abcd efgh", 9, 5, out, sizeof(out)) == 1 && strcmp(out, "abcd efgh") == 0);
    CHECK(wa_wrap("abcd efghi", 9, 5, out, sizeof(out)) == 2 && strcmp(out, "abcd\nefghi") == 0);
    /* a word longer than a line is cut at the line's end, and the rest goes on */
    CHECK(wa_wrap("abcdefghijklmnopqrst", 8, 5, out, sizeof(out)) == 3);
    CHECK_STR(out, "abcdefgh\nijklmnop\nqrst");
    CHECK(wa_wrap("ab abcdefghijklmnopqrst cd", 8, 6, out, sizeof(out)) == 4);
    CHECK_STR(out, "ab\nabcdefgh\nijklmnop\nqrst cd");

    /* too many lines: the text ends in "...", inside the line, and never goes past max_lines */
    CHECK(wa_wrap("one two three four five six seven eight nine ten", 10, 3, out, sizeof(out)) == 3);
    CHECK(count_lines(out) == 3 && strlen(out) >= 3 && strcmp(out + strlen(out) - 3, "...") == 0 && lines_within(out, 10));
    CHECK_STR(out, "one two\nthree four\nfive si...");
    CHECK(wa_wrap("alpha beta gamma", 12, 1, out, sizeof(out)) == 1);
    CHECK_STR(out, "alpha bet...");
    CHECK(strlen(out) <= 12);
    CHECK(wa_wrap("abcdefghijkl abcdefghijkl", 12, 1, out, sizeof(out)) == 1 && strcmp(out, "abcdefghi...") == 0);

    /* property: any text, any size: the lines fit, there are never more than max_lines, and the whole of a text that
     * fits comes back (as its words) */
    unsigned seed = 12345;
    for (int round = 0; round < 3000; round++) {
        char text[WA_TEXT_MAX + 1];
        size_t len = 1 + (seed = seed * 1103515245u + 12345u) % WA_TEXT_MAX;

        for (size_t i = 0; i < len; i++) {
            seed = seed * 1103515245u + 12345u;
            unsigned r = (seed >> 16) % 100;
            text[i] = r < 17 ? ' ' : (char)('a' + (seed >> 8) % 26);
        }
        text[len] = '\0';
        unsigned cols = 8 + (seed >> 5) % 30;
        unsigned rows = 1 + (seed >> 11) % 16;
        char big[WA_TEXT_MAX + 32];
        unsigned lines = wa_wrap(text, cols, rows, big, sizeof(big));
        bool cut = strlen(big) >= 3 && strcmp(big + strlen(big) - 3, "...") == 0 && strstr(text, "...") == NULL;

        char tight[WA_TEXT_MAX + 32];
        size_t tight_cap = strlen(text) + rows + 4; /* what the header promises is enough */
        unsigned tight_lines = wa_wrap(text, cols, rows, tight, tight_cap);

        CHECK(tight_lines == lines && strcmp(tight, big) == 0 && strlen(tight) < tight_cap);
        CHECK(lines <= rows && lines_within(big, cols));
        CHECK(lines == 0 || count_lines(big) == lines);
        CHECK(strlen(big) <= strlen(text) + rows + 4);
        if (!cut) { /* everything is there, in order */
            char a[WA_TEXT_MAX + 1], b[WA_TEXT_MAX + 1];
            size_t ai = 0, bi = 0;
            for (const char *s = text; *s; s++) {
                if (*s != ' ' ) a[ai++] = *s;
            }
            for (const char *s = big; *s; s++) {
                if (*s != ' ' && *s != '\n') b[bi++] = *s;
            }
            a[ai] = b[bi] = '\0';
            CHECK(strcmp(a, b) == 0);
        }
    }
    /* the longest answer, as the card shows it (portrait: 28 columns, 15 rows) */
    wa_msg_t m;
    wa_parse(ASK_ANS_LONG, &m);
    unsigned lines = wa_wrap(m.text, 28, 15, out, sizeof(out));
    CHECK(lines >= 11 && lines <= 15 && lines_within(out, 28));
    for (char *c = out; *c != '\0'; c++) { /* nothing lost: the lines joined are the text (its own "..." is the Mac's cut) */
        *c = *c == '\n' ? ' ' : *c;
    }
    CHECK_STR(out, m.text);
}

/* ---- the session ---- */

#define T0 100000u

static void test_session(void)
{
    wa_sess_t s;

    /* the whole way: hold, release, the clip settles, the Mac gets it, its answer comes, the card, its voice */
    wa_sess_init(&s);
    CHECK(s.phase == WA_IDLE && wa_sess_view(&s) == WA_V_NONE);
    wa_sess_hold_start(&s, T0, false);
    CHECK(s.phase == WA_HOLDING && !s.released && wa_sess_view(&s) == WA_V_NONE);
    CHECK_STR(wa_phase_word(s.phase), "holding");
    CHECK(wa_sess_settle(&s, T0 + 10, false, false, "", false) == WA_SETTLE_WAIT); /* not released yet: nothing decided */
    wa_sess_hold_end(&s, T0 + 3000);
    CHECK(s.released && s.phase == WA_HOLDING);
    CHECK(wa_sess_settle(&s, T0 + 3040, true, false, "", false) == WA_SETTLE_WAIT); /* the writer is still at it */
    CHECK(wa_sess_settle(&s, T0 + 3100, false, true, ASK_VEC_ID, true) == WA_SETTLE_THINK);
    CHECK(s.phase == WA_THINKING && s.voice && strcmp(s.id, ASK_VEC_ID) == 0 && wa_sess_view(&s) == WA_V_THINK);
    CHECK_STR(wa_phase_word(s.phase), "thinking");
    /* before the Mac has it, nothing is accepted that was not asked for */
    CHECK(!wa_sess_ans(&s, T0 + 3200, "9-9-00000000"));
    CHECK(!wa_sess_ans(&s, T0 + 3200, ""));
    CHECK(!wa_sess_ans(&s, T0 + 3200, NULL));
    CHECK(!wa_sess_aud_open(&s, T0 + 3200, ASK_VEC_ID)); /* no answer yet: no voice */
    CHECK(wa_sess_keep_open_ms(&s, T0 + 3200) == 0);     /* the session may end as usual until the clip is there */
    wa_sess_acked(&s, "9-9-00000000");
    CHECK(!s.acked);
    wa_sess_acked(&s, ASK_VEC_ID);
    CHECK(s.acked && !s.window);
    wa_sess_sync_end(&s, T0 + 5000);
    CHECK(s.window && wa_sess_keep_open_ms(&s, T0 + 5000) == WA_ANS_WAIT_MS + 1000);
    CHECK(wa_sess_keep_open_ms(&s, T0 + 5000 + 10000) == WA_ANS_WAIT_MS - 10000 + 1000);
    CHECK(wa_sess_keep_open_ms(&s, T0 + 5000 + WA_ANS_WAIT_MS) == 0);
    /* the answer: the card shows, the audio's window opens */
    CHECK(wa_sess_ans(&s, T0 + 12000, ASK_VEC_ID));
    CHECK(s.phase == WA_ANSWER && wa_sess_view(&s) == WA_V_ANSWER && !s.window);
    CHECK_STR(wa_phase_word(s.phase), "answer");
    CHECK(wa_sess_aud_open(&s, T0 + 12100, ASK_VEC_ID) && !wa_sess_aud_open(&s, T0 + 12100, "9-9-00000000"));
    /* before any record: only WA_AUD_FIRST_MS is waited for (a text-only answer lets go of the cable) */
    CHECK(wa_sess_keep_open_ms(&s, T0 + 12100) == WA_AUD_FIRST_MS - 100 + 1000);
    CHECK(wa_sess_aud_expected(&s, T0 + 12000 + WA_AUD_FIRST_MS - 1) && !wa_sess_aud_expected(&s, T0 + 12000 + WA_AUD_FIRST_MS));
    CHECK(!wa_sess_aud_open(&s, T0 + 12000 + WA_AUD_FIRST_MS, ASK_VEC_ID) && wa_sess_keep_open_ms(&s, T0 + 12000 + WA_AUD_FIRST_MS) == 0);
    wa_sess_aud_note(&s); /* the first record came: now the long window */
    CHECK(wa_sess_aud_open(&s, T0 + 12000 + WA_AUD_WAIT_MS, ASK_VEC_ID));
    CHECK(!wa_sess_aud_open(&s, T0 + 12000 + WA_AUD_WAIT_MS + 2, ASK_VEC_ID));
    CHECK(wa_sess_aud_expected(&s, T0 + 12000 + WA_AUD_FIRST_MS + 5000));
    CHECK(wa_sess_keep_open_ms(&s, T0 + 12100) == WA_AUD_WAIT_MS - 100 + 1000);
    CHECK(!wa_sess_ans(&s, T0 + 12200, ASK_VEC_ID)); /* a second ANS for it: no */
    wa_sess_play(&s, T0 + 12300, true);
    CHECK(s.phase == WA_PLAYING && wa_sess_view(&s) == WA_V_ANSWER);
    CHECK_STR(wa_phase_word(s.phase), "playing");
    wa_sess_tick(&s, T0 + 12000 + WA_CARD_MS + 5000, false); /* the card's time is up, but it is still speaking */
    CHECK(s.phase == WA_PLAYING);
    wa_sess_play(&s, T0 + 12000 + WA_CARD_MS + 6000, false);
    CHECK(s.phase == WA_ANSWER);
    wa_sess_tick(&s, T0 + 12000 + WA_CARD_MS + 6001, false);
    CHECK(s.phase == WA_IDLE && wa_sess_view(&s) == WA_V_NONE && s.id[0] == '\0' && !wa_sess_aud_open(&s, T0 + 50000, ASK_VEC_ID));

    /* the card goes after its 30 s, or at a tap */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, false);
    wa_sess_acked(&s, ASK_VEC_ID);
    wa_sess_sync_end(&s, T0 + 2000);
    CHECK(wa_sess_ans(&s, T0 + 3000, ASK_VEC_ID));
    CHECK(!wa_sess_aud_open(&s, T0 + 3100, ASK_VEC_ID)); /* the clip said voice=0: the Mac sends none, and none is taken */
    CHECK(!wa_sess_aud_expected(&s, T0 + 3100) && wa_sess_keep_open_ms(&s, T0 + 3100) == 0);
    wa_sess_tick(&s, T0 + 3000 + WA_CARD_MS - 1, false);
    CHECK(s.phase == WA_ANSWER);
    wa_sess_tick(&s, T0 + 3000 + WA_CARD_MS, false);
    CHECK(s.phase == WA_IDLE);
    wa_sess_hold_start(&s, T0 + 100000, false);
    wa_sess_hold_end(&s, T0 + 101000);
    wa_sess_settle(&s, T0 + 101100, false, true, ASK_VEC_ID, false);
    wa_sess_acked(&s, ASK_VEC_ID);
    wa_sess_sync_end(&s, T0 + 102000);
    wa_sess_ans(&s, T0 + 103000, ASK_VEC_ID);
    wa_sess_dismiss(&s, T0 + 104000);
    CHECK(s.phase == WA_IDLE && wa_sess_view(&s) == WA_V_NONE);

    /* no answer within the window: "No answer" for 5 s, then nothing */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, true);
    wa_sess_acked(&s, ASK_VEC_ID);
    wa_sess_sync_end(&s, T0 + 3000);
    wa_sess_tick(&s, T0 + 3000 + WA_ANS_WAIT_MS - 1, true);
    CHECK(s.phase == WA_THINKING);
    wa_sess_tick(&s, T0 + 3000 + WA_ANS_WAIT_MS, true);
    CHECK(s.phase == WA_IDLE && wa_sess_view(&s) == WA_V_NOANS && s.id[0] == '\0');
    CHECK(!wa_sess_ans(&s, T0 + 3000 + WA_ANS_WAIT_MS + 1, ASK_VEC_ID)); /* too late: it is refused */
    wa_sess_tick(&s, T0 + 3000 + WA_ANS_WAIT_MS + WA_NOANS_MS - 1, false);
    CHECK(wa_sess_view(&s) == WA_V_NOANS);
    wa_sess_tick(&s, T0 + 3000 + WA_ANS_WAIT_MS + WA_NOANS_MS, false);
    CHECK(wa_sess_view(&s) == WA_V_NONE);
    /* a tap on "No answer" takes it away */
    wa_sess_hold_start(&s, T0 + 200000, false);
    wa_sess_hold_end(&s, T0 + 201000);
    wa_sess_settle(&s, T0 + 201100, false, true, ASK_VEC_ID, true);
    wa_sess_tick(&s, T0 + 201100 + WA_NOSYNC_MS, false);
    CHECK(wa_sess_view(&s) == WA_V_NOANS);
    wa_sess_dismiss(&s, T0 + 241200);
    CHECK(wa_sess_view(&s) == WA_V_NONE);

    /* it never got to the Mac: no sync at all within WA_NOSYNC_MS gives up; a sync that is on keeps waiting, to a hard end */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, true);
    wa_sess_tick(&s, T0 + 1100 + WA_NOSYNC_MS - 1, false);
    CHECK(s.phase == WA_THINKING);
    wa_sess_tick(&s, T0 + 1100 + WA_NOSYNC_MS + 1000, true);
    CHECK(s.phase == WA_THINKING); /* a Wi-Fi session or a sync is on: wait */
    wa_sess_tick(&s, T0 + 1100 + WA_NOSYNC_MS + 2000, false);
    CHECK(s.phase == WA_IDLE && wa_sess_view(&s) == WA_V_NOANS);
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, true);
    wa_sess_tick(&s, T0 + 1100 + WA_THINK_MAX_MS - 1, true);
    CHECK(s.phase == WA_THINKING);
    wa_sess_tick(&s, T0 + 1100 + WA_THINK_MAX_MS, true);
    CHECK(s.phase == WA_IDLE);
    CHECK(wa_sess_keep_open_ms(&s, T0) == 0); /* nothing is waited for any more */

    /* a hold that makes no ask clip: too short, a test, the mic's failure -> back to idle, nothing waited for */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 500);
    CHECK(wa_sess_settle(&s, T0 + 540, false, false, "", false) == WA_SETTLE_NONE && s.phase == WA_IDLE);
    wa_sess_hold_start(&s, T0 + 1000, true); /* TEST ASK: its clip is discarded; even a clip flagged saved is not awaited */
    wa_sess_hold_end(&s, T0 + 2000);
    CHECK(wa_sess_settle(&s, T0 + 2040, false, true, ASK_VEC_ID, true) == WA_SETTLE_NONE && s.phase == WA_IDLE);
    CHECK(wa_sess_view(&s) == WA_V_NONE && s.id[0] == '\0');
    /* a writer that never finishes: given up after WA_SETTLE_MAX_MS */
    wa_sess_hold_start(&s, T0 + 3000, false);
    wa_sess_hold_end(&s, T0 + 4000);
    CHECK(wa_sess_settle(&s, T0 + 4000 + WA_SETTLE_MAX_MS - 1, true, false, "", false) == WA_SETTLE_WAIT);
    CHECK(wa_sess_settle(&s, T0 + 4000 + WA_SETTLE_MAX_MS, true, false, "", false) == WA_SETTLE_NONE && s.phase == WA_IDLE);
    /* the clip is "saved" but there is no id: not awaited */
    wa_sess_hold_start(&s, T0 + 20000, false);
    wa_sess_hold_end(&s, T0 + 21000);
    CHECK(wa_sess_settle(&s, T0 + 21100, false, true, "", true) == WA_SETTLE_NONE);

    /* a new hold drops whatever was waited for or shown: its answer is refused afterwards */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, true);
    wa_sess_hold_start(&s, T0 + 2000, false);
    CHECK(s.phase == WA_HOLDING && s.id[0] == '\0' && !wa_sess_ans(&s, T0 + 2100, ASK_VEC_ID));
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, true);
    wa_sess_acked(&s, ASK_VEC_ID);
    wa_sess_sync_end(&s, T0 + 2000);
    wa_sess_ans(&s, T0 + 3000, ASK_VEC_ID);
    wa_sess_play(&s, T0 + 3100, true);
    wa_sess_hold_start(&s, T0 + 4000, false); /* a new hold while it speaks */
    CHECK(s.phase == WA_HOLDING && !wa_sess_aud_open(&s, T0 + 4100, ASK_VEC_ID) && wa_sess_view(&s) == WA_V_NONE);
    CHECK(wa_sess_keep_open_ms(&s, T0 + 4100) == 0);

    /* a window never opens for a clip the Mac did not take, or twice */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, true);
    wa_sess_sync_end(&s, T0 + 2000);
    CHECK(!s.window); /* a sync ended without our clip in it */
    wa_sess_acked(&s, ASK_VEC_ID);
    wa_sess_sync_end(&s, T0 + 3000);
    wa_sess_sync_end(&s, T0 + 9000);
    CHECK(s.window && s.window_at == T0 + 3000);
    /* nothing happens in a phase that has nothing to wait for */
    wa_sess_init(&s);
    wa_sess_tick(&s, T0, true);
    wa_sess_sync_end(&s, T0);
    wa_sess_acked(&s, ASK_VEC_ID);
    wa_sess_dismiss(&s, T0);
    wa_sess_play(&s, T0, true);
    CHECK(s.phase == WA_IDLE && wa_sess_view(&s) == WA_V_NONE);
    CHECK_STR(wa_phase_word((wa_phase_t)99), "idle");

    /* round 2: a voice=1 ask answered in text only (no AUD): the wait for audio (and the cable's RX hold) ends 3 s after
     * the answer's line, whatever the clock after that says; with records it runs to the long window, never before */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, T0, false);
    wa_sess_hold_end(&s, T0 + 1000);
    wa_sess_settle(&s, T0 + 1100, false, true, ASK_VEC_ID, true);
    wa_sess_acked(&s, ASK_VEC_ID);
    wa_sess_sync_end(&s, T0 + 2000);
    CHECK(!wa_sess_aud_expected(&s, T0 + 2100)); /* no answer yet: nothing of the audio is expected */
    wa_sess_ans(&s, T0 + 3000, ASK_VEC_ID);
    CHECK(wa_sess_aud_expected(&s, T0 + 3000) && wa_sess_aud_expected(&s, T0 + 5999));
    CHECK(!wa_sess_aud_expected(&s, T0 + 6000) && !wa_sess_aud_expected(&s, T0 + 3000 + WA_AUD_WAIT_MS - 1));
    CHECK(wa_sess_keep_open_ms(&s, T0 + 6000) == 0 && s.phase == WA_ANSWER); /* the card stays; only the waiting ends */
    wa_sess_aud_note(&s);                                                      /* too late to matter? it is a late line: */
    CHECK(wa_sess_aud_expected(&s, T0 + 6500));                                /* (the line handler checks aud_open first) */
    wa_sess_init(&s);
    wa_sess_aud_note(&s);
    CHECK(!s.aud_seen); /* nothing to note outside an answer */
    /* wrap-safe */
    wa_sess_init(&s);
    wa_sess_hold_start(&s, 0xFFFFF000u, false);
    wa_sess_hold_end(&s, 0xFFFFF100u);
    wa_sess_settle(&s, 0xFFFFF200u, false, true, ASK_VEC_ID, true);
    wa_sess_ans(&s, 0xFFFFFF00u, ASK_VEC_ID);
    CHECK(wa_sess_aud_expected(&s, 0xFFFFFF00u + 2999) && !wa_sess_aud_expected(&s, 0xFFFFFF00u + 3000));

    /* round 2: TEST PLAY only when no ask is in any phase and no stream is open or playing */
    CHECK(wa_test_play_ok(WA_IDLE, false, false));
    CHECK(!wa_test_play_ok(WA_HOLDING, false, false) && !wa_test_play_ok(WA_THINKING, false, false));
    CHECK(!wa_test_play_ok(WA_ANSWER, false, false) && !wa_test_play_ok(WA_PLAYING, false, false));
    CHECK(!wa_test_play_ok(WA_IDLE, true, false) && !wa_test_play_ok(WA_IDLE, false, true));
}

static void test_refused_aud(void)
{
    wa_sess_t s = {.phase = WA_THINKING, .voice = true, .id = "1"};

    CHECK(wa_sess_ans(&s, 0, "1"));
    CHECK(!wa_sess_aud_accept(&s, 1, "1", true, false, true));
    CHECK(!wa_sess_aud_accept(&s, 2, "1", false, true, true));
    CHECK(!wa_sess_aud_accept(&s, 3, "1", false, false, false));
    CHECK(!s.aud_seen && !wa_sess_aud_expected(&s, 3000));
    CHECK(wa_sess_keep_open_ms(&s, 3000) == 0);
    CHECK(wa_sess_aud_accept(&s, 2999, "1", false, false, true));
    CHECK(wa_sess_aud_expected(&s, 3000));
}

static void test_player_exit(void)
{
    wap_t p = {.started = true, .underrun = WAU_UNDERRUN_MAX - WAU_CHUNK};
    size_t take, pad;
    wap_act_t act = wap_step(&p, 0, false, &take, &pad);

    CHECK(act == WAP_ABORT && wap_mark_ended_on_exit(act));
    CHECK(wap_mark_ended_on_exit(WAP_WAIT)); /* gate or open failure */
    CHECK(wap_mark_ended_on_exit(WAP_PLAY)); /* write failure */
    CHECK(!wap_mark_ended_on_exit(WAP_FINISH)); /* already ended by AUDEND */
}

static void test_speaker_budget(void)
{
    CHECK(wau_spk_retry(WAU_MIC_WAIT_MAX_MS));
    CHECK(wau_spk_retry(WAU_MIC_WAIT_MAX_MS + WAU_SPK_RETRY_STEP_MS - 1));
    CHECK(!wau_spk_retry(WAU_MIC_WAIT_MAX_MS + WAU_SPK_RETRY_STEP_MS));
}

int main(void)
{
    test_refused_aud();
    test_player_exit();
    test_speaker_budget();
    test_gesture();
    test_gates();
    test_ids();
    test_parse();
    test_records();
    test_stream();
    test_ring_basic();
    test_ring_put();
    test_ring_threads();
    test_player();
    test_mic_speaker();
    test_wrap();
    test_session();
    printf("test_ask: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
