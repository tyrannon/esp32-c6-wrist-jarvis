#pragma once

/* 0.6.8, "Ask JARVIS from the wrist": every DECISION of the feature, as pure code. No ESP-IDF or LVGL headers: this
 * file also builds on the host (tests/test_ask.c). The glue that owns the tasks, the screen and the speaker is ask.c.
 *
 * The flow: she touches and HOLDS home's core; after WA_HOLD_MS the ask starts (the same capture path as BOOT, the
 * clip carries ask=1 voice=<0|1>); she lets go; the clip is synced at once; the Mac answers with
 *   WATCH1 ANS id=<id> text=<ascii>
 *   WATCH1 AUD id=<id> n=<k> of=<m> crc=<8 hex> <base64 of IMA ADPCM, a fresh state per record>   (m records)
 *   WATCH1 AUDEND id=<id> n=<m> smp=<samples> crc=<8 hex of all the records' bytes>
 * (tools/watch/watch_ask.py is the other side; the id is the clip's own name, see wa_ask_id). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- the gesture: the core held on home ---- */
#define WA_HOLD_MS 600u      /* the core held this long starts an ask (released sooner: nothing happens at all) */
#define WA_ASK_MAX_MS 28000u /* an ask never reaches the clip's 30 s split: past this it ends, finger or not */

typedef enum {
    WA_G_IDLE = 0, /* no touch of the core */
    WA_G_ARMING,   /* the finger is on the core, not yet WA_HOLD_MS: still nothing */
    WA_G_ASKING,   /* the ask is on: the capture records */
    WA_G_SPENT,    /* this touch is over as a gesture (too long, or what it needed went away): waits for the lift */
} wa_gphase_t;

typedef struct {
    wa_gphase_t phase;
    uint32_t down_at;  /* the touch began */
    uint32_t ask_at;   /* the ask began */
    bool sim_start;    /* a TEST ASK injection (and no real finger) began this touch */
    bool real_seen;    /* a real finger was on the core at some moment of it */
} wa_gest_t;

typedef struct {
    bool real; /* a real finger is down on the core and has not swiped (a hold's shape) */
    bool sim;  /* WATCH1 TEST ASK is holding the core */
    bool ok;   /* home on a lit screen, nothing opening, BOOT not held: an ask may begin */
} wa_gin_t;

void wa_gest_init(wa_gest_t *g);
/* Call every tick with the touch as it is now. Returns true while the ask is on (the capture is to record). */
bool wa_gest_step(wa_gest_t *g, const wa_gin_t *in, uint32_t now);
/* This touch is the injected one and no real finger (or BOOT) came into it: its clip is discarded like TEST PRESS's.
 * Valid from the touch's start until the next touch begins. */
bool wa_gest_test(const wa_gest_t *g);
/* The touch is the core's (arming, asking or spent): home must not treat its lift as a tap. */
bool wa_gest_owns_touch(const wa_gest_t *g);

/* ---- her setting and the gates ---- */
/* The ask clip's voice=: her Settings "Voice replies" is On AND it is not night (21:30..07:00) and not quiet. */
bool wa_voice_flag(bool voice_on, bool night, bool quiet);

typedef struct {
    bool voice_on;  /* Settings */
    bool voice_clip;/* the ask's own voice=1 */
    bool night;     /* the watch's own night rule (21:30..07:00 by the clock) */
    bool quiet;     /* the quiet setting */
    bool mic_open;  /* capture's microphone is open (0.6.6: the speaker never opens beside it) */
    bool hold_on;   /* a hold (BOOT, or the core) is wanted or being finished: a new hold stops the voice at once */
    bool test;      /* WATCH1 TEST PLAY: Settings, night and quiet do not apply (the cable test is for the speaker path) */
} wa_gate_t;
/* All of them: the speaker may open, or go on. */
bool wa_play_ok(const wa_gate_t *g);

/* ---- the ask's id: the clip's own file name on the Mac ("<boot>-<id>-<crc as 8 hex>"), 16 characters at most ---- */
#define WA_ID_MAX 16
void wa_ask_id(uint32_t boot, uint32_t id, uint32_t crc, char out[WA_ID_MAX + 1]);

/* ---- the Mac's lines ---- */
#define WA_TEXT_MAX 340           /* ANS text: a 360 byte line less "WATCH1 ANS id=x text=" */
#define WA_AUD_MAX_RECORDS 1000   /* a 20 s answer is about 613 records of 180 bytes */
#define WA_AUD_B64_MAX 340

typedef enum {
    WA_L_NONE = 0, /* not one of ours */
    WA_L_BAD,      /* ours (ANS / AUD / AUDEND) but malformed: ignored */
    WA_L_ANS,
    WA_L_AUD,
    WA_L_AUDEND,
} wa_line_t;

typedef struct {
    wa_line_t kind;
    char id[WA_ID_MAX + 1];
    char text[WA_TEXT_MAX + 1]; /* ANS: printable ASCII only */
    uint32_t n;                 /* AUD: this record (1-based); AUDEND: how many records there were */
    uint32_t of;                /* AUD: how many records there are */
    uint32_t smp;               /* AUDEND: samples in all */
    uint32_t crc;               /* AUD: the record's CRC-32; AUDEND: the CRC-32 of every record's bytes */
    const char *b64;            /* AUD: the record's base64, inside the line given to wa_parse */
    size_t b64_len;
} wa_msg_t;

/* Always fills *out (zeroed first). The line has no CR/LF. */
wa_line_t wa_parse(const char *line, wa_msg_t *out);

/* ---- the answer on screen: word-wrapped ---- */
/* The text broken into lines of at most `cols` characters (a word longer than a line is cut), separated by '\n', at
 * most max_lines of them (a longer text ends in "..."). Returns the number of lines; out is always NUL-terminated.
 * out needs strlen(text) + max_lines + 4 bytes to be sure of room. */
unsigned wa_wrap(const char *text, unsigned cols, unsigned max_lines, char *out, size_t cap);

/* ---- the session: what she has asked, and what is being waited for ---- */
#define WA_ANS_WAIT_MS 25000u    /* after the sync ends: the answer's line comes within this */
#define WA_AUD_WAIT_MS 30000u    /* after the answer's line: the audio records come within this, up to AUDEND */
#define WA_AUD_FIRST_MS 3000u    /* round 2: ... and the FIRST of them within this (the Mac sends them in one burst right
                                  * after the answer's line); none then = a text-only answer, nothing more is waited for */
#define WA_CARD_MS 30000u        /* the answer card stays this long (or until a tap) */
#define WA_NOANS_MS 5000u        /* "No answer (JARVIS offline?)" */
#define WA_NOSYNC_MS 40000u      /* thinking, nothing syncing and nothing came: give up */
#define WA_THINK_MAX_MS 120000u  /* thinking never lasts longer than this, syncing or not */
#define WA_SETTLE_MAX_MS 10000u  /* after the lift the clip is finished on flash within this, or it is not coming */

typedef enum {
    WA_IDLE = 0,
    WA_HOLDING,  /* the ask is on; after the lift, until the clip is finished (released = true) */
    WA_THINKING, /* the clip is saved: it is going to the Mac and the answer is awaited */
    WA_ANSWER,   /* the answer's text is on screen */
    WA_PLAYING,  /* ... and its voice is playing */
} wa_phase_t;

typedef struct {
    wa_phase_t phase;
    uint32_t since;
    bool released;      /* HOLDING: the finger is up, the clip is being finished */
    bool test;          /* the hold is a TEST ASK (its clip is discarded: nothing is awaited) */
    char id[WA_ID_MAX + 1]; /* the ask awaited ("" = none) */
    bool voice;         /* its clip said voice=1 */
    bool acked;         /* the Mac has the clip */
    bool window;        /* the sync is over and the answer's line is awaited (until window_at + WA_ANS_WAIT_MS) */
    uint32_t window_at;
    uint32_t aud_until; /* ANSWER / PLAYING: the audio's last moment (the answer's time + WA_AUD_WAIT_MS) */
    uint32_t aud_first_until; /* the first record's last moment (the answer's time + WA_AUD_FIRST_MS) */
    bool aud_seen;      /* a record of this answer's audio has come */
    uint32_t card_until;/* ANSWER / PLAYING: the card's last moment */
    bool noans;         /* "No answer" is on screen ... */
    uint32_t noans_until; /* ... until here */
} wa_sess_t;

void wa_sess_init(wa_sess_t *s);
/* The ask began. Whatever was awaited or shown is dropped (a later answer for it is refused). */
void wa_sess_hold_start(wa_sess_t *s, uint32_t now, bool test);
/* The finger lifted (or the ask ran out): the clip is being finished. */
void wa_sess_hold_end(wa_sess_t *s, uint32_t now);
typedef enum { WA_SETTLE_WAIT = 0, WA_SETTLE_THINK, WA_SETTLE_NONE } wa_settle_t;
/* After the lift, every tick: cap_busy = the capture is still listening or writing; clip_saved = an ask clip was saved
 * since the ask began (id = its ask id, voice = its voice= flag). THINK = start waiting for the answer. NONE = no ask
 * clip came out of it (too short, no storage, a test): back to idle. */
wa_settle_t wa_sess_settle(wa_sess_t *s, uint32_t now, bool cap_busy, bool clip_saved, const char *id, bool voice);
/* The Mac ACKed a clip: if it is the awaited one, remember it. */
void wa_sess_acked(wa_sess_t *s, const char *id);
/* A sync ended (done or stopped): if the awaited clip got there, the answer's window opens now. */
void wa_sess_sync_end(wa_sess_t *s, uint32_t now);
/* ANS arrived. true = it is the awaited one: the card shows and the audio's window opens. */
bool wa_sess_ans(wa_sess_t *s, uint32_t now, const char *id);
/* May an AUD record / AUDEND for this id be taken now? (the right ask, an answer is on screen, the window is open) */
bool wa_sess_aud_open(const wa_sess_t *s, uint32_t now, const char *id);
/* Commit only a record accepted by both the session and the stream plan. */
bool wa_sess_aud_accept(wa_sess_t *s, uint32_t now, const char *id, bool stopped, bool ended, bool take);
void wa_sess_aud_note(wa_sess_t *s);
/* The audio is still to be waited for (also what the cable's RX hold and a Wi-Fi session's idle rule ask): an answer is
 * up, the clip said voice=1, and either a record has come (until AUDEND's window, WA_AUD_WAIT_MS) or it is still
 * within WA_AUD_FIRST_MS of the answer's line. */
bool wa_sess_aud_expected(const wa_sess_t *s, uint32_t now);
/* WATCH1 TEST PLAY may start only when no ask is in any phase and no stream is open or playing. */
bool wa_test_play_ok(wa_phase_t phase, bool stream_open, bool playing);
/* The voice started or ended (the player's word). ended with the card's time up: idle. */
void wa_sess_play(wa_sess_t *s, uint32_t now, bool playing);
/* A tap on the card, or BOOT / PWR: the card goes, and with it the voice. */
void wa_sess_dismiss(wa_sess_t *s, uint32_t now);
/* Every tick: the waits that run out. link_busy = a sync or a Wi-Fi session is on. */
void wa_sess_tick(wa_sess_t *s, uint32_t now, bool link_busy);
/* How long a Wi-Fi session must be kept open for the awaited line (0 = no extra: the usual idle rule). */
uint32_t wa_sess_keep_open_ms(const wa_sess_t *s, uint32_t now);

typedef enum { WA_V_NONE = 0, WA_V_THINK, WA_V_ANSWER, WA_V_NOANS } wa_view_t;
wa_view_t wa_sess_view(const wa_sess_t *s);
/* STATE's word: "idle", "holding", "thinking", "answer", "playing" */
const char *wa_phase_word(wa_phase_t phase);
