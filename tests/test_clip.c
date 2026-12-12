/* Host tests for 0.2.0: the ADPCM encoder and CRC against the Mac's Python (vectors.h), the clip header, the
 * 30 s split and 0.6 s discard, the cable protocol's parser and lines, and the clock helpers. */
#include <stdio.h>
#include <string.h>

#include "vectors.h"
#include "watch_clip.h"
#include "watch_decode.h"
#include "watch_proto.h"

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

#define CHECK_STR(got, want)                                                                   \
    do {                                                                                       \
        s_checks++;                                                                            \
        if (strcmp((got), (want)) != 0) {                                                      \
            s_failures++;                                                                      \
            printf("FAIL %s:%d: got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), (want)); \
        }                                                                                      \
    } while (0)

static void test_adpcm_matches_python(void)
{
    static uint8_t out[VEC_BYTES + 8];
    watch_enc_t e;

    /* all at once */
    memset(out, 0xAA, sizeof(out));
    watch_enc_reset(&e);
    size_t n = watch_enc_feed(&e, VEC_PCM, VEC_SAMPLES, out);
    CHECK(n == VEC_BYTES);
    CHECK(memcmp(out, VEC_ADPCM, VEC_BYTES) == 0);
    CHECK(out[VEC_BYTES] == 0xAA); /* the odd last sample wrote nothing */
    CHECK(watch_enc_samples(&e) == VEC_SAMPLES - 1);
    CHECK(watch_enc_samples(&e) == 2 * n);

    /* in awkward pieces (odd sizes, as the audio task may feed across a split): the same bytes */
    static const size_t pieces[] = {1, 255, 256, 3, 1000, 7, 2};
    size_t at = 0, written = 0, k = 0;
    memset(out, 0xAA, sizeof(out));
    watch_enc_reset(&e);
    while (at < VEC_SAMPLES) {
        size_t take = pieces[k++ % (sizeof(pieces) / sizeof(pieces[0]))];
        if (take > VEC_SAMPLES - at) {
            take = VEC_SAMPLES - at;
        }
        written += watch_enc_feed(&e, &VEC_PCM[at], take, &out[written]);
        at += take;
    }
    CHECK(written == VEC_BYTES);
    CHECK(memcmp(out, VEC_ADPCM, VEC_BYTES) == 0);

    /* a fresh state per clip: the second clip of the same audio is identical to the first */
    watch_enc_reset(&e);
    CHECK(e.pred == 0 && e.index == 0 && e.samples == 0);
    watch_enc_feed(&e, VEC_PCM, 200, out);
    CHECK(memcmp(out, VEC_ADPCM, 100) == 0);

    /* low nibble first: silence then one loud sample puts the big code in the HIGH nibble */
    const int16_t two[2] = {0, 32767};
    watch_enc_reset(&e);
    CHECK(watch_enc_feed(&e, two, 2, out) == 1);
    CHECK((out[0] & 0x0F) == 0x00 && (out[0] >> 4) == 0x07);
    /* one sample alone is no byte and no clip sample */
    watch_enc_reset(&e);
    CHECK(watch_enc_feed(&e, two, 1, out) == 0 && watch_enc_samples(&e) == 0);
}

static void test_crc_matches_zlib(void)
{
    CHECK(watch_crc32(0, (const uint8_t *)"123456789", 9) == VEC_CRC_CHECK);
    CHECK(watch_crc32(0, (const uint8_t *)"", 0) == VEC_CRC_EMPTY);
    CHECK(watch_crc32(0, VEC_ADPCM, VEC_BYTES) == VEC_CRC);
    /* chained in the writer's 256-byte chunks, and in the sync's 768-byte reads */
    uint32_t crc = 0;
    for (size_t at = 0; at < VEC_BYTES; at += 256) {
        crc = watch_crc32(crc, &VEC_ADPCM[at], VEC_BYTES - at < 256 ? VEC_BYTES - at : 256);
    }
    CHECK(crc == VEC_CRC);
    crc = 0;
    for (size_t at = 0; at < VEC_BYTES; at += 768) {
        crc = watch_crc32(crc, &VEC_ADPCM[at], VEC_BYTES - at < 768 ? VEC_BYTES - at : 768);
    }
    CHECK(crc == VEC_CRC);
    /* one flipped bit is seen */
    static uint8_t bad[VEC_BYTES];
    memcpy(bad, VEC_ADPCM, VEC_BYTES);
    bad[1234] ^= 0x10;
    CHECK(watch_crc32(0, bad, VEC_BYTES) != VEC_CRC);
}

static void test_base64(void)
{
    char out[80];

    CHECK(watch_b64(VEC_ADPCM, 48, out) == 64);
    CHECK_STR(out, VEC_B64_FIRST);
    watch_b64(&VEC_ADPCM[VEC_BYTES - VEC_B64_LAST_LEN], VEC_B64_LAST_LEN, out);
    CHECK_STR(out, VEC_B64_LAST);
    watch_b64((const uint8_t *)"f", 1, out);
    CHECK_STR(out, "Zg==");
    watch_b64((const uint8_t *)"fo", 2, out);
    CHECK_STR(out, "Zm8=");
    watch_b64((const uint8_t *)"foo", 3, out);
    CHECK_STR(out, "Zm9v");
    CHECK(watch_b64((const uint8_t *)"", 0, out) == 0 && out[0] == '\0');
}

static void test_header(void)
{
    const watch_clip_hdr_t h = {.id = 7, .boot = 12, .t = 1796400000LL, .off = -480, .samples = 88200, .crc = 0xDEADBEEF};
    uint8_t raw[WATCH_CLIP_HEADER_LEN];
    watch_clip_hdr_t back;

    watch_clip_pack(&h, raw);
    CHECK(memcmp(raw, "WCL1", 4) == 0 && raw[4] == 1 && raw[5] == 0);
    CHECK(raw[6] == 0x20 && raw[7] == 0xFE);                       /* -480, little-endian */
    CHECK(raw[8] == 7 && raw[9] == 0 && raw[12] == 12);            /* id, boot */
    CHECK(raw[24] == 0x88 && raw[25] == 0x58 && raw[26] == 0x01);  /* 88200 = 0x015888 */
    CHECK(raw[28] == 0xEF && raw[31] == 0xDE);
    CHECK(watch_clip_unpack(raw, &back));
    CHECK(back.id == 7 && back.boot == 12 && back.t == 1796400000LL && back.off == -480);
    CHECK(back.samples == 88200 && back.crc == 0xDEADBEEF);
    CHECK(watch_clip_size_ok(&back, 32 + 44100));
    CHECK(!watch_clip_size_ok(&back, 32 + 44099)); /* a truncated file */
    CHECK(!watch_clip_size_ok(&back, 32 + 44101));

    /* unknown time is -1 and survives; u32 limits survive */
    watch_clip_hdr_t u = h;
    u.t = -1;
    u.id = 0xFFFFFFFFu;
    u.boot = 0xFFFFFFFFu;
    u.samples = WATCH_CLIP_MAX_SAMPLES;
    u.off = 840;
    watch_clip_pack(&u, raw);
    CHECK(watch_clip_unpack(raw, &back) && back.t == -1 && back.id == 0xFFFFFFFFu && back.boot == 0xFFFFFFFFu);
    CHECK(back.samples == WATCH_CLIP_MAX_SAMPLES && back.off == 840);
}

static bool unpack_with(const watch_clip_hdr_t *h, int poke_at, uint8_t poke)
{
    uint8_t raw[WATCH_CLIP_HEADER_LEN];
    watch_clip_hdr_t back;

    watch_clip_pack(h, raw);
    if (poke_at >= 0) {
        raw[poke_at] = poke;
    }
    return watch_clip_unpack(raw, &back);
}

/* 0.6.8: the ask flags travel in the header's byte 5, and a capture's header is exactly 0.6.7's */
static void test_ask_flags(void)
{
    watch_clip_hdr_t h = {.id = 7, .boot = 12, .t = 1796400000LL, .off = -480, .samples = 88200, .crc = 0xDEADBEEF};
    watch_clip_hdr_t back;
    uint8_t raw[WATCH_CLIP_HEADER_LEN];
    uint8_t plain[WATCH_CLIP_HEADER_LEN];
    char buf[WATCH_LINE_MAX + 1];

    watch_clip_pack(&h, plain);
    CHECK(plain[5] == 0); /* a capture: byte for byte what 0.6.7 wrote */
    h.flags = WATCH_CLIP_F_ASK;
    watch_clip_pack(&h, raw);
    CHECK(raw[5] == 1 && memcmp(raw, plain, 5) == 0 && memcmp(raw + 6, plain + 6, 26) == 0);
    CHECK(watch_clip_unpack(raw, &back) && back.flags == WATCH_CLIP_F_ASK && back.id == 7 && back.crc == 0xDEADBEEF);
    h.flags = WATCH_CLIP_F_ASK | WATCH_CLIP_F_VOICE;
    watch_clip_pack(&h, raw);
    CHECK(raw[5] == 3 && watch_clip_unpack(raw, &back) && back.flags == 3);
    h.flags = 0xFF; /* nothing but the two flags is ever written */
    watch_clip_pack(&h, raw);
    CHECK(raw[5] == 3);
    CHECK(watch_clip_unpack(plain, &back) && back.flags == 0);
    /* classify: a header with a flag we do not know is kept, never deleted (it may hold a recording) */
    raw[5] = 0x40;
    CHECK(watch_clip_classify(raw, sizeof(raw), &back) == WATCH_CLIP_UNREADABLE);
    raw[5] = 1;
    CHECK(watch_clip_classify(raw, sizeof(raw), &back) == WATCH_CLIP_FINISHED && back.flags == 1);

    /* the BEGIN line: a capture's is unchanged, an ask says ask=1 voice=<0|1> after off=, and it still fits a line */
    h = (watch_clip_hdr_t){.id = 7, .boot = 12, .t = 1796400000LL, .off = -480, .samples = 4000, .crc = VEC_CRC};
    watch_proto_begin(buf, sizeof(buf), &h);
    CHECK_STR(buf, "WARDEN1 CLIP BEGIN id=7 rate=11025 samples=4000 bytes=2000 boot=12 crc=1ed218e4 t=1796400000 off=-480");
    h.flags = WATCH_CLIP_F_ASK;
    watch_proto_begin(buf, sizeof(buf), &h);
    CHECK_STR(buf, "WARDEN1 CLIP BEGIN id=7 rate=11025 samples=4000 bytes=2000 boot=12 crc=1ed218e4 t=1796400000 off=-480 ask=1 voice=0");
    h.flags = WATCH_CLIP_F_ASK | WATCH_CLIP_F_VOICE;
    watch_proto_begin(buf, sizeof(buf), &h);
    CHECK_STR(buf, "WARDEN1 CLIP BEGIN id=7 rate=11025 samples=4000 bytes=2000 boot=12 crc=1ed218e4 t=1796400000 off=-480 ask=1 voice=1");
    h.id = 0xFFFFFFFFu;
    h.boot = 0xFFFFFFFFu;
    h.samples = WATCH_CLIP_MAX_SAMPLES;
    h.crc = 0xFFFFFFFFu;
    h.t = WATCH_CLIP_T_MAX;
    h.off = -840;
    CHECK(watch_proto_begin(buf, sizeof(buf), &h) < (int)sizeof(buf) && strlen(buf) < WATCH_REPLY_MAX);
    CHECK(strstr(buf, " off=-840 ask=1 voice=1") != NULL); /* the longest ask BEGIN still fits the reply line */
}

static void test_incomplete_files(void)
{
    const watch_clip_hdr_t good = {.id = 1, .boot = 1, .t = -1, .off = 0, .samples = 6616, .crc = 1};
    uint8_t raw[WATCH_CLIP_HEADER_LEN];
    watch_clip_hdr_t back;

    CHECK(unpack_with(&good, -1, 0));
    /* the placeholder the writer puts down before the audio (power lost mid-clip) */
    memset(raw, 0, sizeof(raw));
    CHECK(!watch_clip_unpack(raw, &back));
    CHECK(back.id == 0 && back.samples == 0);
    /* erased flash */
    memset(raw, 0xFF, sizeof(raw));
    CHECK(!watch_clip_unpack(raw, &back));
    /* audio where the header should be */
    CHECK(!watch_clip_unpack(VEC_ADPCM, &back));
    CHECK(!unpack_with(&good, 0, 'X'));  /* magic */
    CHECK(!unpack_with(&good, 3, '2'));  /* "WCL2" */
    CHECK(!unpack_with(&good, 4, 2));    /* version */
    CHECK(!unpack_with(&good, 5, 0x80)); /* the flags byte: only the two flags of 0.6.8 exist */
    CHECK(!unpack_with(&good, 5, 0x04));
    CHECK(!unpack_with(&good, 5, 0x02)); /* voice without ask */
    CHECK(unpack_with(&good, 5, 0x01) && unpack_with(&good, 5, 0x03)); /* ask, ask + voice */

    /* fields the Mac would refuse are not "finished clips" either */
    watch_clip_hdr_t h = good;
    h.id = 0;
    CHECK(!unpack_with(&h, -1, 0));
    h = good;
    h.samples = 0;
    CHECK(!unpack_with(&h, -1, 0));
    h.samples = 6617; /* odd */
    CHECK(!unpack_with(&h, -1, 0));
    h.samples = WATCH_CLIP_MAX_SAMPLES + 2;
    CHECK(!unpack_with(&h, -1, 0));
    h = good;
    h.off = 841;
    CHECK(!unpack_with(&h, -1, 0));
    h.off = -841;
    CHECK(!unpack_with(&h, -1, 0));
    h = good;
    h.t = 0; /* 1970: not a time the Mac takes */
    CHECK(!unpack_with(&h, -1, 0));
    h.t = -2;
    CHECK(!unpack_with(&h, -1, 0));
    h.t = WATCH_CLIP_T_MAX + 1;
    CHECK(!unpack_with(&h, -1, 0));
    h.t = WATCH_CLIP_T_MIN;
    CHECK(unpack_with(&h, -1, 0));
}

static void test_split_and_discard(void)
{
    CHECK(WATCH_CLIP_MAX_SAMPLES == 330750); /* 30.0 s at 11025 Hz, even */
    CHECK(watch_clip_take(0, 256) == 256);
    CHECK(watch_clip_take(330750 - 256, 256) == 256);
    CHECK(watch_clip_take(330750 - 100, 256) == 100); /* the block is cut at exactly 30.0 s ... */
    CHECK(watch_clip_take(330750, 256) == 0);         /* ... and the clip is full: split */
    CHECK(watch_clip_take(330751, 256) == 0);
    CHECK(watch_clip_take(0, 0) == 0);

    /* a long hold fed in 256-sample blocks: clips of exactly 30.0 s, no sample lost between them */
    uint32_t have = 0, clips = 0, total = 0;
    const uint32_t hold = 330750u * 2u + 5000u;
    for (uint32_t fed = 0; fed < hold;) {
        uint32_t n = hold - fed < 256 ? hold - fed : 256;
        while (n > 0) {
            uint32_t take = watch_clip_take(have, n);
            if (take == 0) {
                CHECK(have == 330750);
                clips++;
                have = 0;
                continue;
            }
            have += take;
            total += take;
            fed += take;
            n -= take;
        }
    }
    CHECK(clips == 2 && have == 5000 && total == hold);

    /* 0.6 s = 6615 samples; the count is always even, so 6616 is the shortest kept clip */
    CHECK(WATCH_CLIP_MIN_SAMPLES == 6615);
    CHECK(!watch_clip_keep(0));
    CHECK(!watch_clip_keep(2));
    CHECK(!watch_clip_keep(6614));
    CHECK(watch_clip_keep(6616));
    CHECK(watch_clip_keep(330750));
    CHECK(!watch_clip_keep(330752));
    CHECK(!watch_clip_keep(6617)); /* an odd count can never be a clip */
    CHECK(!watch_clip_keep(5000)); /* the 0.45 s tail of the long hold above is dropped */
}

static void test_names(void)
{
    char buf[32];
    uint32_t boot = 0, id = 0;

    watch_clip_name(buf, sizeof(buf), 12, 7);
    CHECK_STR(buf, "c12_7.wcl");
    CHECK(watch_clip_parse_name("c12_7.wcl", &boot, &id) && boot == 12 && id == 7);
    watch_clip_name(buf, sizeof(buf), 0xFFFFFFFFu, 0xFFFFFFFFu);
    CHECK_STR(buf, "c4294967295_4294967295.wcl");
    CHECK(watch_clip_parse_name(buf, &boot, &id) && boot == 0xFFFFFFFFu && id == 0xFFFFFFFFu);
    CHECK(watch_clip_parse_name("c0_1.wcl", &boot, &id) && boot == 0 && id == 1);
    CHECK(!watch_clip_parse_name("c12_7.wcl.tmp", &boot, &id));
    CHECK(!watch_clip_parse_name("c12_7", &boot, &id));
    CHECK(!watch_clip_parse_name("c12-7.wcl", &boot, &id));
    CHECK(!watch_clip_parse_name("x12_7.wcl", &boot, &id));
    CHECK(!watch_clip_parse_name("c_7.wcl", &boot, &id));
    CHECK(!watch_clip_parse_name("c12_.wcl", &boot, &id));
    CHECK(!watch_clip_parse_name("c012_7.wcl", &boot, &id));
    CHECK(!watch_clip_parse_name("c4294967296_1.wcl", &boot, &id));
    CHECK(!watch_clip_parse_name("c-1_1.wcl", &boot, &id));
    CHECK(!watch_clip_parse_name("", &boot, &id));
    CHECK(!watch_clip_parse_name(NULL, &boot, &id));
}

static void test_proto_time(void)
{
    wp_cmd_t c;

    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 -480", &c) == WP_TIME);
    CHECK(c.epoch == 1796400000LL && c.off_min == -480);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 0\r\n", &c) == WP_TIME && c.off_min == 0);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 840", &c) == WP_TIME && c.off_min == 840);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 -840", &c) == WP_TIME && c.off_min == -840);
    CHECK(watch_proto_parse("WATCH1 TIME 1700000000 0", &c) == WP_TIME);
    CHECK(watch_proto_parse("WATCH1 TIME 4102444800 0", &c) == WP_TIME);
    /* bounds */
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 841", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 -841", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 1699999999 0", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 4102444801 0", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 0 0", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME -1796400000 0", &c) == WP_TIME_BAD);
    /* shape */
    CHECK(watch_proto_parse("WATCH1 TIME", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 -480 9", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 -48x", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000.5 0", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME abc def", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 99999999999999999999999 0", &c) == WP_TIME_BAD);
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 --480", &c) == WP_TIME_BAD);
    CHECK(c.epoch == 0 && c.off_min == 0); /* nothing usable leaks out of a bad line */
    CHECK(watch_proto_parse("WATCH1 TIMES 1796400000 0", &c) == WP_NONE);
}

static void test_proto_commands(void)
{
    wp_cmd_t c;
    char big[400];

    CHECK(watch_proto_parse("WATCH1 STATUS", &c) == WP_STATUS);
    CHECK(watch_proto_parse("WATCH1 STATUS\r", &c) == WP_STATUS);
    CHECK(watch_proto_parse("WATCH1 STATUS  ", &c) == WP_STATUS);
    CHECK(watch_proto_parse("WATCH1 SYNC", &c) == WP_SYNC);
    CHECK(watch_proto_parse("WATCH1 SYNC\n", &c) == WP_SYNC);
    CHECK(watch_proto_parse("WATCH1 STATUS now", &c) == WP_NONE);
    CHECK(watch_proto_parse("WATCH1 SYNCDONE sent=1", &c) == WP_NONE); /* our own line echoed back */
    CHECK(watch_proto_parse("WATCH1 SYNC all", &c) == WP_NONE);
    CHECK(watch_proto_parse("watch1 sync", &c) == WP_NONE);
    CHECK(watch_proto_parse(" WATCH1 SYNC", &c) == WP_NONE);
    CHECK(watch_proto_parse("WATCH2 SYNC", &c) == WP_NONE);
    CHECK(watch_proto_parse("", &c) == WP_NONE);
    CHECK(watch_proto_parse(NULL, &c) == WP_NONE);
    CHECK(watch_proto_parse("WARDEN1 CLIP BEGIN id=1", &c) == WP_NONE);
    memset(big, 'A', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    CHECK(watch_proto_parse(big, &c) == WP_NONE); /* over 200 bytes */
    memcpy(big, "WATCH1 SYNC", 11);
    memset(big + 11, ' ', 300);
    CHECK(watch_proto_parse(big, &c) == WP_NONE);
}

static void test_proto_clipack(void)
{
    wp_cmd_t c;

    /* exactly what clip_capture.py sends: f"WARDEN1 CLIPACK {id} {crc:08x}" */
    CHECK(watch_proto_parse("WARDEN1 CLIPACK 7 1ed218e4", &c) == WP_CLIPACK);
    CHECK(c.id == 7 && c.crc == 0x1ed218e4u);
    CHECK(watch_proto_ack_matches(&c, 7, 0x1ed218e4u));
    CHECK(!watch_proto_ack_matches(&c, 8, 0x1ed218e4u)); /* wrong id: no delete */
    CHECK(!watch_proto_ack_matches(&c, 7, 0x1ed218e5u)); /* wrong crc: no delete */
    CHECK(!watch_proto_ack_matches(&c, 6, 0x1ed218e5u));
    CHECK(!watch_proto_ack_matches(NULL, 7, 0x1ed218e4u));

    CHECK(watch_proto_parse("WARDEN1 CLIPACK 7 1ED218E4\r\n", &c) == WP_CLIPACK && c.crc == 0x1ed218e4u);
    CHECK(watch_proto_parse("WARDEN1 CLIPACK 4294967295 00000000", &c) == WP_CLIPACK);
    CHECK(c.id == 0xFFFFFFFFu && c.crc == 0);
    CHECK(watch_proto_ack_matches(&c, 0xFFFFFFFFu, 0));

    /* malformed ACKs never match anything, even a clip with id 0 / crc 0 */
    static const char *const bad[] = {
        "WARDEN1 CLIPACK",
        "WARDEN1 CLIPACK 7",
        "WARDEN1 CLIPACK 7 1ed218e",    /* 7 hex digits */
        "WARDEN1 CLIPACK 7 1ed218e44",  /* 9 */
        "WARDEN1 CLIPACK 7 1ed218eg",
        "WARDEN1 CLIPACK 7 0x1ed218e4",
        "WARDEN1 CLIPACK 0 1ed218e4",   /* ids start at 1 */
        "WARDEN1 CLIPACK -7 1ed218e4",
        "WARDEN1 CLIPACK 4294967296 1ed218e4",
        "WARDEN1 CLIPACK seven 1ed218e4",
        "WARDEN1 CLIPACK 7 1ed218e4 extra",
        "WARDEN1 CLIPACK 7,1ed218e4",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(watch_proto_parse(bad[i], &c) == WP_CLIPACK_BAD);
        CHECK(!watch_proto_ack_matches(&c, 7, 0x1ed218e4u));
        CHECK(!watch_proto_ack_matches(&c, 0, 0));
    }
    /* other commands are not ACKs */
    CHECK(watch_proto_parse("WATCH1 STATUS", &c) == WP_STATUS && !watch_proto_ack_matches(&c, 0, 0));
    CHECK(watch_proto_parse("WATCH1 TIME 1796400000 7", &c) == WP_TIME && !watch_proto_ack_matches(&c, 0, 0));
    CHECK(watch_proto_parse("WARDEN1 CLIPACKS 7 1ed218e4", &c) == WP_NONE && !watch_proto_ack_matches(&c, 7, 0x1ed218e4u));
    CHECK(watch_proto_parse("garbage", &c) == WP_NONE && !watch_proto_ack_matches(&c, 0, 0));
}

static void test_proto_lines(void)
{
    char buf[WATCH_LINE_MAX + 1];
    watch_clip_hdr_t h = {.id = 7, .boot = 12, .t = 1796400000LL, .off = -480, .samples = 4000, .crc = VEC_CRC};

    watch_proto_begin(buf, sizeof(buf), &h);
    CHECK_STR(buf, "WARDEN1 CLIP BEGIN id=7 rate=11025 samples=4000 bytes=2000 boot=12 crc=1ed218e4 t=1796400000 off=-480");
    h.t = -1;
    h.off = 0;
    h.crc = 0x0000beef;
    watch_proto_begin(buf, sizeof(buf), &h);
    CHECK_STR(buf, "WARDEN1 CLIP BEGIN id=7 rate=11025 samples=4000 bytes=2000 boot=12 crc=0000beef t=- off=0");
    watch_proto_end(buf, sizeof(buf), 7, 0x0000beef);
    CHECK_STR(buf, "WARDEN1 CLIP END id=7 crc=0000beef");

    /* the whole clip as the sync sends it == the lines the Mac's own ClipReceiver took and ACKed (make_vectors.py) */
    h.id = 7;
    h.samples = watch_enc_samples(&(watch_enc_t){.samples = VEC_SAMPLES});
    h.crc = watch_crc32(0, VEC_ADPCM, VEC_BYTES);
    h.t = 1796400000LL;
    h.off = -480;
    watch_proto_begin(buf, sizeof(buf), &h);
    CHECK_STR(buf, VEC_LINE_BEGIN);
    h.t = -1;
    watch_proto_begin(buf, sizeof(buf), &h);
    CHECK_STR(buf, VEC_LINE_BEGIN_NO_T);
    watch_proto_end(buf, sizeof(buf), h.id, h.crc);
    CHECK_STR(buf, VEC_LINE_END);
    wp_cmd_t ack;
    CHECK(watch_proto_parse(VEC_LINE_ACK, &ack) == WP_CLIPACK);
    CHECK(watch_proto_ack_matches(&ack, h.id, h.crc));       /* the Mac's answer deletes this clip ... */
    CHECK(!watch_proto_ack_matches(&ack, h.id + 1, h.crc));  /* ... and no other */
    CHECK(!watch_proto_ack_matches(&ack, h.id, h.crc ^ 1u));

    /* the longest possible BEGIN still fits a line */
    h.id = 0xFFFFFFFFu;
    h.boot = 0xFFFFFFFFu;
    h.samples = WATCH_CLIP_MAX_SAMPLES;
    h.crc = 0xFFFFFFFFu;
    h.t = WATCH_CLIP_T_MAX;
    h.off = -840;
    CHECK(watch_proto_begin(buf, sizeof(buf), &h) < (int)sizeof(buf));

    watch_proto_status(buf, sizeof(buf), 3, 13000000UL, true, 3912, true, "0.2.0");
    CHECK_STR(buf, "WATCH1 STATUS clips=3 free=13000000 bat=1 vbat=3912 rtc=valid fw=0.2.0");
    watch_proto_status(buf, sizeof(buf), 0, 0, false, -1, false, "0.2.0");
    CHECK_STR(buf, "WATCH1 STATUS clips=0 free=0 bat=0 vbat=- rtc=invalid fw=0.2.0");
}

static void test_clock(void)
{
    watch_time_t t;
    uint8_t regs[WATCH_RTC_TIME_REGS];
    watch_time_t back;

    /* 2026-12-04 18:09:37 UTC = 1796407777; at -480 the wrist shows 10:09:37 (the 0.1.0 test's Friday) */
    CHECK(watch_time_from_epoch(1796407777LL - 480 * 60, &t));
    CHECK(t.valid && t.year == 2026 && t.month == 12 && t.day == 4 && t.hour == 10 && t.min == 9 && t.sec == 37);
    CHECK(t.wday == 5);
    CHECK(watch_time_to_epoch(&t) == 1796407777LL - 480 * 60);
    CHECK(watch_time_local_min(&t) == 10 * 60 + 9);
    watch_rtc_encode(&t, regs);
    CHECK(regs[0] == 0x37 && regs[1] == 0x09 && regs[2] == 0x10 && regs[3] == 0x04 && regs[4] == 5);
    CHECK(regs[5] == 0x12 && regs[6] == 0x26);
    CHECK((regs[0] & 0x80) == 0); /* the OS flag is written clear */
    CHECK(watch_rtc_decode(0x00, regs, &back) && watch_time_to_epoch(&back) == watch_time_to_epoch(&t));

    /* round trips across the RTC's whole range, leap days included */
    static const int64_t probes[] = {946684800LL, 951782400LL /* 2000-02-29 */, 1709251199LL /* 2024-02-29 23:59:59 */,
                                     1709251200LL, 1796407777LL, 4102444799LL /* 2099-12-31 23:59:59 */};
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        CHECK(watch_time_from_epoch(probes[i], &t));
        CHECK(watch_time_to_epoch(&t) == probes[i]);
        watch_rtc_encode(&t, regs);
        CHECK(watch_rtc_decode(0x00, regs, &back) && watch_time_to_epoch(&back) == probes[i]);
    }
    CHECK(watch_time_from_epoch(951782400LL, &t) && t.month == 2 && t.day == 29 && t.wday == 2);
    CHECK(watch_time_from_epoch(4102444799LL, &t) && t.year == 2099 && t.month == 12 && t.day == 31 && t.hour == 23);
    /* outside 2000..2099 the RTC cannot hold it */
    CHECK(!watch_time_from_epoch(946684799LL, &t) && !t.valid);
    CHECK(!watch_time_from_epoch(4102444800LL, &t));
    CHECK(!watch_time_from_epoch(-1, &t));
    CHECK(watch_time_to_epoch(&t) == -1);
    CHECK(watch_time_local_min(&t) == 0);

    /* a clip's time: RTC local time back to UTC, or -1 */
    CHECK(watch_clip_time(true, 1796407777LL - 480 * 60, -480) == 1796407777LL);
    CHECK(watch_clip_time(true, 1796407777LL + 600 * 60, 600) == 1796407777LL);
    CHECK(watch_clip_time(false, 1796407777LL, 0) == -1);
    CHECK(watch_clip_time(true, 946684800LL, 0) == -1);  /* an RTC that says 2000: not a time the Mac takes */
    CHECK(watch_clip_time(true, 1796407777LL, 900) == -1);
    CHECK(watch_clip_time(true, -1, 0) == -1);
}

static void test_pmu_vbus(void)
{
    watch_pmu_t p;

    watch_pmu_decode(0x20, 0x00, 0x01, 0x00, 0x00, &p);
    CHECK(p.vbus && !p.present);
    watch_pmu_decode(0xDF, 0x00, 0x01, 0x00, 0x00, &p); /* every bit but bit 5 */
    CHECK(!p.vbus && p.present);
    watch_pmu_decode(0x28, 0x20, 0x01, 0x0F, 0x48, &p);
    CHECK(p.vbus && p.present && p.chg == 1 && p.vbat_mv == 3912);
}

static void test_level(void)
{
    static int16_t buf[256];

    CHECK(watch_level(buf, 256) == 0);
    CHECK(watch_level(buf, 0) == 0);
    for (int i = 0; i < 256; i++) {
        buf[i] = (i & 1) ? 1000 : -1000;
    }
    uint8_t mid = watch_level(buf, 256);
    CHECK(mid > 100 && mid < 140);
    for (int i = 0; i < 256; i++) {
        buf[i] = (i & 1) ? 32767 : -32768;
    }
    CHECK(watch_level(buf, 256) == 255);
    buf[0] = 100;
    CHECK(watch_level(buf, 1) > 0 && watch_level(buf, 1) < mid);
}

static void test_classify(void)
{
    uint8_t raw[WATCH_CLIP_HEADER_LEN];
    watch_clip_hdr_t h = {0}, back;

    memset(raw, 0, sizeof(raw));
    CHECK(watch_clip_classify(raw, sizeof(raw), &back) == WATCH_CLIP_UNFINISHED); /* the placeholder */
    CHECK(watch_clip_classify(raw, 10, &back) == WATCH_CLIP_UNFINISHED);          /* shorter than it */
    CHECK(watch_clip_classify(NULL, 0, &back) == WATCH_CLIP_UNFINISHED);
    h.id = 3; h.boot = 2; h.t = -1; h.samples = 6616; h.crc = 0x12345678u;
    watch_clip_pack(&h, raw);
    CHECK(watch_clip_classify(raw, sizeof(raw), &back) == WATCH_CLIP_FINISHED && back.id == 3);
    raw[4] = 99; /* a header from some other build (version byte): KEEP it */
    CHECK(watch_clip_classify(raw, sizeof(raw), &back) == WATCH_CLIP_UNREADABLE);
    memset(raw, 0, sizeof(raw));
    raw[31] = 1; /* a torn header: one byte landed */
    CHECK(watch_clip_classify(raw, sizeof(raw), &back) == WATCH_CLIP_UNREADABLE);
}

/* 0.6.4: what a hold's record says on screen, and its line for the Mac's log. */
static void test_hold_verdict_and_line(void)
{
    char buf[WATCH_REPLY_MAX];
    char wifi[WATCH_LINE_MAX + 1];
    watch_hold_t h = {.seq = 3, .up_ms = 5123456, .wait_ms = 180, .listen_ms = 4210, .reads = 181, .samples = 46336,
                      .kept = 46336, .read_max_ms = 25, .peak = 142, .end = WATCH_HOLD_END_RELEASE};

    /* a good hold: 4.2 s listening, 4.2 s of audio */
    CHECK(watch_hold_verdict(&h) == WATCH_HOLD_FINE);
    CHECK(watch_proto_hold(buf, sizeof(buf), &h) < (int)sizeof(buf));
    CHECK_STR(buf, "hold n=3 end=rel wait=180 listen=4210 reads=181 smp=46336 kept=46336 rmax=25 err=0 retry=0 "
                   "peak=142 blips=0 radio=0 up=5123456 test=0");
    /* 0.6.7: hold line always carries test=1 or test=0 */
    h.test = 1;
    CHECK(watch_proto_hold(buf, sizeof(buf), &h) < (int)sizeof(buf));
    CHECK_STR(buf, "hold n=3 end=rel wait=180 listen=4210 reads=181 smp=46336 kept=46336 rmax=25 err=0 retry=0 "
                   "peak=142 blips=0 radio=0 up=5123456 test=1");
    h.test = 0;
    /* as it goes over Wi-Fi: the Mac's watch_sync.py logs a line that starts "W (<digits>) " (DEVICE_PROBLEM) */
    int n = snprintf(wifi, sizeof(wifi), WATCH_HOLD_LINE_PREFIX, (unsigned long)h.up_ms);
    CHECK(n > 0 && strncmp(wifi, "W (5123456) watch: ", (size_t)n) == 0 && n == 19);
    /* the longest realistic record (with test=1) still fits the watch's own reply size and the Mac's 220-char log */
    watch_hold_t big = {.seq = 999999999u, .up_ms = 4000000000u, .wait_ms = 4000000000u, .listen_ms = 4000000000u,
                        .reads = 4000000000u, .samples = 4000000000u, .kept = 4000000000u, .read_max_ms = 4000000000u,
                        .err = INT32_MIN, .retries = 255, .peak = 255, .blips = 255, .radio = 1, .test = 1,
                        .end = WATCH_HOLD_END_STORAGE};
    int head = snprintf(wifi, sizeof(wifi), WATCH_HOLD_LINE_PREFIX, (unsigned long)big.up_ms);
    n = watch_proto_hold(buf, sizeof(buf), &big);
    CHECK(n > 0 && n < (int)sizeof(buf) && head + n <= 220 && strstr(buf, "end=store") != NULL);
    CHECK(strcmp(watch_hold_end_name(WATCH_HOLD_END_GONE), "gone") == 0 && strcmp(watch_hold_end_name(200), "?") == 0);
    CHECK(strcmp(watch_hold_end_name(WATCH_HOLD_END_OPEN), "open") == 0 &&
          strcmp(watch_hold_end_name(WATCH_HOLD_END_MIC), "mic") == 0 &&
          strcmp(watch_hold_end_name(WATCH_HOLD_END_FULL), "full") == 0);

    /* the 12-05 notes: she held for seconds, 0.60..0.74 s arrived. Whatever the cause, it is never "fine". */
    static const uint32_t STUBS[] = {8192, 6912, 6912, 6656, 6656, 6912, 7936, 8192, 6656, 6912, 6912, 6656};
    for (size_t i = 0; i < sizeof(STUBS) / sizeof(STUBS[0]); i++) {
        watch_hold_t stub = {.listen_ms = 3000, .samples = STUBS[i], .kept = STUBS[i], .end = WATCH_HOLD_END_RELEASE};
        CHECK(watch_clip_keep(STUBS[i]));
        CHECK(watch_hold_verdict(&stub) == WATCH_HOLD_LOST); /* audio went missing while the mic was open */
        stub.end = WATCH_HOLD_END_MIC;
        stub.listen_ms = 700;
        CHECK(watch_hold_verdict(&stub) == WATCH_HOLD_LOST); /* the mic stopped after the stub */
        stub.end = WATCH_HOLD_END_RELEASE;
        CHECK(watch_hold_verdict(&stub) == WATCH_HOLD_FINE); /* she really let go after 0.7 s: that is a clip */
    }
    /* nothing kept */
    watch_hold_t none = {.listen_ms = 400, .samples = 4096, .kept = 0, .end = WATCH_HOLD_END_RELEASE};
    CHECK(watch_hold_verdict(&none) == WATCH_HOLD_SHORT);
    none.end = WATCH_HOLD_END_GONE;
    none.samples = 0;
    CHECK(watch_hold_verdict(&none) == WATCH_HOLD_SHORT);
    none.end = WATCH_HOLD_END_OPEN;
    CHECK(watch_hold_verdict(&none) == WATCH_HOLD_MIC);
    none.end = WATCH_HOLD_END_MIC;
    CHECK(watch_hold_verdict(&none) == WATCH_HOLD_MIC);
    none.end = WATCH_HOLD_END_FULL;
    CHECK(watch_hold_verdict(&none) == WATCH_HOLD_OTHER);
    none.end = WATCH_HOLD_END_STORAGE;
    CHECK(watch_hold_verdict(&none) == WATCH_HOLD_OTHER);
    /* the "under half arrived" rule: exactly at half it is still fine */
    watch_hold_t half = {.listen_ms = 2000, .samples = 11026, .kept = 11026, .end = WATCH_HOLD_END_RELEASE};
    CHECK(watch_hold_verdict(&half) == WATCH_HOLD_FINE);
    half.samples = half.kept = 11024; /* 999 ms of audio in 2000 ms */
    CHECK(watch_hold_verdict(&half) == WATCH_HOLD_LOST);
    half.samples = half.kept = 6656; /* 603 ms of audio */
    half.listen_ms = 2000;
    CHECK(watch_hold_verdict(&half) == WATCH_HOLD_LOST);
    half.listen_ms = 1206; /* 603 ms of audio: "lost" only for a hold that listened longer than twice that */
    CHECK(watch_hold_verdict(&half) == WATCH_HOLD_FINE);
    half.listen_ms = 1207;
    CHECK(watch_hold_verdict(&half) == WATCH_HOLD_LOST);
    half.listen_ms = 700;
    CHECK(watch_hold_verdict(&half) == WATCH_HOLD_FINE);
    /* a 30 s split hold and a very long one do not overflow */
    watch_hold_t lng = {.listen_ms = 3600000u, .samples = 39690000u, .kept = 39690000u, .end = WATCH_HOLD_END_RELEASE};
    CHECK(watch_hold_verdict(&lng) == WATCH_HOLD_FINE);
    lng.samples = lng.kept = 4000000000u;
    lng.listen_ms = 4000000000u;
    CHECK(watch_hold_verdict(&lng) == WATCH_HOLD_LOST);
}

/* 0.6.7: reset reason words (plain esp_reset_reason_t ints 0..15) and USB test commands. */
static void test_reset_and_test_cmds(void)
{
    static const char *const want[16] = {
        "unknown", "poweron", "ext", "sw", "panic", "int_wdt", "task_wdt", "wdt",
        "deepsleep", "brownout", "sdio", "usb", "jtag", "efuse", "pwr_glitch", "cpu_lockup",
    };
    for (int i = 0; i < 16; i++) {
        CHECK_STR(watch_proto_reset_word(i), want[i]);
    }
    CHECK_STR(watch_proto_reset_word(-1), "unknown");
    CHECK_STR(watch_proto_reset_word(16), "unknown");
    CHECK_STR(watch_proto_reset_word(999), "unknown");

    wp_cmd_t c;
    CHECK(watch_proto_parse("WATCH1 TEST STATE", &c) == WP_TEST_STATE);
    CHECK(watch_proto_parse("WATCH1 TEST STATE\r\n", &c) == WP_TEST_STATE);
    CHECK(watch_proto_parse("WATCH1 TEST PRESS ms=50", &c) == WP_TEST_PRESS && c.press_ms == 50u);
    CHECK(watch_proto_parse("WATCH1 TEST PRESS ms=1500\r\n", &c) == WP_TEST_PRESS && c.press_ms == 1500u);
    CHECK(watch_proto_parse("WATCH1 TEST PRESS ms=20000", &c) == WP_TEST_PRESS && c.press_ms == 20000u);

    static const char *const bad[] = {
        "WATCH1 TEST",
        "WATCH1 TEST STATE extra",
        "WATCH1 TEST PRESS",
        "WATCH1 TEST PRESS ms=",
        "WATCH1 TEST PRESS ms=49",
        "WATCH1 TEST PRESS ms=20001",
        "WATCH1 TEST PRESS ms=-100",
        "WATCH1 TEST PRESS ms=abc",
        "WATCH1 TEST PRESS ms=500 extra",
        "WATCH1 TEST PRESS 500",
        "WATCH1 TEST FOO",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(watch_proto_parse(bad[i], &c) == WP_TEST_BAD);
        CHECK(c.press_ms == 0);
    }
    CHECK(watch_proto_parse("WATCH1 TESTS STATE", &c) == WP_NONE);

    /* 0.6.8: TEST ASK ms=<600..20000> and TEST PLAY */
    CHECK(watch_proto_parse("WATCH1 TEST ASK ms=600", &c) == WP_TEST_ASK && c.press_ms == 600u);
    CHECK(watch_proto_parse("WATCH1 TEST ASK ms=2500\r\n", &c) == WP_TEST_ASK && c.press_ms == 2500u);
    CHECK(watch_proto_parse("WATCH1 TEST ASK ms=20000", &c) == WP_TEST_ASK && c.press_ms == 20000u);
    CHECK(watch_proto_parse("WATCH1 TEST PLAY", &c) == WP_TEST_PLAY && watch_proto_parse("WATCH1 TEST PLAY\r\n", &c) == WP_TEST_PLAY);
    static const char *const bad_ask[] = {
        "WATCH1 TEST ASK",       "WATCH1 TEST ASK ms=",     "WATCH1 TEST ASK ms=599",  "WATCH1 TEST ASK ms=20001",
        "WATCH1 TEST ASK ms=-1000", "WATCH1 TEST ASK ms=abc", "WATCH1 TEST ASK ms=700 x", "WATCH1 TEST ASK 700",
        "WATCH1 TEST ASKS ms=700", "WATCH1 TEST PLAY now",  "WATCH1 TEST PLAYS",       "WATCH1 TEST PLAY ms=1000",
    };
    for (size_t i = 0; i < sizeof(bad_ask) / sizeof(bad_ask[0]); i++) {
        CHECK(watch_proto_parse(bad_ask[i], &c) == WP_TEST_BAD);
    }
    CHECK(watch_proto_parse("WATCH1 TEST PRESS ms=599", &c) == WP_TEST_PRESS && c.press_ms == 599u); /* PRESS keeps its own range */
    CHECK(watch_proto_parse("WATCH1 TEST PRESS ms=50", &c) == WP_TEST_PRESS);
}

int main(void)
{
    test_reset_and_test_cmds();
    test_hold_verdict_and_line();
    test_classify();
    test_adpcm_matches_python();
    test_crc_matches_zlib();
    test_base64();
    test_header();
    test_ask_flags();
    test_incomplete_files();
    test_split_and_discard();
    test_names();
    test_proto_time();
    test_proto_commands();
    test_proto_clipack();
    test_proto_lines();
    test_clock();
    test_pmu_vbus();
    test_level();

    printf("%s: %d checks, %d failures\n", s_failures ? "FAIL" : "PASS", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
