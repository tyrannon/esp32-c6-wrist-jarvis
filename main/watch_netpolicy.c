#include "watch_netpolicy.h"

#include <string.h>

void wnp_init(wnp_t *p)
{
    memset(p, 0, sizeof(*p));
}

uint32_t wnp_backoff_ms(unsigned failures)
{
    if (failures == 0) {
        failures = 1;
    }
    unsigned shift = failures - 1;
    if (shift >= 5) {
        return WNP_BACKOFF_MAX_MS;
    }
    uint32_t ms = WNP_BACKOFF_MIN_MS << shift;
    return ms > WNP_BACKOFF_MAX_MS ? WNP_BACKOFF_MAX_MS : ms;
}

bool wnp_power_ok(bool usb, bool vbat_known, int vbat_mv)
{
    return usb || !vbat_known || vbat_mv >= WNP_VBAT_FLOOR_MV;
}

bool wnp_cable_is_link(bool usb, uint32_t usb_for_ms, bool line_seen, uint32_t line_ago_ms)
{
    if (!usb) {
        return false;
    }
    return usb_for_ms < WNP_CABLE_GRACE_MS || (line_seen && line_ago_ms < WNP_CABLE_FRESH_MS);
}

bool wnp_cable_heal_due(bool usb, uint32_t quiet_ms, unsigned heals_this_plug)
{
    return usb && quiet_ms >= WNP_HEAL_QUIET_MS && heals_this_plug < WNP_HEAL_MAX;
}

uint32_t wnp_cable_quiet_ms(uint32_t usb_for_ms, bool line_seen, uint32_t line_ago_ms, bool tried, uint32_t try_ago_ms)
{
    uint32_t quiet = usb_for_ms;

    if (line_seen && line_ago_ms < quiet) {
        quiet = line_ago_ms;
    }
    if (tried && try_ago_ms < quiet) {
        quiet = try_ago_ms;
    }
    return quiet;
}

bool wnp_dog_tick(wnp_dog_t *d, uint32_t now_ms, bool task_running, bool stop_wanted)
{
    if (!task_running || !stop_wanted) {
        d->timing = false;
        return false;
    }
    if (!d->timing) {
        d->timing = true;
        d->since = now_ms;
    }
    return (uint32_t)(now_ms - d->since) >= WNP_STUCK_MS;
}

/* The cable is the link: Wi-Fi stays off (0.6.3 asked only "USB power?", which is also true on a charger and on a
 * cable that has stopped answering). */
static bool cable_link(const wnp_in_t *in)
{
    return in->usb && in->cable;
}

static void set_phase(wnp_t *p, wnp_phase_t phase, uint32_t now)
{
    p->phase = phase;
    p->phase_at = now;
}

static wnp_cmd_t fail(wnp_t *p, uint32_t now)
{
    p->failures++;
    p->retry_at = now + wnp_backoff_ms(p->failures);
    set_phase(p, WNP_IDLE, now);
    return WNP_STOP;
}

/* A hold (or the cards) cut the radio short: not a failure. What was waiting is tried again 5 s after things go
 * quiet, even if that hold was too short to save a clip. */
static wnp_cmd_t interrupted(wnp_t *p, uint32_t now)
{
    p->saved_armed = true;
    p->saved_at = now;
    set_phase(p, WNP_IDLE, now);
    return WNP_STOP;
}

static wnp_cmd_t tick_idle(wnp_t *p, const wnp_in_t *in)
{
    uint32_t now = in->now_ms;
    bool work = in->clips > 0 || in->results > 0;
    bool quiet = !in->mic && !in->busy;

    if (p->saved_armed && !quiet) {
        p->saved_at = now; /* the 5 s start when the capture (and its flash write) is over */
    }
    if (p->ask_armed && (uint32_t)(now - p->ask_at) >= WNP_ASK_ARM_MS) {
        p->ask_armed = false; /* the "now" of an ask is not for ever */
    }
    /* While the cable is the link (USB power AND the Mac is talking over it): never start a Wi-Fi sync. */
    if (cable_link(in) || !in->paired || !quiet || !in->radio_down || !wnp_power_ok(in->usb, in->vbat_known, in->vbat_mv)) {
        return WNP_NONE;
    }
    bool boot_due = false;
    if (!p->boot_checked && in->storage_ready) {
        p->boot_checked = true;
        boot_due = work;
    }
    if (p->failures > 0 && (int32_t)(now - p->retry_at) < 0 && !p->ask_armed) {
        if (boot_due) {
            p->saved_armed = true; /* (not reachable at boot; kept so a trigger is never lost) */
        }
        return WNP_NONE;
    }
    bool saved_due = p->saved_armed && ((uint32_t)(now - p->saved_at) >= WNP_SAVED_DELAY_MS || p->ask_armed);
    if (saved_due && !work) {
        p->saved_armed = false; /* the cable already took it */
        p->ask_armed = false;
        saved_due = false;
    }
    bool retry_due = p->failures > 0 && work;

    if (!saved_due && !boot_due && !retry_due) {
        return WNP_NONE;
    }
    p->saved_armed = false;
    p->ask_armed = false;
    set_phase(p, WNP_CONNECTING, now);
    return WNP_START;
}

wnp_cmd_t wnp_tick(wnp_t *p, const wnp_in_t *in)
{
    uint32_t now = in->now_ms;

    if (in->clip_saved) {
        p->saved_armed = true;
        p->saved_at = now;
    }
    if (in->ask_saved) {
        p->saved_armed = true; /* 0.6.8: and due the moment things are quiet */
        p->saved_at = now;
        p->ask_armed = true;
        p->ask_at = now;
    }
    if (p->phase == WNP_IDLE) {
        return tick_idle(p, in);
    }
    /* The radio is on. Whatever else is true, these end it at once. */
    if (in->mic || in->busy) {
        return interrupted(p, now);
    }
    if (cable_link(in)) {
        return interrupted(p, now); /* 0.6.5 review: re-arm, so clips left after a short-lived cable still go out */
    }
    if (!in->paired || !wnp_power_ok(in->usb, in->vbat_known, in->vbat_mv)) {
        set_phase(p, WNP_IDLE, now);
        return WNP_STOP;
    }
    switch (p->phase) {
    case WNP_CONNECTING:
        if (in->linked && !in->ended) {
            set_phase(p, WNP_SESSION, now);
            return WNP_NONE;
        }
        if (in->ended && in->ended_linked) { /* a whole session between two ticks */
            p->failures = 0;
            set_phase(p, WNP_LINGER, now);
            return WNP_NONE;
        }
        if (in->ended || (uint32_t)(now - p->phase_at) >= WNP_CONNECT_MS) {
            return fail(p, now);
        }
        return WNP_NONE;
    case WNP_SESSION:
        if (in->ended) {
            p->failures = 0;
            set_phase(p, WNP_LINGER, now);
            return WNP_NONE;
        }
        if ((uint32_t)(now - p->phase_at) >= WNP_SESSION_MAX_MS) {
            /* 0.6.5: a session that never ends (a Mac that keeps talking, a task that hangs) is cut; what is still
             * waiting is tried again with the backoff, exactly like a session that linked and did not finish. */
            return fail(p, now);
        }
        return WNP_NONE;
    case WNP_LINGER:
        if ((uint32_t)(now - p->phase_at) >= WNP_LINGER_MS) {
            if (in->clips > 0 || in->results > 0) {
                /* DeepSeek 12-04: the session linked but did not finish (no CLIPACK in time, the Mac closed early).
                 * Not a clean success: retry with the backoff, or on battery nothing would ever try again. */
                return fail(p, now);
            }
            set_phase(p, WNP_IDLE, now);
            return WNP_STOP;
        }
        return WNP_NONE;
    default:
        set_phase(p, WNP_IDLE, now);
        return WNP_STOP;
    }
}

/* ---- the gate ---- */

void wnp_gate_mic_ask(wnp_gate_t *g)
{
    g->mic_wants = true;
}

bool wnp_gate_mic_may_open(const wnp_gate_t *g)
{
    return g->mic_wants && !g->radio_on;
}

void wnp_gate_mic_done(wnp_gate_t *g)
{
    g->mic_wants = false;
}

bool wnp_gate_radio_begin(wnp_gate_t *g)
{
    if (g->mic_wants || g->radio_on) {
        return false;
    }
    g->radio_on = true;
    return true;
}

bool wnp_gate_radio_must_stop(const wnp_gate_t *g)
{
    return g->mic_wants;
}

bool wnp_gate_radio_is_on(const wnp_gate_t *g)
{
    return g->radio_on;
}

void wnp_gate_radio_end(wnp_gate_t *g)
{
    g->radio_on = false;
}
