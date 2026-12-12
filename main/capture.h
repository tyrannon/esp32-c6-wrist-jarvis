#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Hold-to-talk capture: the mic (ES7210 at 11025 Hz) -> Ultron's IMA ADPCM -> one file per clip in the store.
 * An audio task encodes; a writer task owns the files, so a slow flash write never drops samples mid-clip. */

#include <stddef.h>

#include "watch_clip.h"

/* 0.6.4: SHORT (let go before 0.6 s of audio: nothing kept) and LOST (a clip was kept but the mic stopped or audio
 * went missing). With them a hold never ends without either "Got it" or words that say what happened. */
typedef enum {
    CAPTURE_NOTE_NONE = 0,
    CAPTURE_NOTE_FULL,
    CAPTURE_NOTE_MIC,
    CAPTURE_NOTE_STORAGE,
    CAPTURE_NOTE_SHORT,
    CAPTURE_NOTE_LOST,
} capture_note_t;

typedef struct {
    bool listening;         /* the mic is open and a clip is being taken */
    bool busy;              /* listening, or a clip is still being finished on flash */
    uint32_t hold_ms;       /* how long this hold has been listening */
    uint8_t level;          /* voice level 0..255, the last ~50 ms */
    uint32_t saved_seq;     /* +1 for every clip saved */
    uint32_t saved_samples; /* the length of the newest saved clip */
    uint32_t note_seq;      /* +1 for every refusal or failure */
    capture_note_t note;    /* what the newest one was */
    /* 0.6.8: the ask (the core held on home) */
    bool ask;               /* the hold that is listening is an ask (the screen says "Asking JARVIS...") */
    bool saved_ask;         /* the newest saved clip is an ask clip (no "Got it. It's in your notes.") */
    uint32_t ask_saved_seq; /* +1 for every ASK clip saved */
    uint8_t ask_flags;      /* the newest saved ask clip's WATCH_CLIP_F_* */
    uint32_t ask_boot, ask_id, ask_crc; /* its name (the ask's id is made from them) */
} capture_view_t;

bool capture_init(void);
/* true while the screen or BOOT is held: record. false: stop. Safe to call every tick. */
void capture_set_want(bool want);
void capture_get_view(capture_view_t *out);
/* true while the screen or BOOT is held (0.4.0: the radio policy stays off from the first moment of a hold). */
bool capture_wanted(void);
/* 0.6.4: the button's bridged "released" reads in the hold that is on (main task, every tick; wn_btn_t.blips). */
void capture_set_blips(unsigned blips);
/* 0.6.4: the records of the holds after `after_seq`, oldest first, at most `max` (8 are remembered). */
unsigned capture_holds_since(uint32_t after_seq, watch_hold_t *out, unsigned max);
/* 0.6.6: true = silent (night hours 21:30..07:00 or quiet setting): screen alone gives feedback. */
void capture_set_quiet(bool quiet);
/* 0.6.8: the hold that starts NOW is an ask (and wants its answer spoken). Call it BEFORE capture_set_want(true),
 * every tick while the ask is on, and with false once it is over: the hold latches it when it begins. */
void capture_set_ask(bool ask, bool voice);
/* 0.6.8: the microphone is open (the speaker must not open beside it: 0.6.6). */
bool capture_mic_open(void);
/* 0.6.8: the speaker, for the spoken answer (ask.c). begin: false when the microphone is open or wanted, a tone is
 * playing, or the codec will not open; otherwise the speaker is ours (at WATCH_CLIP_RATE, stereo, the sound volume)
 * until end. write: `frames` stereo frames (2 samples each). end: DAC and PA off, the speaker is free again. */
bool capture_spk_begin(void);
bool capture_spk_write(const int16_t *stereo, size_t frames);
void capture_spk_end(void);

/* 0.6.7: live BOOT input state for WATCH1 TEST PRESS (main task, every tick before capture_set_want).
 * sim_injecting is true ONLY while boot_button_held is ORing raw=true for a simulated press; phys_pressed is
 * the raw physical BOOT GPIO. No pending flag outlives the simulated press; any physical press keeps the clip. */
bool capture_boot_down(void); /* raw active-low GPIO only, no debounce or injection */
void capture_set_test_input(bool sim_injecting, bool phys_pressed);
