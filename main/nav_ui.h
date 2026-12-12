#pragma once

#include <stdbool.h>

#include "lvgl.h"
#include "watch_nav.h"

/* 0.6.0: how the navigation looks (n6-sheet.png). Everything is drawn straight into the layer from one object's
 * draw event: no child objects, no fonts or images of its own, so a screen of it costs one small object of heap.
 * Where things sit comes from watch_nav.c. LVGL task only. */

/* The row: three round buttons (dark, a 2 px warm ring, an amber line icon) and the two page dots.
 * (dx, dy) = how far the row is from its place (the slide). cards_live = there are cards to study.
 * 0.6.7: basics = only items allowed by wn_item_shown are drawn and page dots are omitted. */
void navui_row(lv_layer_t *layer, int dx, int dy, bool landscape, int page, bool cards_live, bool basics);

typedef struct {
    bool landscape;
    int w, h;
    int scroll;
    const char *value[WN_SET_COUNT]; /* the small words on a pill's right (NULL = none) */
} navui_settings_t;

/* Settings: its title, the five pills, the chevron. */
void navui_settings(lv_layer_t *layer, const navui_settings_t *s);

#define NAVUI_ABOUT_LINES 4
/* About: its title and four plain lines. */
void navui_about(lv_layer_t *layer, bool landscape, int w, const char *const line[NAVUI_ABOUT_LINES]);

#define NAVUI_PANEL_BG 0x0B0907     /* the growing panel */
#define NAVUI_PANEL_EDGE 0xC8803A
