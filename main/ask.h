#pragma once

/* 0.6.8, "Ask JARVIS from the wrist": the glue. The decisions are pure (watch_ask.c, watch_audio.c, host-tested in
 * tests/test_ask.c); this file owns the one session, the ring (16 KB, static, once), the player task and the speaker's
 * hand-over with capture.c.
 *
 * Who calls what:
 *   LVGL task (every 50 ms): ask_gesture_step, ask_tick, ask_get_view, ask_copy_text, ask_dismiss
 *   main task (every 20 ms): ask_want, ask_sim_live, ask_real_down, ask_set_env
 *   link / Wi-Fi task (inside the one line handler, s_proto held): ask_handle_line, ask_clip_acked, ask_sync_end
 *   link task (cable): ask_stream_wants_hold;  Wi-Fi task: ask_keep_open_ms
 *   link task, USB test mode: ask_test_hold, ask_test_play */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "capture.h"
#include "watch_ask.h"
#include "watch_clip.h"

#define ASK_NOANS_TEXT "No answer (JARVIS offline?)"

/* BEFORE build_screen() (0.6.9 r3): the mutex, the session and the ring, so the view timer's ask_tick never takes a
 * lock that does not exist yet (0.6.8/0.6.9 r2 boot-looped on it: assert in xQueueSemaphoreTake). */
void ask_init(void);
/* After capture_init(): the player task (it lends the speaker). */
void ask_start(void);

/* ---- the screen's side (LVGL task) ---- */
/* The core's touch as it is now. Returns true while the ask is on (the capture is to record). Starts and ends the
 * session's hold on the edges. */
bool ask_gesture_step(const wa_gin_t *in, const capture_view_t *cap);
bool ask_gesture_owns_touch(void);
/* Every view tick: the clip's settling after the lift and the waits that run out. link_busy = a sync or a Wi-Fi
 * session is on. */
void ask_tick(const capture_view_t *cap, bool link_busy);
typedef struct {
    wa_view_t view;
    uint32_t text_seq; /* +1 for every new answer text */
} ask_view_t;
void ask_get_view(ask_view_t *out);
void ask_copy_text(char *buf, size_t cap);
/* A tap on the card, or BOOT / PWR: the card goes, and the voice with it. */
void ask_dismiss(void);

/* ---- the main task's side ---- */
bool ask_want(void);       /* the gesture says: record (feed it to wn_capture_want) */
bool ask_sim_live(void);   /* WATCH1 TEST ASK is holding the core (for capture_set_test_input and the gesture) */
bool ask_real_down(void);  /* a real finger is on the core (a real touch means the clip is kept, test or not) */
/* Her Settings and the clock, every tick (atomics): voice on, night by the clock, the quiet setting. */
void ask_set_env(bool voice_on, bool night, bool quiet);
/* An ask is on her mind (holding, thinking, an answer on screen): the screen stays lit like it does for a capture. */
bool ask_attention(void);

/* ---- the lines (cable or Wi-Fi; one at a time under link.c's s_proto) ---- */
/* true = the line was ANS / AUD / AUDEND (handled or dropped); false = not an ask line. */
bool ask_handle_line(const char *line);
/* The Mac ACKed this clip / a sync ended (done or stopped). */
void ask_clip_acked(const watch_clip_hdr_t *hdr);
void ask_sync_end(void);
/* The cable link task: the answer's audio is coming (or may): hold the unread bytes in the USB hardware so the Mac
 * waits for the player instead of overflowing the driver's ring. */
bool ask_stream_wants_hold(void);
/* The Wi-Fi task: > 0 = keep the session open that many more ms for the answer's line or its audio. */
uint32_t ask_keep_open_ms(void);

/* ---- USB test mode ---- */
/* Simulates the core held for ms through the same gesture path. false = busy. */
bool ask_test_hold(uint32_t ms);
/* A built-in 1 s tone through the AUD ring path and the player. false = busy (a hold, the microphone, a voice on). */
bool ask_test_play(void);
/* STATE's ask= word: idle / holding / thinking / answer / playing (playing also for the test tone). */
const char *ask_state_word(void);
