#pragma once

/* 0.6.3 = Wi-Fi init once + orderly stop, no Wi-Fi on USB, no touch capture, Cards from the row only.
 * 0.6.4 = a hold opens the mic at once (it never waits for the radio), re-opens a mic that stops mid-hold, never
 *         ends without a clip or words on screen, and its record goes to the Mac's device.log at the next sync.
 * 0.6.5 = USB power keeps Wi-Fi off only while the Mac really talks over the cable; a silent cable gets its console
 *         driver set up again; a hung Wi-Fi task restarts the watch; the storage mounts at the idle priority.
 * 0.6.6 = press/release capture sounds (silent at night 21:30..07:00) and DMA-capable LVGL draw buffer check.
 * 0.6.7 = basics first (WATCH_BASICS parks animation/extra faces), dark boot + night-aware ramp, reset reason in
 *         READY and Wi-Fi sync, two-decimal voltage, USB test mode (TEST STATE / TEST PRESS).
 * 0.6.8 = "Ask JARVIS from the wrist": hold home's core 0.6 s and ask (the clip says ask=1 voice=<0|1>, synced at once,
 *         the Mac's ANS card on screen, its AUD voice from the speaker when Settings > Voice replies is On), TEST ASK /
 *         TEST PLAY. */
#define WATCH_FW_VERSION "0.7.0"
