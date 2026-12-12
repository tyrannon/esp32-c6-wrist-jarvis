#include "card_image.h"

#include "lvgl.h"
#include "lvgl_private.h"

#include "watch_cards.h"

_Static_assert(sizeof(lv_image_header_t) == WC_BIN_HEADER_LEN, "the card files carry LVGL's image header");

typedef struct {
    lv_fs_file_t file;
    lv_draw_buf_t *row; /* one row of the part being drawn */
} card_file_t;

static lv_result_t info_cb(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc, lv_image_header_t *header)
{
    uint8_t raw[WC_BIN_HEADER_LEN];
    uint32_t got = 0;
    unsigned w = 0;
    unsigned h = 0;

    LV_UNUSED(decoder);
    if (dsc->src_type != LV_IMAGE_SRC_FILE || lv_strcmp(lv_fs_get_ext(dsc->src), "bin") != 0) {
        return LV_RESULT_INVALID;
    }
    /* dsc->file is open and at 0 (lv_image_decoder.c, image_decoder_get_info). */
    if (lv_fs_read(&dsc->file, raw, sizeof(raw), &got) != LV_FS_RES_OK || got != sizeof(raw) ||
        !wc_bin_header_parse(raw, &w, &h)) {
        return LV_RESULT_INVALID;
    }
    lv_memzero(header, sizeof(*header));
    header->magic = LV_IMAGE_HEADER_MAGIC;
    header->cf = LV_COLOR_FORMAT_A8;
    header->w = w;
    header->h = h;
    header->stride = w;
    return LV_RESULT_OK;
}

static lv_result_t open_cb(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    LV_UNUSED(decoder);
    card_file_t *cf = lv_malloc_zeroed(sizeof(*cf));
    if (cf == NULL) {
        return LV_RESULT_INVALID;
    }
    if (lv_fs_open(&cf->file, dsc->src, LV_FS_MODE_RD) != LV_FS_RES_OK) {
        lv_free(cf);
        return LV_RESULT_INVALID;
    }
    dsc->user_data = cf;
    return LV_RESULT_OK; /* dsc->decoded stays NULL: LVGL then draws through get_area_cb, row by row */
}

/* The contract of lv_draw_image.c (img_decode_and_draw): the first call has decoded_area->y1 == LV_COORD_MIN and
 * gets the first row of full_area; every next call gets the row below; LV_RESULT_INVALID ends it. */
static lv_result_t get_area_cb(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc, const lv_area_t *full_area,
                               lv_area_t *decoded_area)
{
    card_file_t *cf = dsc->user_data;
    int32_t w = lv_area_get_width(full_area);
    uint32_t got = 0;

    LV_UNUSED(decoder);
    if (cf == NULL || w <= 0 || full_area->x1 < 0 || full_area->y1 < 0 || full_area->x2 >= (int32_t)dsc->header.w ||
        full_area->y2 >= (int32_t)dsc->header.h) {
        return LV_RESULT_INVALID;
    }
    if (decoded_area->y1 == LV_COORD_MIN) {
        if (cf->row == NULL) {
            cf->row = lv_draw_buf_create((uint32_t)w, 1, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
        }
        if (cf->row == NULL) {
            return LV_RESULT_INVALID;
        }
        *decoded_area = *full_area;
        decoded_area->y2 = decoded_area->y1;
    } else {
        decoded_area->y1++;
        decoded_area->y2++;
    }
    if (cf->row == NULL || decoded_area->y1 > full_area->y2) {
        return LV_RESULT_INVALID;
    }
    uint32_t at = WC_BIN_HEADER_LEN + (uint32_t)decoded_area->y1 * dsc->header.stride + (uint32_t)full_area->x1;
    if (lv_fs_seek(&cf->file, at, LV_FS_SEEK_SET) != LV_FS_RES_OK ||
        lv_fs_read(&cf->file, cf->row->data, (uint32_t)w, &got) != LV_FS_RES_OK || got != (uint32_t)w) {
        return LV_RESULT_INVALID;
    }
    dsc->decoded = cf->row;
    return LV_RESULT_OK;
}

static void close_cb(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    card_file_t *cf = dsc->user_data;

    LV_UNUSED(decoder);
    if (cf == NULL) {
        return;
    }
    if (cf->row != NULL) {
        lv_draw_buf_destroy(cf->row);
    }
    lv_fs_close(&cf->file);
    lv_free(cf);
    dsc->user_data = NULL;
    dsc->decoded = NULL;
}

void card_image_init(void)
{
    lv_image_decoder_t *decoder = lv_image_decoder_create();

    if (decoder == NULL) {
        return;
    }
    lv_image_decoder_set_info_cb(decoder, info_cb);
    lv_image_decoder_set_open_cb(decoder, open_cb);
    lv_image_decoder_set_get_area_cb(decoder, get_area_cb);
    lv_image_decoder_set_close_cb(decoder, close_cb);
    decoder->name = "CARD_A8";
}
