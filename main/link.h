#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The cable protocol task: WATCH1 TIME / STATUS / SYNC from the Mac over USB-Serial-JTAG. */
void link_start(void);

/* 0.4.0: the ONE line handler, for both transports. The cable's link task calls it with wifi = false; the Wi-Fi
 * session's task calls it with wifi = true for each line the Mac sends over the session. Replies go back on the
 * transport of the calling task (console.h). A deck transfer or a settings line is never taken from Wi-Fi. */
void link_handle_line(const char *line, bool wifi);

/* A sync is running: the 60 s heartbeat is skipped, the screen shows "syncing i/n". */
bool link_sync_active(void);
void link_sync_progress(unsigned *index, unsigned *total);

/* true once after each WATCH1 TIME that set the clock (the charge window must be looked at again). */
bool link_take_time_changed(void);

/* ---- 0.6.5: is the cable a link? ----
 * 12-05: from 16:15 until the 20:24 reboot the Mac got no byte from the plugged-in watch, and 0.6.3's "never Wi-Fi on
 * USB power" then kept 10 clips on it. Now the watch knows whether the Mac is really talking over the cable. */
/* The main loop, once a second: on USB power or not (AXP 00H bit 5). */
void link_set_usb(bool usb);
/* true = on USB power and the Mac is talking over the cable (a line in the last 2 min, or power arrived under a
 * minute ago): Wi-Fi stays off. false on battery, on a charger, and on a cable that has gone silent. */
bool link_cable_is_link(void);
/* For the Mac's log (sent over Wi-Fi): how often the USB console driver was set up again since boot, and how long
 * ago the cable's last line came (false = none since boot). */
unsigned link_heals(void);
bool link_cable_line_ago(uint32_t *ago_ms);

/* ---- 0.6.7: USB-only test mode (implemented in main.c; atomics only, never calls LVGL) ---- */
typedef struct {
    int view;
    int face;
    int bright;
    bool night;
    int reset_reason;
    unsigned frames5s;
    const char *screen; /* "on", "dim", or "off" */
    bool voice;         /* 0.6.8: Settings "Voice replies" */
    const char *ask;    /* 0.6.8: idle / holding / thinking / answer / playing */
} watch_test_state_t;

void watch_get_test_state(watch_test_state_t *out);
/* Simulates a BOOT hold for ms (50..20000), discarded on watch. false = busy (real press down or clip saving). */
bool watch_test_press(uint32_t ms);
/* 0.6.8: simulates the core held on home for ms (600..20000) through the same gesture path (its clip is discarded
 * like TEST PRESS's, and a real touch or BOOT during it keeps it). false = busy, or home is not on a lit screen. */
bool watch_test_ask(uint32_t ms);
/* 0.6.8: plays a built-in 1 s tone through the answer's audio ring and player. false = busy. */
bool watch_test_play(void);
