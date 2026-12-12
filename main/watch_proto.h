#pragma once

/* The cable protocol's text: parsing the Mac's lines and building ours. Pure C (host-tested in tests/).
 * 0.6.8 (answers parsed by watch_ask.c):
 *   WATCH1 ANS id=<id> text=<ascii>
 *   WATCH1 AUD id=<id> n=<k> of=<m> crc=<8 hex> <base64>
 *   WATCH1 AUDEND id=<id> n=<m> smp=<samples> crc=<8 hex>
 *   WATCH1 TEST ASK ms=<600..20000>
 *   WATCH1 TEST PLAY
 *   WATCH1 STATE adds voice=<0|1> ask=<idle|holding|thinking|answer|playing> */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "watch_clip.h"

/* The longest line taken from the Mac. 0.5.1: 360 (was 200), for a GLANCE line with every field full (about 330). */
#define WATCH_LINE_MAX 360
#define WATCH_REPLY_MAX 200 /* the longest line the watch builds itself (STATUS, CLIP BEGIN / END) */

#define WATCH_TEST_PRESS_MIN_MS 50u    /* 0.6.7: WATCH1 TEST PRESS bounds */
#define WATCH_TEST_PRESS_MAX_MS 20000u
#define WATCH_TEST_ASK_MIN_MS 600u     /* 0.6.8: WATCH1 TEST ASK bounds (0.6 s is the hold that starts an ask) */
#define WATCH_TEST_ASK_MAX_MS 20000u

typedef enum {
    WP_NONE = 0,    /* not for us, or malformed: ignored */
    WP_TIME,        /* WATCH1 TIME <utc_epoch> <utc_offset_minutes>, both in range */
    WP_TIME_BAD,    /* a TIME line with bad or out-of-range numbers */
    WP_STATUS,      /* WATCH1 STATUS */
    WP_SYNC,        /* WATCH1 SYNC */
    WP_CLIPACK,     /* WARDEN1 CLIPACK <id> <crc as 8 hex> */
    WP_CLIPACK_BAD, /* a CLIPACK line that does not parse: counts as a mismatch */
    WP_TEST_STATE,  /* 0.6.7: WATCH1 TEST STATE (cable only) */
    WP_TEST_PRESS,  /* 0.6.7: WATCH1 TEST PRESS ms=<50..20000> (cable only) */
    WP_TEST_BAD,    /* 0.6.7: malformed WATCH1 TEST ... */
    WP_TEST_ASK,    /* 0.6.8: WATCH1 TEST ASK ms=<600..20000> (cable only): the core held for ms, simulated */
    WP_TEST_PLAY,   /* 0.6.8: WATCH1 TEST PLAY (cable only): a built-in 1 s tone through the answer's audio path */
} wp_kind_t;

typedef struct {
    wp_kind_t kind;
    int64_t epoch;     /* TIME */
    int off_min;       /* TIME */
    uint32_t id;       /* CLIPACK */
    uint32_t crc;      /* CLIPACK */
    uint32_t press_ms; /* TEST PRESS, TEST ASK */
} wp_cmd_t;

/* Trailing CR/LF/spaces are ignored. Always fills *out; returns out->kind. */
wp_kind_t watch_proto_parse(const char *line, wp_cmd_t *out);

/* The only thing that lets a clip be deleted: a parsed CLIPACK with this id AND this crc. */
bool watch_proto_ack_matches(const wp_cmd_t *cmd, uint32_t id, uint32_t crc);

/* Each returns the length (as snprintf) and writes no newline. */
/* 0.6.8: an ask clip (h->flags & WATCH_CLIP_F_ASK) adds " ask=1 voice=<0|1>" after off=; any other clip's line is
 * byte for byte what 0.6.7 sent. */
int watch_proto_begin(char *buf, size_t len, const watch_clip_hdr_t *h);
int watch_proto_end(char *buf, size_t len, uint32_t id, uint32_t crc);
/* vbat_mv < 0 prints "-". */
int watch_proto_status(char *buf, size_t len, unsigned clips, unsigned long free_bytes, bool bat, int vbat_mv,
                       bool rtc_valid, const char *fw);

/* 0.6.4: one hold as one log line's text, numbers only: "hold n=3 end=rel wait=180 listen=4210 reads=181 smp=46336
 * kept=46336 rmax=25 err=0 retry=0 peak=142 blips=0 radio=0 up=5123456". The cable logs it as a warning line; over
 * Wi-Fi it is sent after HELLO with WATCH_HOLD_LINE_PREFIX in front, which the Mac's watch_sync.py already writes to
 * ~/.local/share/watch/device.log (its DEVICE_PROBLEM pattern: a line that starts "W (<n>) "). */
#define WATCH_HOLD_LINE_PREFIX "W (%lu) watch: "
int watch_proto_hold(char *buf, size_t len, const watch_hold_t *h);

/* 0.6.7: maps esp_reset_reason_t integer values (0..15) to a short word, or "unknown". */
const char *watch_proto_reset_word(int reason);
