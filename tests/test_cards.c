/* Host tests for 0.3.0's cards: the A4 -> A8 expansion against Python (card_vectors.h), the image file header, the
 * deck/image/results line parser, an image's acceptance (bytes, CRC), the deck completeness check (complete or the
 * old deck stays), the results lines with RESEND crc and RESACK matching, today's order, the touch zones, night. */
#include <stdio.h>
#include <string.h>

#include "card_vectors.h"
#include "watch_cards.h"
#include "watch_clip.h"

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

static void test_a4_to_a8(void)
{
    uint8_t out[2 * CV_A4_LEN + 4];
    wc_a4_t s;

    CHECK(wc_a4_bytes(CV_W, CV_H) == CV_A4_LEN);
    CHECK(wc_a4_bytes(1, 1) == 1 && wc_a4_bytes(2, 3) == 3 && wc_a4_bytes(3, 3) == 6 && wc_a4_bytes(380, 200) == 38000);

    /* all at once: odd width, the junk padding nibble of every row is dropped */
    memset(out, 0x55, sizeof(out));
    wc_a4_reset(&s, CV_W);
    CHECK(wc_a4_expand(&s, CV_A4, CV_A4_LEN, out) == CV_W * CV_H);
    CHECK(memcmp(out, CV_A8, CV_W * CV_H) == 0);
    CHECK(out[CV_W * CV_H] == 0x55);
    CHECK(s.x == 0); /* ended on a row boundary */

    /* in pieces that stop mid-row (as the 48-byte lines do): the same pixels */
    static const size_t pieces[] = {1, 2, 5, 3, 1, 8};
    size_t at = 0, made = 0, k = 0;
    wc_a4_reset(&s, CV_W);
    while (at < CV_A4_LEN) {
        size_t n = pieces[k++ % 6];
        if (n > CV_A4_LEN - at) {
            n = CV_A4_LEN - at;
        }
        made += wc_a4_expand(&s, &CV_A4[at], n, &out[made]);
        at += n;
    }
    CHECK(made == CV_W * CV_H && memcmp(out, CV_A8, made) == 0);

    /* even width: both nibbles count, high nibble is the left pixel, a = nibble * 17 */
    const uint8_t two[2] = {0xF0, 0x1E};
    wc_a4_reset(&s, 2);
    CHECK(wc_a4_expand(&s, two, 2, out) == 4);
    CHECK(out[0] == 255 && out[1] == 0 && out[2] == 17 && out[3] == 238);
    /* width 1: one pixel per byte */
    wc_a4_reset(&s, 1);
    CHECK(wc_a4_expand(&s, two, 2, out) == 2 && out[0] == 255 && out[1] == 17);
}

static void test_bin_header(void)
{
    uint8_t h[WC_BIN_HEADER_LEN];
    unsigned w = 0, hh = 0;

    wc_bin_header(h, 380, 200);
    /* LVGL 9 lv_image_header_t, little-endian: magic 0x19, cf A8 (0x0E), flags 0, w, h, stride = w, reserved 0 */
    const uint8_t want[WC_BIN_HEADER_LEN] = {0x19, 0x0E, 0, 0, 0x7C, 0x01, 0xC8, 0x00, 0x7C, 0x01, 0, 0};
    CHECK(memcmp(h, want, sizeof(want)) == 0);
    CHECK(wc_bin_header_parse(h, &w, &hh) && w == 380 && hh == 200);
    h[1] = 0x12; /* another colour format: not ours (LVGL's own decoder takes it) */
    CHECK(!wc_bin_header_parse(h, &w, &hh));
    wc_bin_header(h, 381, 10);
    CHECK(!wc_bin_header_parse(h, &w, &hh));
    wc_bin_header(h, 10, 201);
    CHECK(!wc_bin_header_parse(h, &w, &hh));
    wc_bin_header(h, 10, 10);
    h[8] = 12; /* a stride that is not the width */
    CHECK(!wc_bin_header_parse(h, &w, &hh));
    h[8] = 10;
    h[2] = 8; /* compressed flag */
    CHECK(!wc_bin_header_parse(h, &w, &hh));
}

static void test_names(void)
{
    char buf[32], id[WC_ID_MAX + 1], part = 0;

    CHECK(wc_id_ok("i150") && wc_id_ok("a") && wc_id_ok("abc123def456"));
    CHECK(!wc_id_ok("") && !wc_id_ok(NULL) && !wc_id_ok("abc123def4567") && !wc_id_ok("I150") && !wc_id_ok("a_b") &&
          !wc_id_ok("a/b") && !wc_id_ok("a.b") && !wc_id_ok("a b"));
    CHECK(wc_deck_name_ok("D20261204"));
    CHECK(!wc_deck_name_ok("d20261204") && !wc_deck_name_ok("D2026120") && !wc_deck_name_ok("D202612045") &&
          !wc_deck_name_ok("D2026120x") && !wc_deck_name_ok(NULL) && !wc_deck_name_ok("-"));
    CHECK(wc_part_ok('w') && wc_part_ok('r') && wc_part_ok('m') && !wc_part_ok('x') && !wc_part_ok(0));
    CHECK(wc_img_name(buf, sizeof(buf), "abc123def456", 'm') == 18);
    CHECK_STR(buf, "abc123def456_m.bin");
    CHECK(strlen("/t/abc123def456_m.bin") <= 31); /* SPIFFS: 31 chars */
    CHECK(wc_img_name_parse(buf, id, &part) && strcmp(id, "abc123def456") == 0 && part == 'm');
    CHECK(!wc_img_name_parse("res.txt", id, &part) && !wc_img_name_parse("deck.txt", id, &part) &&
          !wc_img_name_parse("done.txt", id, &part) && !wc_img_name_parse("i150_x.bin", id, &part) &&
          !wc_img_name_parse("i150_w.bin.bad", id, &part) && !wc_img_name_parse("_w.bin", id, &part) &&
          !wc_img_name_parse("c12_3.wcl", id, &part) && !wc_img_name_parse("abc123def4567_w.bin", id, &part));
}

static void test_base64(void)
{
    uint8_t out[WC_DATA_MAX + 1];

    CHECK(wc_b64_decode("TWFu", out, 48) == 3 && memcmp(out, "Man", 3) == 0);
    CHECK(wc_b64_decode("TWE=", out, 48) == 2 && wc_b64_decode("TQ==", out, 48) == 1);
    CHECK(wc_b64_decode("", out, 48) == -1 && wc_b64_decode("TWF", out, 48) == -1 && wc_b64_decode("TW=u", out, 48) == -1);
    CHECK(wc_b64_decode("T===", out, 48) == -1 && wc_b64_decode("TQ==TWFu", out, 48) == -1);
    CHECK(wc_b64_decode("TW!u", out, 48) == -1 && wc_b64_decode("TWFu ", out, 48) == -1);
    CHECK(wc_b64_decode("TR==", out, 48) == -1); /* stray bits under the padding */
    CHECK(wc_b64_decode("TWFuTWFu", out, 5) == -1 && wc_b64_decode("TWFuTWFu", out, 6) == 6); /* the bound */
}

static void test_parse_images(void)
{
    wc_cmd_t c;

    CHECK(wc_parse(CV_IMG_LINE, &c) == WC_IMG);
    CHECK(strcmp(c.id, "i150") == 0 && c.part == 'w' && c.w == CV_W && c.h == CV_H && c.bytes == CV_A4_LEN &&
          c.crc == CV_CRC);
    CHECK(wc_parse(CV_IMG_LINE "\r\n", &c) == WC_IMG);
    CHECK(wc_parse("WATCH1 IMG id=a part=m w=380 h=200 bytes=38000 crc=DEADbeef", &c) == WC_IMG && c.crc == 0xDEADBEEFu);
    /* bounds and bad fields: all WC_BAD of IMG */
    static const char *const bad[] = {
        "WATCH1 IMG",
        "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=20",
        "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=21 crc=1817e2c4",  /* bytes != ceil(w/2)*h */
        "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=35 crc=1817e2c4",  /* (the A8 size is not the wire size) */
        "WATCH1 IMG id=i150 part=w w=381 h=5 bytes=955 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=w w=7 h=201 bytes=804 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=w w=0 h=5 bytes=0 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=w w=7 h=0 bytes=0 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=x w=7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=wr w=7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id=I150 part=w w=7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id=../x part=w w=7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id=abc123def4567 part=w w=7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id= part=w w=7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=20 crc=1817e2c",
        "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=20 crc=1817e2c4a",
        "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=20 crc=1817e2cg",
        "WATCH1 IMG id=i150 part=w w=-7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=20 crc=1817e2c4 x=1",
        "WATCH1 IMG part=w id=i150 w=7 h=5 bytes=20 crc=1817e2c4",
        "WATCH1 IMG id=i150 part=w w=7777777777 h=5 bytes=20 crc=1817e2c4",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(wc_parse(bad[i], &c) == WC_BAD && c.of == WC_IMG);
    }
    CHECK(wc_parse("WATCH1 IMG id=i150 part=x w=7 h=5 bytes=20 crc=1817e2c4", &c) == WC_BAD &&
          strcmp(c.id, "i150") == 0 && c.part == 0); /* what did parse is kept for the reply */

    CHECK(wc_parse(CV_IMGEND_LINE, &c) == WC_IMGEND && strcmp(c.id, "i150") == 0 && c.part == 'w' && c.crc == CV_CRC);
    CHECK(wc_parse("WATCH1 IMGEND id=i150 part=w", &c) == WC_BAD && c.of == WC_IMGEND && c.part == 'w');
    CHECK(wc_parse("WATCH1 IMGEND id=i150 part=w crc=zz17e2c4", &c) == WC_BAD && c.of == WC_IMGEND);
    CHECK(wc_parse("WATCH1 IMGEND id=bad! part=w crc=1817e2c4", &c) == WC_BAD && c.id[0] == '\0');

    CHECK(wc_parse(CV_ID_LINE, &c) == WC_ID && c.data_len == CV_A4_LEN && memcmp(c.data, CV_A4, CV_A4_LEN) == 0);
    CHECK(wc_parse("WATCH1 ID", &c) == WC_BAD && c.of == WC_ID);
    CHECK(wc_parse("WATCH1 ID !!!!", &c) == WC_BAD && c.of == WC_ID);
    /* 48 raw bytes is the most; 49 is refused */
    CHECK(wc_parse("WATCH1 ID AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", &c) == WC_ID &&
          c.data_len == 48);
    CHECK(wc_parse("WATCH1 ID AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==", &c) == WC_BAD);
}

static void test_parse_deck(void)
{
    wc_cmd_t c;
    char line[260];

    CHECK(wc_parse("WATCH1 DECK BEGIN name=D20261204 n=12", &c) == WC_DECK_BEGIN && strcmp(c.name, "D20261204") == 0 &&
          c.n == 12);
    CHECK(wc_parse("WATCH1 DECK END name=D20261204 n=100 \r\n", &c) == WC_DECK_END && c.n == 100);
    CHECK(wc_parse("WATCH1 DECK BEGIN name=D20261204 n=0", &c) == WC_BAD && c.of == WC_DECK_BEGIN);
    CHECK(wc_parse("WATCH1 DECK BEGIN name=D20261204 n=101", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 DECK BEGIN name=X20261204 n=3", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 DECK BEGIN name=D202612041 n=3", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 DECK BEGIN n=3 name=D20261204", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 DECK END name=D20261204", &c) == WC_BAD && c.of == WC_DECK_END);
    CHECK(wc_parse("WATCH1 DECK", &c) == WC_NONE && wc_parse("WATCH1 DECKS", &c) == WC_NONE);

    CHECK(wc_parse("WATCH1 DID i150", &c) == WC_DID && strcmp(c.id, "i150") == 0);
    CHECK(wc_parse("WATCH1 DID abc123def456", &c) == WC_DID);
    CHECK(wc_parse("WATCH1 DID abc123def4567", &c) == WC_BAD && c.of == WC_DID);
    CHECK(wc_parse("WATCH1 DID I150", &c) == WC_BAD && wc_parse("WATCH1 DID", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 DID i150 i151", &c) == WC_BAD && wc_parse("WATCH1 DID ../etc", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 DIDEND", &c) == WC_DIDEND && wc_parse("WATCH1 DIDEND x", &c) == WC_BAD);

    CHECK(wc_parse("WATCH1 RESULTS", &c) == WC_RESULTS && wc_parse("WATCH1 RESULTS now", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 RESACK n=3 crc=0a1B2c3D", &c) == WC_RESACK && c.n == 3 && c.crc == 0x0A1B2C3Du);
    CHECK(wc_parse("WATCH1 RESACK n=3", &c) == WC_BAD && c.of == WC_RESACK);
    CHECK(wc_parse("WATCH1 RESACK n=x crc=0a1b2c3d", &c) == WC_BAD);
    CHECK(wc_parse("WATCH1 RESACK 3 0a1b2c3d", &c) == WC_BAD);

    /* 0.2.0's lines and strangers are not cards lines */
    CHECK(wc_parse("WATCH1 STATUS", &c) == WC_NONE && wc_parse("WATCH1 SYNC", &c) == WC_NONE &&
          wc_parse("WARDEN1 CLIPACK 7 1ed218e4", &c) == WC_NONE && wc_parse("", &c) == WC_NONE &&
          wc_parse(NULL, &c) == WC_NONE && wc_parse("watch1 results", &c) == WC_NONE);
    /* longer than a line may be: ignored whole */
    memset(line, 'A', sizeof(line));
    memcpy(line, "WATCH1 ID ", 10);
    line[201] = '\0';
    CHECK(wc_parse(line, &c) == WC_NONE);
}

static void feed_vector(wc_img_t *img, const char *img_line)
{
    wc_cmd_t c;

    wc_parse(img_line, &c);
    wc_img_begin(img, &c);
    wc_parse(CV_ID_LINE, &c);
    wc_img_data(img, c.data, c.data_len);
}

static void test_image_acceptance(void)
{
    wc_cmd_t end, c;
    wc_img_t img;

    wc_parse(CV_IMGEND_LINE, &end);
    feed_vector(&img, CV_IMG_LINE);
    CHECK(img.got == CV_A4_LEN && img.crc_run == CV_CRC); /* CRC-32 as zlib's, over the raw A4 bytes */
    CHECK(wc_img_end_ok(&img, &end));

    /* the IMGEND of another image, or with another crc, or malformed: no */
    wc_parse("WATCH1 IMGEND id=i151 part=w crc=1817e2c4", &c);
    CHECK(!wc_img_end_ok(&img, &c));
    wc_parse("WATCH1 IMGEND id=i150 part=r crc=1817e2c4", &c);
    CHECK(!wc_img_end_ok(&img, &c));
    wc_parse("WATCH1 IMGEND id=i150 part=w crc=1817e2c5", &c);
    CHECK(!wc_img_end_ok(&img, &c));
    wc_parse("WATCH1 IMGEND id=i150 part=w", &c);
    CHECK(!wc_img_end_ok(&img, &c));
    CHECK(!wc_img_end_ok(&img, NULL));

    /* the announced crc is not the data's (a flipped bit on the way): no, even if IMGEND repeats the announced one */
    feed_vector(&img, "WATCH1 IMG id=i150 part=w w=7 h=5 bytes=20 crc=1817e2c5");
    wc_parse("WATCH1 IMGEND id=i150 part=w crc=1817e2c5", &c);
    CHECK(!wc_img_end_ok(&img, &c));

    /* too few bytes: no */
    wc_parse(CV_IMG_LINE, &c);
    wc_img_begin(&img, &c);
    CHECK(wc_img_data(&img, CV_A4, CV_A4_LEN - 1));
    CHECK(!wc_img_end_ok(&img, &end));
    /* the last byte arrives: yes */
    CHECK(wc_img_data(&img, &CV_A4[CV_A4_LEN - 1], 1) && wc_img_end_ok(&img, &end));
    /* one byte too many: failed for good */
    CHECK(!wc_img_data(&img, CV_A4, 1) && img.failed && !wc_img_end_ok(&img, &end));
    CHECK(!wc_img_data(&img, CV_A4, 0)); /* stays failed */

    /* an IMG line that did not parse starts a failed image: nothing is counted, IMGEND cannot pass */
    wc_parse("WATCH1 IMG id=i150 part=w w=7 h=5 bytes=21 crc=1817e2c4", &c);
    wc_img_begin(&img, &c);
    CHECK(img.failed && !wc_img_data(&img, CV_A4, CV_A4_LEN) && !wc_img_end_ok(&img, &end));
}

static void test_deck_check(void)
{
    const char ids[4][WC_ID_MAX + 1] = {"i150", "i151", "k7", "abc123def456"};
    uint8_t parts[4] = {7, 7, 7, 7};
    unsigned bad = 99;

    CHECK(wc_deck_check(4, ids, 4, parts, &bad) == WC_DECK_OK);
    /* incomplete: every one of these keeps the old deck */
    CHECK(wc_deck_check(5, ids, 4, parts, &bad) == WC_DECK_COUNT);  /* fewer DID lines than announced */
    CHECK(wc_deck_check(3, ids, 4, parts, &bad) == WC_DECK_COUNT);  /* more */
    CHECK(wc_deck_check(0, ids, 0, parts, &bad) == WC_DECK_COUNT);
    CHECK(wc_deck_check(WC_MAX_CARDS + 1, ids, WC_MAX_CARDS + 1, parts, &bad) == WC_DECK_COUNT);
    for (int p = 0; p < 3; p++) { /* any one image of any one card missing */
        for (unsigned i = 0; i < 4; i++) {
            parts[i] = (uint8_t)(7 & ~(1 << p));
            CHECK(wc_deck_check(4, ids, 4, parts, &bad) == WC_DECK_MISSING && bad == i);
            parts[i] = 7;
        }
    }
    parts[2] = 0;
    CHECK(wc_deck_check(4, ids, 4, parts, &bad) == WC_DECK_MISSING && bad == 2);
    parts[2] = 7;
    const char dup[3][WC_ID_MAX + 1] = {"i150", "k7", "i150"};
    CHECK(wc_deck_check(3, dup, 3, parts, &bad) == WC_DECK_DUP && bad == 2);
    const char odd[2][WC_ID_MAX + 1] = {"i150", "K7"};
    CHECK(wc_deck_check(2, odd, 2, parts, &bad) != WC_DECK_OK);
    CHECK_STR(wc_deck_check_text(WC_DECK_MISSING), "missing");
    CHECK_STR(wc_deck_check_text(WC_DECK_DUP), "dup");
    CHECK_STR(wc_deck_check_text(WC_DECK_COUNT), "count");
}

static void test_results(void)
{
    char buf[WC_RES_LINE_MAX], wire[WC_RES_LINE_MAX + 16], rid[WC_RID_LEN + 1];
    bool good = false;
    int64_t at = -1;
    wc_cmd_t ack;

    /* the line on flash */
    wc_res_store_line(buf, sizeof(buf), "D20261204", "i150", true, 1796440000LL);
    CHECK_STR(buf, "D20261204:i150 G 1796440000");
    wc_res_store_line(buf, sizeof(buf), "D20261204", "k7", false, -1); /* clock not set: 0 */
    CHECK_STR(buf, "D20261204:k7 A 0");
    CHECK(wc_res_store_parse(buf, rid, &good, &at) && strcmp(rid, "D20261204:k7") == 0 && !good && at == 0);
    CHECK(wc_res_store_parse("D20261203:abc123def456 G 1796443600", rid, &good, &at) && good && at == 1796443600LL);
    CHECK_STR(rid, "D20261203:abc123def456");
    CHECK(!wc_res_store_parse("", rid, &good, &at) && !wc_res_store_parse(NULL, rid, &good, &at));
    CHECK(!wc_res_store_parse("D20261204:i150 G", rid, &good, &at));            /* torn by a power loss */
    CHECK(!wc_res_store_parse("D20261204:i150 G 17964x", rid, &good, &at));
    CHECK(!wc_res_store_parse("D20261204:i150 X 1796440000", rid, &good, &at));
    CHECK(!wc_res_store_parse("D2026120:i150 G 1796440000", rid, &good, &at));
    CHECK(!wc_res_store_parse("D20261204:abc123def4567 G 1", rid, &good, &at));
    CHECK(!wc_res_store_parse("D20261204:I150 G 1", rid, &good, &at));
    CHECK(!wc_res_store_parse("D20261204:i150 G 1D20261204:i151 G 2", rid, &good, &at)); /* two lines run together */

    /* the line to the Mac, and the RESEND crc == zlib over the lines joined with \n (Python made CV_RES_CRC) */
    wc_res_wire(wire, sizeof(wire), "D20261204:i150", true, 1796440000LL);
    CHECK_STR(wire, CV_RES[0]);
    CHECK_STR(wire, "rid=D20261204:i150 r=G at=1796440000");
    uint32_t crc = 0;
    CHECK(crc == CV_RES_CRC[0]); /* no results: n=0 crc=00000000 */
    for (unsigned k = 0; k < 3; k++) {
        crc = wc_res_crc_add(crc, k, CV_RES[k]);
        CHECK(crc == CV_RES_CRC[k + 1]);
    }
    /* stored -> parsed -> wire is the same text */
    wc_res_store_line(buf, sizeof(buf), "D20261203", "abc123def456", true, 1796443600LL);
    CHECK(wc_res_store_parse(buf, rid, &good, &at));
    wc_res_wire(wire, sizeof(wire), rid, good, at);
    CHECK_STR(wire, CV_RES[2]);

    /* RESACK: only n AND crc together let the lines go */
    snprintf(buf, sizeof(buf), "WATCH1 RESACK n=3 crc=%08lx", (unsigned long)CV_RES_CRC[3]);
    CHECK(wc_parse(buf, &ack) == WC_RESACK);
    CHECK(wc_resack_matches(&ack, 3, CV_RES_CRC[3]));
    CHECK(!wc_resack_matches(&ack, 2, CV_RES_CRC[3])); /* wrong n: keep all */
    CHECK(!wc_resack_matches(&ack, 3, CV_RES_CRC[2])); /* wrong crc: keep all */
    CHECK(!wc_resack_matches(&ack, 4, CV_RES_CRC[3]));
    CHECK(!wc_resack_matches(NULL, 3, CV_RES_CRC[3]));
    wc_parse("WATCH1 RESACK n=3 crc=nothex00", &ack); /* malformed: never matches, even all zeros */
    CHECK(!wc_resack_matches(&ack, 0, 0) && !wc_resack_matches(&ack, 3, 0));
    wc_parse("WATCH1 RESULTS", &ack);
    CHECK(!wc_resack_matches(&ack, 0, 0));

    wc_status_tail(buf, sizeof(buf), "D20261204", 12, 5);
    CHECK_STR(buf, " deck=D20261204 left=12 results=5");
    wc_status_tail(buf, sizeof(buf), NULL, 0, 2);
    CHECK_STR(buf, " deck=- left=0 results=2");
}

/* The order the cards come up in when graded as `grades` says ('G' or 'A' per showing). */
static void run_session(wc_session_t *s, const char *grades, char *shown, size_t cap)
{
    size_t n = 0;

    while (*grades != '\0' && wc_session_peek(s, 0) >= 0 && n + 1 < cap) {
        shown[n++] = (char)('a' + wc_session_peek(s, 0));
        wc_session_grade(s, *grades++ == 'G');
    }
    shown[n] = '\0';
}

static void test_session(void)
{
    wc_session_t s;
    char shown[64];

    /* all Good: deck order, left counts down */
    wc_session_init(&s, 5);
    CHECK(s.left == 5 && wc_session_peek(&s, 0) == -1); /* no session open yet */
    wc_session_start(&s);
    CHECK(wc_session_peek(&s, 0) == 0 && wc_session_peek(&s, 1) == 1 && wc_session_peek(&s, 5) == -1);
    run_session(&s, "GGGGG", shown, sizeof(shown));
    CHECK_STR(shown, "abcde");
    CHECK(s.left == 0 && s.len == 0 && wc_session_peek(&s, 0) == -1);
    wc_session_grade(&s, true); /* nothing on screen: nothing happens */
    CHECK(s.left == 0);

    /* Again on the first: it comes back 3 cards later, once */
    wc_session_init(&s, 6);
    wc_session_start(&s);
    run_session(&s, "AGGGGGG", shown, sizeof(shown));
    CHECK_STR(shown, "abcdaef");
    CHECK(s.left == 0);

    /* Again twice on the same card: after its one return it leaves the session but is still left for today */
    wc_session_init(&s, 6);
    wc_session_start(&s);
    run_session(&s, "AGGGAGG", shown, sizeof(shown));
    CHECK_STR(shown, "abcdaef");
    CHECK(s.left == 1 && s.len == 0);
    /* the next session is that card alone */
    wc_session_start(&s);
    CHECK(s.len == 1 && wc_session_peek(&s, 0) == 0);
    run_session(&s, "AG", shown, sizeof(shown)); /* alone: its return is at once */
    CHECK_STR(shown, "aa");
    CHECK(s.left == 0);

    /* fewer than 3 cards behind it: it goes to the end */
    wc_session_init(&s, 3);
    wc_session_start(&s);
    run_session(&s, "AGGG", shown, sizeof(shown));
    CHECK_STR(shown, "abca");
    /* two Agains in a row: each comes back after 3 other cards (a after b c d, b after c d a) */
    wc_session_init(&s, 6);
    wc_session_start(&s);
    run_session(&s, "AAGGGGGG", shown, sizeof(shown));
    CHECK_STR(shown, "abcdabef");
    CHECK(s.left == 0);
    /* left counts only Good */
    wc_session_init(&s, 4);
    wc_session_start(&s);
    wc_session_grade(&s, false);
    CHECK(s.left == 4);
    wc_session_grade(&s, true);
    CHECK(s.left == 3);

    /* Goods remembered across a restart are not shown again; marking twice counts once; out of range is ignored */
    wc_session_init(&s, 5);
    wc_session_mark_done(&s, 1);
    wc_session_mark_done(&s, 1);
    wc_session_mark_done(&s, 3);
    wc_session_mark_done(&s, 9);
    CHECK(s.left == 3);
    wc_session_start(&s);
    run_session(&s, "GGG", shown, sizeof(shown));
    CHECK_STR(shown, "ace");
    CHECK(s.left == 0);

    /* the biggest deck, Again on everything: every card is shown exactly twice, nothing overflows (ASan watches),
     * all are still left; then a fresh session of all Good ends the day */
    wc_session_init(&s, WC_MAX_CARDS + 50);
    CHECK(s.n == WC_MAX_CARDS);
    wc_session_start(&s);
    int showings = 0;
    while (wc_session_peek(&s, 0) >= 0 && showings < 1000) {
        CHECK(s.len <= WC_MAX_CARDS);
        wc_session_grade(&s, false);
        showings++;
    }
    CHECK(showings == 2 * WC_MAX_CARDS && s.left == WC_MAX_CARDS);
    wc_session_start(&s);
    CHECK(s.len == WC_MAX_CARDS);
    for (int i = 0; i < WC_MAX_CARDS; i++) {
        wc_session_grade(&s, true);
    }
    CHECK(s.len == 0 && s.left == 0);
}

static void test_touch(void)
{
    const int W = 410, H = 502, BAND = 402;

    /* front: the top 15% (75 px) is home, everything else flips */
    CHECK(wc_tap_front(205, 0, W, H) == WC_TAP_HOME && wc_tap_front(0, 75, W, H) == WC_TAP_HOME);
    CHECK(wc_tap_front(409, 76, W, H) == WC_TAP_FLIP && wc_tap_front(0, 501, W, H) == WC_TAP_FLIP);
    CHECK(wc_tap_front(205, 251, W, H) == WC_TAP_FLIP && wc_tap_front(30, 450, W, H) == WC_TAP_FLIP);
    CHECK(wc_tap_front(-1, 10, W, H) == WC_TAP_NONE && wc_tap_front(410, 10, W, H) == WC_TAP_NONE &&
          wc_tap_front(10, 502, W, H) == WC_TAP_NONE);

    /* back: top 15% home; the bottom 30% (from y = 352) in two halves; the middle does nothing */
    CHECK(wc_tap_back(205, 10, W, H) == WC_TAP_HOME && wc_tap_back(409, 75, W, H) == WC_TAP_HOME);
    CHECK(wc_tap_back(205, 76, W, H) == WC_TAP_NONE && wc_tap_back(205, 251, W, H) == WC_TAP_NONE &&
          wc_tap_back(0, 351, W, H) == WC_TAP_NONE && wc_tap_back(409, 351, W, H) == WC_TAP_NONE);
    CHECK(wc_tap_back(0, 352, W, H) == WC_TAP_AGAIN && wc_tap_back(204, 501, W, H) == WC_TAP_AGAIN);
    CHECK(wc_tap_back(205, 352, W, H) == WC_TAP_GOOD && wc_tap_back(409, 501, W, H) == WC_TAP_GOOD);
    CHECK(wc_tap_back(205, 502, W, H) == WC_TAP_NONE && wc_tap_back(-5, 400, W, H) == WC_TAP_NONE);
    /* every point of the back is exactly one thing, and the halves are whole halves */
    int again = 0, good = 0;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            wc_tap_t t = wc_tap_back(x, y, W, H);
            again += t == WC_TAP_AGAIN;
            good += t == WC_TAP_GOOD;
            CHECK(t != WC_TAP_FLIP);
        }
    }
    CHECK(again == 205 * 150 && good == 205 * 150);

    /* home: Cards = the right half of the bottom band; Capture's half and everything above still record */
    CHECK(wc_home_cards_zone(205, 402, W, H, BAND) && wc_home_cards_zone(409, 501, W, H, BAND));
    CHECK(!wc_home_cards_zone(204, 450, W, H, BAND) && !wc_home_cards_zone(300, 401, W, H, BAND) &&
          !wc_home_cards_zone(205, 141, W, H, BAND) && !wc_home_cards_zone(410, 450, W, H, BAND) &&
          !wc_home_cards_zone(300, 502, W, H, BAND));
}

static void test_night(void)
{
    CHECK(wc_is_night(true, 21 * 60 + 30) && wc_is_night(true, 23 * 60 + 59) && wc_is_night(true, 0) &&
          wc_is_night(true, 6 * 60 + 59));
    CHECK(!wc_is_night(true, 7 * 60) && !wc_is_night(true, 12 * 60) && !wc_is_night(true, 21 * 60 + 29));
    CHECK(!wc_is_night(false, 0) && !wc_is_night(false, 23 * 60)); /* a clock that is not set is never night */
}

int main(void)
{
    test_a4_to_a8();
    test_bin_header();
    test_names();
    test_base64();
    test_parse_images();
    test_parse_deck();
    test_image_acceptance();
    test_deck_check();
    test_results();
    test_session();
    test_touch();
    test_night();

    printf("%s: %d checks, %d failures\n", s_failures ? "FAIL" : "PASS", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
