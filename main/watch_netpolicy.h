#pragma once

/* When the watch's radio may run (0.4.0; 0.6.3: no Wi-Fi on USB). Pure C, no ESP-IDF headers: host-tested in
 * tests/test_net.c.
 *
 * Battery first: the radio is OFF unless there is a reason to sync, and the radio and the microphone never run at
 * the same time.
 *   ON  when paired AND the cable is not the link (0.6.5: USB power alone no longer counts) AND ( a clip was saved: 5 s after the capture went quiet, with something waiting
 *                                            OR at boot (once the storage is ready) when clips or results are waiting )
 *   never while the cable is the link: on USB power with a line from the Mac in the last 2 min (or power just in);
 *   never while recording or while the screen/cable needs the RAM (cards open, a deck coming in);
 *   never when the battery is known to be under 3.5 V and there is no USB power;
 *   give up after 20 s without a session, then wait 1, 2, 4, 8, 16, 30 min (a new clip does not jump that wait);
 *   OFF again 5 s after the session ends.
 * 0.6.8: an ASK clip (the core held on home) does not wait the 5 s and does not wait out a backoff: she is waiting for
 * the answer. Every other rule above still holds (paired, quiet, no cable link, power), and a session that fails is
 * a failure like any other (the backoff starts, the clip stays). */

#include <stdbool.h>
#include <stdint.h>

#define WNP_SAVED_DELAY_MS 5000U
#define WNP_USB_PERIOD_MS (15U * 60U * 1000U)
#define WNP_CONNECT_MS 20000U
#define WNP_LINGER_MS 5000U
#define WNP_BACKOFF_MIN_MS 60000U
#define WNP_BACKOFF_MAX_MS (30U * 60U * 1000U)
#define WNP_VBAT_FLOOR_MV 3500
/* 0.6.5: USB power only stands in for Wi-Fi while the cable really is a link (wnp_cable_is_link). */
#define WNP_CABLE_GRACE_MS 60000U   /* after USB power arrives: this long for the Mac's first line */
#define WNP_CABLE_FRESH_MS 120000U  /* a line from the Mac this recent = the cable is the link (it asks every ~27 s) */
#define WNP_SESSION_MAX_MS (20U * 60U * 1000U) /* no session is longer: the radio goes off and the rest is retried */
#define WNP_ASK_ARM_MS 90000U       /* 0.6.8: an ask clip's "now" is good this long; after it the usual rules */

typedef enum {
    WNP_IDLE = 0,   /* radio off */
    WNP_CONNECTING, /* radio on, no session yet (20 s at most) */
    WNP_SESSION,    /* the Mac is driving the sync */
    WNP_LINGER,     /* the session ended: 5 s more, then off */
} wnp_phase_t;

typedef enum { WNP_NONE = 0, WNP_START, WNP_STOP } wnp_cmd_t;

typedef struct {
    wnp_phase_t phase;
    uint32_t phase_at;
    unsigned failures;  /* attempts in a row that never reached a session */
    uint32_t retry_at;  /* with failures > 0: no attempt before this */
    bool saved_armed;   /* a clip was saved (or a session was cut short by a hold): sync once things are quiet */
    uint32_t saved_at;  /* the last moment things were NOT quiet since it was armed */
    bool boot_checked;  /* the at-boot trigger was looked at */
    bool usb_synced;    /* a USB-power attempt was made */
    uint32_t usb_at;    /* when */
    bool ask_armed;     /* 0.6.8: an ask clip was saved: sync as soon as things are quiet, backoff or not */
    uint32_t ask_at;
} wnp_t;

typedef struct {
    uint32_t now_ms;
    bool paired;        /* a network, the Mac's address and the three keys are stored */
    bool mic;           /* a hold is wanted, the mic is open, or a clip is still being finished on flash */
    bool busy;          /* the cards are on screen or a deck is coming in over the cable: the RAM is theirs */
    bool usb;           /* on USB power */
    bool cable;         /* 0.6.5: the cable is a working link (wnp_cable_is_link); only looked at with usb */
    bool vbat_known;
    int vbat_mv;
    bool storage_ready;
    unsigned clips;     /* waiting for the Mac */
    unsigned results;   /* card grades waiting for the Mac */
    bool clip_saved;    /* edge: a clip was saved since the last tick */
    bool ask_saved;     /* 0.6.8, edge: an ASK clip was saved since the last tick (with clip_saved) */
    bool radio_down;    /* the radio is fully off (the last net task has finished) */
    bool linked;        /* edge: the handshake is done, HELLO went out */
    bool ended;         /* edge: the attempt or the session is over */
    bool ended_linked;  /* with `ended`: it had been a session */
} wnp_in_t;

void wnp_init(wnp_t *p);
/* Call about every 100 ms. START: bring the radio up and try a session. STOP: radio off now. */
wnp_cmd_t wnp_tick(wnp_t *p, const wnp_in_t *in);
/* 1 min after the first failure, doubling, 30 min at most. */
uint32_t wnp_backoff_ms(unsigned failures);
/* false = no radio at all: the battery is known to be under 3.5 V and there is no USB power. */
bool wnp_power_ok(bool usb, bool vbat_known, int vbat_mv);
/* 0.6.5 (12-05: the cable stopped answering for hours, and "never Wi-Fi on USB power" then left 10 clips stuck until
 * a reboot; a wall charger is USB power with no link at all). The cable is the link, and Wi-Fi stays off, only when
 * on USB power AND (the power arrived under WNP_CABLE_GRACE_MS ago OR a whole line from the Mac came over the cable
 * under WNP_CABLE_FRESH_MS ago). line_seen = false: no line since this power arrived. */
bool wnp_cable_is_link(bool usb, uint32_t usb_for_ms, bool line_seen, uint32_t line_ago_ms);
/* 0.6.5, the cable's own watchdog: on USB power with nothing from the Mac for WNP_HEAL_QUIET_MS (since the power
 * arrived, the last line, or the last try), the USB console driver is set up again; at most WNP_HEAL_MAX times per
 * plug-in, so a wall charger costs three tries and then nothing. */
#define WNP_HEAL_QUIET_MS 180000U
#define WNP_HEAL_MAX 3U
bool wnp_cable_heal_due(bool usb, uint32_t quiet_ms, unsigned heals_this_plug);
/* How long the cable has been silent in this plug-in: since the USB power arrived, since the last line that came
 * AFTER it arrived (line_seen = any line since boot), or since the last try in this plug-in, whichever is newest. */
uint32_t wnp_cable_quiet_ms(uint32_t usb_for_ms, bool line_seen, uint32_t line_ago_ms, bool tried, uint32_t try_ago_ms);

/* 0.6.5, the net task's watchdog. Every wait in the net task is a 50 ms slice that looks for "stop", and the orderly
 * radio stop is capped at 2 x 1 s, so a task that is still there WNP_STUCK_MS after it was told to stop is hung
 * (inside the Wi-Fi driver, lwIP or a lock). Nothing can sync again until it is gone: the firmware restarts the
 * watch when that is safe (no hold, no clip being written, no cable sync). Clips are on flash; nothing is lost. */
#define WNP_STUCK_MS 120000U
typedef struct {
    bool timing;    /* the task is running and has been told to stop */
    uint32_t since; /* since when */
} wnp_dog_t;
/* Call every policy tick. true = hung: told to stop at least WNP_STUCK_MS ago and still running. */
bool wnp_dog_tick(wnp_dog_t *d, uint32_t now_ms, bool task_running, bool stop_wanted);

/* ---- the gate between the radio and the microphone ----
 * The firmware calls these inside one critical section each.
 * 0.4.0..0.6.3: the mic's side asked first and then WAITED until the radio said it was off (wnp_gate_mic_may_open).
 * 0.6.4 (design rule 12-05: the mic records from the instant the button goes down, every time, with no wait of
 * any length): the mic asks and opens AT ONCE. What stays a hard rule is the radio's side: it may only START while no
 * mic wants or has the air, and it looks at wnp_gate_radio_must_stop() in every slice of its work, so a session that
 * is running when a hold begins is on its (orderly) way down within one 50 ms slice. The two can overlap only for
 * the length of that orderly stop. wnp_gate_mic_may_open() is kept for the old waiting behaviour (watch_net.c,
 * WNET_MIC_WAITS_FOR_RADIO) and for the tests. */
typedef struct {
    bool mic_wants; /* a hold asked for the mic (it may still be waiting for the radio to go down) */
    bool radio_on;  /* from before esp_wifi_start until after esp_wifi_stop */
} wnp_gate_t;

void wnp_gate_mic_ask(wnp_gate_t *g);                /* the hold begins */
bool wnp_gate_mic_may_open(const wnp_gate_t *g);     /* true only once the radio is off */
void wnp_gate_mic_done(wnp_gate_t *g);               /* the mic is closed again */
bool wnp_gate_radio_begin(wnp_gate_t *g);            /* false: a hold is on, the radio stays off */
bool wnp_gate_radio_must_stop(const wnp_gate_t *g);
bool wnp_gate_radio_is_on(const wnp_gate_t *g);      /* for the hold's record: was the radio on when she pressed */
void wnp_gate_radio_end(wnp_gate_t *g);              /* after the radio is really off */
