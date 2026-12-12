#include "nav_ui.h"

#define C_RING 0xC8803A  /* a button's 2 px warm ring */
#define C_FILL 0x140E09  /* its dark fill */
#define C_ICON 0xF5A742  /* the amber line icons */
#define C_OFF 0x5A4630   /* an icon with nothing behind it (no cards), the dot of the other page */
#define C_PILL 0x1E1712  /* a Settings pill: dark and warm */
#define C_WORD 0xF6E7D0
#define C_SOFT 0xB8A48C
#define C_TITLE 0xD8A868
#define LINE_W 2

/* Is any of (x1, y1)..(x2, y2) in the strip being drawn now? (LVGL draws the screen a few rows at a time.) */
static bool in_clip(const lv_layer_t *layer, int x1, int y1, int x2, int y2)
{
    const lv_area_t *c = &layer->_clip_area;

    return x2 >= c->x1 && x1 <= c->x2 && y2 >= c->y1 && y1 <= c->y2;
}

static void line_w(lv_layer_t *layer, int x1, int y1, int x2, int y2, int width, uint32_t color)
{
    lv_draw_line_dsc_t d;

    lv_draw_line_dsc_init(&d);
    d.p1.x = x1;
    d.p1.y = y1;
    d.p2.x = x2;
    d.p2.y = y2;
    d.color = lv_color_hex(color);
    d.width = width;
    d.round_start = 1;
    d.round_end = 1;
    lv_draw_line(layer, &d);
}

static void line(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t color)
{
    line_w(layer, x1, y1, x2, y2, LINE_W, color);
}

static void arc(lv_layer_t *layer, int cx, int cy, int r, int start, int end, uint32_t color)
{
    lv_draw_arc_dsc_t d;

    lv_draw_arc_dsc_init(&d);
    d.center.x = cx;
    d.center.y = cy;
    d.radius = (uint16_t)r;
    d.start_angle = start;
    d.end_angle = end;
    d.width = LINE_W;
    d.color = lv_color_hex(color);
    d.rounded = 1;
    lv_draw_arc(layer, &d);
}

/* A rounded box: filled (fill_opa), with an edge of edge_w px (0 = none). */
static void box(lv_layer_t *layer, int x, int y, int w, int h, int r, uint32_t fill, lv_opa_t fill_opa, uint32_t edge,
                int edge_w)
{
    lv_draw_rect_dsc_t d;
    lv_area_t a = {.x1 = x, .y1 = y, .x2 = x + w - 1, .y2 = y + h - 1};

    lv_draw_rect_dsc_init(&d);
    d.radius = r;
    d.bg_color = lv_color_hex(fill);
    d.bg_opa = fill_opa;
    d.border_color = lv_color_hex(edge);
    d.border_width = edge_w;
    d.border_opa = edge_w > 0 ? LV_OPA_COVER : LV_OPA_TRANSP;
    lv_draw_rect(layer, &d, &a);
}

static void disc(lv_layer_t *layer, int cx, int cy, int r, uint32_t color)
{
    box(layer, cx - r, cy - r, 2 * r + 1, 2 * r + 1, LV_RADIUS_CIRCLE, color, LV_OPA_COVER, 0, 0);
}

static void ring(lv_layer_t *layer, int cx, int cy, int r, uint32_t color)
{
    box(layer, cx - r, cy - r, 2 * r + 1, 2 * r + 1, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP, color, LINE_W);
}

/* One line of text in (x, y, w): left, centred or right. The text must outlive the draw (a literal or a static). */
static void text(lv_layer_t *layer, const char *str, const lv_font_t *font, uint32_t color, int x, int y, int w,
                 lv_text_align_t align, int letter_space)
{
    lv_draw_label_dsc_t d;
    lv_area_t a = {.x1 = x, .y1 = y, .x2 = x + w - 1, .y2 = y + lv_font_get_line_height(font) - 1};

    lv_draw_label_dsc_init(&d);
    d.text = str;
    d.text_local = 1; /* LVGL keeps its own copy for as long as the draw needs it */
    d.font = font;
    d.color = lv_color_hex(color);
    d.align = align;
    d.letter_space = letter_space;
    lv_draw_label(layer, &d, &a);
}

/* Eight short rays round (cx, cy), from r0 to r1. */
static void rays(lv_layer_t *layer, int cx, int cy, int r0, int r1, uint32_t color)
{
    static const int8_t ux[8] = {100, 71, 0, -71, -100, -71, 0, 71}; /* 100 * cos, sin of 0, 45, ... */
    static const int8_t uy[8] = {0, 71, 100, 71, 0, -71, -100, -71};

    for (int i = 0; i < 8; i++) {
        line(layer, cx + ux[i] * r0 / 100, cy + uy[i] * r0 / 100, cx + ux[i] * r1 / 100, cy + uy[i] * r1 / 100, color);
    }
}

/* ---- the row's six icons, each about 30 px round (cx, cy) ---- */

static void icon_day(lv_layer_t *layer, int cx, int cy, uint32_t c)
{
    arc(layer, cx, cy + 5, 11, 185, 355, c);          /* the day's arc */
    line(layer, cx - 14, cy + 6, cx + 14, cy + 6, c); /* the horizon */
}

static void icon_cards(lv_layer_t *layer, int cx, int cy, uint32_t c)
{
    box(layer, cx - 14, cy - 11, 23, 17, 4, 0, LV_OPA_TRANSP, c, LINE_W);  /* the card behind */
    box(layer, cx - 9, cy - 6, 23, 17, 4, C_FILL, LV_OPA_COVER, c, LINE_W); /* the card in front, over it */
}

static void icon_glance(lv_layer_t *layer, int cx, int cy, uint32_t c)
{
    line(layer, cx - 13, cy - 8, cx + 13, cy - 8, c);
    line(layer, cx - 13, cy, cx + 13, cy, c);
    line(layer, cx - 13, cy + 8, cx + 3, cy + 8, c);
}

static void icon_sun(lv_layer_t *layer, int cx, int cy, uint32_t c)
{
    disc(layer, cx, cy, 6, c);
    rays(layer, cx, cy, 10, 14, c);
}

static void icon_crew(lv_layer_t *layer, int cx, int cy, uint32_t c)
{
    ring(layer, cx, cy, 12, c);
    disc(layer, cx, cy, 2, c);
    disc(layer, cx, cy - 12, 4, c); /* three of the crew on their ring */
    disc(layer, cx + 10, cy + 6, 4, c);
    disc(layer, cx - 10, cy + 6, 4, c);
}

static void icon_settings(lv_layer_t *layer, int cx, int cy, uint32_t c)
{
    static const int8_t knob[3] = {5, -6, 3};

    for (int i = 0; i < 3; i++) {
        int y = cy - 9 + 9 * i;

        line(layer, cx - 13, y, cx + 13, y, c);
        box(layer, cx + knob[i] - 4, y - 4, 9, 9, LV_RADIUS_CIRCLE, C_FILL, LV_OPA_COVER, c, LINE_W);
    }
}

void navui_row(lv_layer_t *layer, int dx, int dy, bool landscape, int page, bool cards_live, bool basics)
{
    wn_rect_t r;
    int cx, cy;

    for (int i = 0; i < WN_ROW_BTNS; i++) {
        wn_item_t item = wn_row_slot(basics, page, i);
        if (!wn_item_shown(basics, item)) {
            continue; /* 0.6.7: never draw a dead button */
        }
        wn_row_button(landscape, i, &r);
        r.x += dx;
        r.y += dy;
        if (!in_clip(layer, r.x, r.y, r.x + r.w, r.y + r.h)) {
            continue;
        }
        box(layer, r.x, r.y, r.w, r.h, LV_RADIUS_CIRCLE, C_FILL, LV_OPA_COVER, C_RING, LINE_W);
        cx = r.x + r.w / 2;
        cy = r.y + r.h / 2;
        switch (item) {
        case WN_ITEM_DAY:
            icon_day(layer, cx, cy, C_ICON);
            break;
        case WN_ITEM_CARDS:
            icon_cards(layer, cx, cy, cards_live ? C_ICON : C_OFF);
            break;
        case WN_ITEM_GLANCE:
            icon_glance(layer, cx, cy, C_ICON);
            break;
        case WN_ITEM_SUN:
            icon_sun(layer, cx, cy, C_ICON);
            break;
        case WN_ITEM_CREW:
            icon_crew(layer, cx, cy, C_ICON);
            break;
        default:
            icon_settings(layer, cx, cy, C_ICON);
            break;
        }
    }
    if (!basics) {
        for (int p = 0; p < WN_ROW_PAGES; p++) {
            wn_row_dot(landscape, p, &cx, &cy);
            if (in_clip(layer, cx + dx - 4, cy + dy - 4, cx + dx + 4, cy + dy + 4)) {
                disc(layer, cx + dx, cy + dy, 3, p == page ? C_ICON : C_OFF);
            }
        }
    }
}

/* ---- Settings' five icons, each about 22 px round (cx, cy) ---- */

static void icon_turn(lv_layer_t *layer, int cx, int cy)
{
    box(layer, cx - 4, cy - 8, 12, 18, 3, 0, LV_OPA_TRANSP, C_ICON, LINE_W); /* the screen */
    arc(layer, cx - 3, cy - 5, 8, 180, 262, C_ICON);                         /* turning */
}

static void icon_bright(lv_layer_t *layer, int cx, int cy)
{
    ring(layer, cx, cy, 5, C_ICON);
    rays(layer, cx, cy, 9, 12, C_ICON);
}

/* 0.6.8: a small speaker with two waves */
static void icon_voice(lv_layer_t *layer, int cx, int cy)
{
    box(layer, cx - 11, cy - 4, 6, 9, 1, C_ICON, LV_OPA_COVER, 0, 0);          /* the speaker's back */
    line(layer, cx - 6, cy - 4, cx, cy - 9, C_ICON);                             /* its cone */
    line(layer, cx - 6, cy + 4, cx, cy + 9, C_ICON);
    line(layer, cx, cy - 9, cx, cy + 9, C_ICON);
    arc(layer, cx + 1, cy, 7, 320, 40, C_ICON);                                  /* the waves */
    arc(layer, cx + 1, cy, 12, 320, 40, C_ICON);
}

static void icon_wifi(lv_layer_t *layer, int cx, int cy)
{
    for (int r = 6; r <= 16; r += 5) {
        arc(layer, cx, cy + 8, r, 225, 315, C_ICON);
    }
    disc(layer, cx, cy + 7, 1, C_ICON);
}

static void icon_night(lv_layer_t *layer, int cx, int cy)
{
    arc(layer, cx, cy, 10, 350, 280, C_ICON);       /* the moon's back, */
    arc(layer, cx + 5, cy - 5, 6, 44, 226, C_ICON); /* and the bite out of it */
}

static void icon_about(lv_layer_t *layer, int cx, int cy)
{
    ring(layer, cx, cy, 10, C_ICON);
    disc(layer, cx, cy - 5, 1, C_ICON);
    line(layer, cx, cy - 1, cx, cy + 5, C_ICON);
}

static void chevron(lv_layer_t *layer, int cx, int cy)
{
    line(layer, cx - 6, cy - 3, cx, cy + 3, C_SOFT);
    line(layer, cx, cy + 3, cx + 6, cy - 3, C_SOFT);
}

static void title(lv_layer_t *layer, const char *str, int w, int cy)
{
    const lv_font_t *font = &lv_font_montserrat_14;

    /* tracked caps; the last letter's space is taken back so the word sits in the middle */
    text(layer, str, font, C_TITLE, 2, cy - lv_font_get_line_height(font) / 2, w, LV_TEXT_ALIGN_CENTER, 4);
}

/* A soft round close button on the title row: the visible way out of Settings and About. */
static void close_mark(lv_layer_t *layer, int cx, int cy)
{
    if (!in_clip(layer, cx - 22, cy - 22, cx + 22, cy + 22)) {
        return;
    }
    box(layer, cx - 22, cy - 22, 44, 44, LV_RADIUS_CIRCLE, C_PILL, LV_OPA_COVER, 0, 0);
    line_w(layer, cx - 6, cy - 6, cx + 6, cy + 6, 3, C_SOFT);
    line_w(layer, cx - 6, cy + 6, cx + 6, cy - 6, 3, C_SOFT);
}

void navui_settings(lv_layer_t *layer, const navui_settings_t *s)
{
    const wn_settings_geo_t *g = wn_settings_geo(s->landscape);
    const lv_font_t *word = &lv_font_montserrat_20;
    const lv_font_t *small = &lv_font_montserrat_14;

    if (in_clip(layer, 0, g->title_cy - s->scroll - 12, s->w, g->title_cy - s->scroll + 12)) {
        title(layer, "SETTINGS", s->w, g->title_cy - s->scroll);
    }
    close_mark(layer, g->close_cx, g->title_cy - s->scroll);
    for (int row = 0; row < WN_SET_COUNT; row++) {
        int y = g->pill_y + row * g->pitch - s->scroll;
        int cx = g->pill_x + g->icon_dx;
        int cy = y + g->pill_h / 2;

        if (!in_clip(layer, g->pill_x, y, g->pill_x + g->pill_w, y + g->pill_h)) {
            continue;
        }
        box(layer, g->pill_x, y, g->pill_w, g->pill_h, LV_RADIUS_CIRCLE, C_PILL, LV_OPA_COVER, 0, 0);
        switch (row) {
        case WN_SET_TURN:
            icon_turn(layer, cx, cy);
            break;
        case WN_SET_BRIGHT:
            icon_bright(layer, cx, cy);
            break;
        case WN_SET_VOICE:
            icon_voice(layer, cx, cy);
            break;
        case WN_SET_WIFI:
            icon_wifi(layer, cx, cy);
            break;
        case WN_SET_NIGHT:
            icon_night(layer, cx, cy);
            break;
        default:
            icon_about(layer, cx, cy);
            break;
        }
        text(layer, wn_settings_name(row), word, C_WORD, g->pill_x + g->text_dx, cy - lv_font_get_line_height(word) / 2,
             g->pill_w - g->text_dx - 20, LV_TEXT_ALIGN_LEFT, 0);
        if (s->value[row] != NULL && s->value[row][0] != '\0') {
            int x = g->pill_x + g->text_dx + 60; /* right of the shortest word; the words never meet */

            text(layer, s->value[row], small, C_SOFT, x, cy - lv_font_get_line_height(small) / 2,
                 g->pill_x + g->pill_w - 24 - x, LV_TEXT_ALIGN_RIGHT, 0);
        }
    }
    /* the small chevron: there may be more below; it goes when the list is at its end and cannot move. 0.6.8: six pills
     * fill its place (the last one is cut by the screen's edge, which says "more" better), so it only shows in free room. */
    if (in_clip(layer, s->w / 2 - 8, g->chevron_cy - 5, s->w / 2 + 8, g->chevron_cy + 5) &&
        g->pill_y + (WN_SET_COUNT - 1) * g->pitch + g->pill_h - s->scroll < g->chevron_cy - 5 &&
        (wn_settings_max_scroll(s->landscape, s->h) == 0 || s->scroll < wn_settings_max_scroll(s->landscape, s->h))) {
        chevron(layer, s->w / 2, g->chevron_cy);
    }
}

void navui_about(lv_layer_t *layer, bool landscape, int w, const char *const about[NAVUI_ABOUT_LINES])
{
    const wn_settings_geo_t *g = wn_settings_geo(landscape);
    const lv_font_t *font = &lv_font_montserrat_20;
    int top = g->pill_y + (landscape ? 24 : 40);
    int pitch = landscape ? 56 : 76;

    if (in_clip(layer, 0, g->title_cy - 12, w, g->title_cy + 12)) {
        title(layer, "ABOUT", w, g->title_cy);
    }
    close_mark(layer, g->close_cx, g->title_cy);
    for (int i = 0; i < NAVUI_ABOUT_LINES; i++) {
        int y = top + i * pitch;

        if (about[i] != NULL && in_clip(layer, 0, y, w, y + lv_font_get_line_height(font))) {
            text(layer, about[i], font, i == 0 ? C_WORD : C_SOFT, 20, y, w - 40, LV_TEXT_ALIGN_CENTER, 0);
        }
    }
}
