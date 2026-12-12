#pragma once

/* Pure card code for the watch (0.3.0): the A4 -> A8 image expansion, the deck/results cable lines, the deck
 * completeness check, today's card order (Again comes back 3 later, once) and the touch zones.
 * No ESP-IDF or LVGL headers: this file also builds on the host (tests/). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WC_ID_MAX 12        /* ids are [a-z0-9]{1,12} */
#define WC_NAME_LEN 9       /* a deck name is D<yyyymmdd> */
#define WC_MAX_CARDS 100    /* cards in one deck (the ids and today's order live in RAM) */
#define WC_IMG_MAX_W 380
#define WC_IMG_MAX_H 200
#define WC_DATA_MAX 48      /* raw bytes in one "WATCH1 ID" line */
#define WC_BIN_HEADER_LEN 12
#define WC_REQUEUE_GAP 3    /* an Again card comes back after this many other cards */
#define WC_RID_LEN (WC_NAME_LEN + 1 + WC_ID_MAX) /* "<deck>:<id>" */
#define WC_RES_LINE_MAX 64

bool wc_id_ok(const char *id);
bool wc_deck_name_ok(const char *name);
bool wc_part_ok(char part); /* 'w' the word, 'r' the reading, 'm' the meaning */
/* 0, 1, 2 for w, r, m; -1 otherwise. */
int wc_part_index(char part);

/* ---- images: A4 on the wire (two pixels per byte, HIGH nibble = left pixel, rows padded to a whole byte),
 * A8 on flash (a = nibble * 17) behind LVGL 9's 12-byte image header ---- */
uint32_t wc_a4_bytes(unsigned w, unsigned h); /* ceil(w / 2) * h */

typedef struct {
    uint16_t w;
    uint16_t x; /* the next pixel's column in the current row */
} wc_a4_t;

void wc_a4_reset(wc_a4_t *s, unsigned w);
/* Expands n wire bytes (they may stop anywhere, also mid-row). out needs room for 2 * n. Returns the pixels written. */
size_t wc_a4_expand(wc_a4_t *s, const uint8_t *in, size_t n, uint8_t *out);

/* LVGL 9's lv_image_header_t for an uncompressed A8 image, stride = w (little-endian bit fields). */
void wc_bin_header(uint8_t out[WC_BIN_HEADER_LEN], unsigned w, unsigned h);
/* true only for a header wc_bin_header wrote (A8, no flags, stride = w, in size). */
bool wc_bin_header_parse(const uint8_t in[WC_BIN_HEADER_LEN], unsigned *w, unsigned *h);

/* "<id>_<part>.bin" (the id must be valid). Returns the length. */
int wc_img_name(char *buf, size_t len, const char *id, char part);
bool wc_img_name_parse(const char *name, char id[WC_ID_MAX + 1], char *part);

/* Standard base64 with padding, at most cap bytes out. Returns the byte count, or -1 for anything malformed. */
int wc_b64_decode(const char *in, uint8_t *out, size_t cap);

/* ---- the Mac's lines ---- */
typedef enum {
    WC_NONE = 0,   /* not a cards line */
    WC_DECK_BEGIN, /* WATCH1 DECK BEGIN name=D20261204 n=<cards> */
    WC_IMG,        /* WATCH1 IMG id=<id> part=<w|r|m> w=<px> h=<px> bytes=<n> crc=<8 hex> */
    WC_ID,         /* WATCH1 ID <base64 of up to 48 raw bytes> */
    WC_IMGEND,     /* WATCH1 IMGEND id=<id> part=<p> crc=<8 hex> */
    WC_DECK_END,   /* WATCH1 DECK END name=D20261204 n=<cards> */
    WC_DID,        /* WATCH1 DID <id> */
    WC_DIDEND,     /* WATCH1 DIDEND */
    WC_RESULTS,    /* WATCH1 RESULTS */
    WC_RESACK,     /* WATCH1 RESACK n=<k> crc=<8 hex> */
    WC_BAD,        /* one of the above, malformed or out of bounds: `of` says which */
} wc_kind_t;

typedef struct {
    wc_kind_t kind;
    wc_kind_t of;               /* WC_BAD: the command it tried to be */
    char name[WC_NAME_LEN + 1]; /* DECK BEGIN / END */
    unsigned n;                 /* DECK BEGIN / END: cards. RESACK: lines */
    char id[WC_ID_MAX + 1];     /* IMG, IMGEND, DID ("" when it did not parse) */
    char part;                  /* IMG, IMGEND (0 when it did not parse) */
    unsigned w, h;              /* IMG */
    uint32_t bytes;             /* IMG: raw A4 bytes, always ceil(w / 2) * h */
    uint32_t crc;               /* IMG, IMGEND, RESACK */
    uint8_t data[WC_DATA_MAX];  /* ID */
    uint8_t data_len;           /* ID: 1..48 */
} wc_cmd_t;

/* Trailing CR/LF/spaces are ignored. Always fills *out; returns out->kind. */
wc_kind_t wc_parse(const char *line, wc_cmd_t *out);

/* ---- one image on its way in ---- */
typedef struct {
    char id[WC_ID_MAX + 1];
    char part;
    uint32_t bytes; /* announced */
    uint32_t crc;   /* announced */
    uint32_t got;
    uint32_t crc_run;
    bool failed;
} wc_img_t;

void wc_img_begin(wc_img_t *img, const wc_cmd_t *cmd); /* cmd is a WC_IMG */
/* Counts and CRCs n more raw bytes. false (and the image is failed) when they are more than announced. */
bool wc_img_data(wc_img_t *img, const uint8_t *data, size_t n);
/* The only thing that makes an image good: the IMGEND names this image, every byte came, and all three CRCs agree. */
bool wc_img_end_ok(const wc_img_t *img, const wc_cmd_t *end);

/* ---- is the new deck complete? Only then may it replace the old one. ----
 * parts[i] has bit 0/1/2 set when card i's w/r/m image is there. */
typedef enum { WC_DECK_OK = 0, WC_DECK_COUNT, WC_DECK_DUP, WC_DECK_MISSING } wc_deck_check_t;
wc_deck_check_t wc_deck_check(unsigned n_announced, const char ids[][WC_ID_MAX + 1], unsigned n_ids,
                              const uint8_t *parts, unsigned *bad_index);
const char *wc_deck_check_text(wc_deck_check_t c);

/* ---- results ----
 * On flash:   "<deck>:<id> <A|G> <utc epoch or 0>"
 * To the Mac: "WATCH1 RES rid=<deck>:<id> r=<A|G> at=<epoch>" then "WATCH1 RESEND n=<k> crc=<8 hex>", the CRC-32 of
 * the k lines' text as sent, each without "WATCH1 RES " and joined with "\n". */
int wc_res_store_line(char *buf, size_t len, const char *deck, const char *id, bool good, int64_t at);
bool wc_res_store_parse(const char *line, char rid[WC_RID_LEN + 1], bool *good, int64_t *at);
/* The text after "WATCH1 RES ". */
int wc_res_wire(char *buf, size_t len, const char *rid, bool good, int64_t at);
/* Chains the CRC: index is this line's place (0 first); the "\n" between lines is added here. */
uint32_t wc_res_crc_add(uint32_t crc, unsigned index, const char *wire);
/* Only a RESACK with this n AND this crc lets those n lines go. */
bool wc_resack_matches(const wc_cmd_t *ack, unsigned n, uint32_t crc);

/* " deck=<name|-> left=<n> results=<n>", the end of the STATUS reply (name NULL = no deck). */
int wc_status_tail(char *buf, size_t len, const char *deck, unsigned left, unsigned results);

/* ---- today's order ----
 * The deck order is the due order. Good = done for today. Again = back WC_REQUEUE_GAP cards later, once per
 * session; a second Again leaves this session (the card still counts as left and opens the next session). */
typedef struct {
    uint8_t n;    /* cards in the deck */
    uint8_t len;  /* cards still to show in this session */
    uint8_t left; /* cards not yet graded Good today */
    uint8_t q[WC_MAX_CARDS];
    uint8_t done[(WC_MAX_CARDS + 7) / 8];
    uint8_t again[(WC_MAX_CARDS + 7) / 8];
} wc_session_t;

void wc_session_init(wc_session_t *s, unsigned n);      /* n cards, none done, no session open */
void wc_session_mark_done(wc_session_t *s, unsigned i); /* a Good remembered from before a restart */
void wc_session_start(wc_session_t *s);                 /* a fresh session: every card not yet done, in deck order */
/* The card `ahead` places from the front (0 = the one on screen), or -1. */
int wc_session_peek(const wc_session_t *s, unsigned ahead);
void wc_session_grade(wc_session_t *s, bool good);

/* ---- touch: halves and bands of the screen, nothing small ---- */
typedef enum { WC_TAP_NONE = 0, WC_TAP_HOME, WC_TAP_FLIP, WC_TAP_AGAIN, WC_TAP_GOOD } wc_tap_t;

/* Front: the top 15% goes home, anywhere else flips. */
wc_tap_t wc_tap_front(int x, int y, int w, int h);
/* Back: the top 15% goes home; the bottom 30% is Again (left half) and Good (right half); the rest does nothing. */
wc_tap_t wc_tap_back(int x, int y, int w, int h);
/* Home: the Cards button is the right half of the bottom band (from band_top down). */
bool wc_home_cards_zone(int x, int y, int w, int h, int band_top);

/* ---- night: 21:30 to 07:00 local, and only by a clock that is valid ---- */
bool wc_is_night(bool rtc_valid, int local_min);
