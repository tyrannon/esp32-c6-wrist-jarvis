#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "watch_cards.h"

/* The flash cards: the deck on flash, today's order, the results file, and the deck/results cable lines.
 *
 * On flash (SPIFFS has no real folders, these are name prefixes):
 *   /spiffs/d/deck.txt   line 1 "<deck name> <folder d|t> <cards>", then one card id per line, in order
 *   /spiffs/<folder>/<id>_<w|r|m>.bin   LVGL 9 bin images (A8)
 *   /spiffs/d/res.txt    one line per grade, kept until the Mac ACKs it
 *   /spiffs/d/done.txt   the ids graded Good in this deck (so a restart does not bring them back)
 * A new deck is written into the folder the live deck does NOT use, and becomes live by rewriting deck.txt (one small
 * file) once it is complete. The old deck's images are deleted afterwards, in the background: a file operation by
 * name costs a scan of the whole 13 MB storage, so moving 3 files per card would take minutes. */

#define DECK_PATH_LEN 40 /* "S:/spiffs/t/<12>_w.bin" */

typedef struct {
    bool have;                  /* a complete deck is on flash */
    char name[WC_NAME_LEN + 1]; /* "" without one */
    unsigned n;                 /* cards in it */
    unsigned left;              /* not yet graded Good today */
    unsigned results;           /* grades waiting for the Mac */
    uint32_t gen;               /* changes whenever the deck is replaced */
} deck_info_t;

typedef struct {
    char w[DECK_PATH_LEN]; /* LVGL paths of the card's three images */
    char r[DECK_PATH_LEN];
    char m[DECK_PATH_LEN];
} deck_card_t;

void deck_init(void);  /* once, before any task uses the functions below */
void deck_start(void); /* once the storage is mounted: loads the deck and starts the background task */

/* ---- the screen's side: RAM only, never waits for flash ---- */
void deck_info(deck_info_t *out);
/* Opens (or goes on with) today's session. false = no deck, or nothing left. */
bool deck_open(void);
/* The card to show now. false = the session is finished. */
bool deck_current(deck_card_t *out);
/* Grades the card on screen and moves on. false = not taken (the background task is behind): try again. */
bool deck_grade(bool good);

/* ---- the cable's side (the link task only) ---- */
void deck_handle(const wc_cmd_t *cmd);
/* About once a second while no line comes: gives up on a transfer that went silent. */
void deck_idle(void);
/* true while a deck transfer is in progress on the cable (any task may ask). */
bool deck_transfer_active(void);
