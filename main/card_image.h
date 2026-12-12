#pragma once

/* The card images' decoder for LVGL: an A8 ".bin" file is drawn straight from the file, one pixel row at a time.
 *
 * Why not LVGL's own bin decoder: in LVGL 9.5 it loads a whole A8 file into RAM (lv_bin_decoder.c, decode_alpha_only;
 * its row-by-row get_area refuses A8). A 380 x 200 card image would need 76 KB of the ~47 KB that are free.
 * This decoder is asked first (LVGL tries the newest decoder first) and takes only the files deck.c writes: LVGL's
 * native 12-byte image header saying A8, no flags, stride = width. Per image being drawn it holds one open file and
 * one row of pixels (at most 380 bytes). Everything else still goes to LVGL's decoders. */

/* Call once, with the LVGL lock held, after the display has started. */
void card_image_init(void);
