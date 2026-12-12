#pragma once

#include <stdbool.h>
#include <stdint.h>

/* 0.6.3: the watch's Wi-Fi sync. The radio is OFF unless watch_netpolicy says a sync is due; then ONE short-lived
 * task starts it, joins a saved network, finds the paired Mac, does the vlink (Noise KKpsk0) handshake, sends
 * "WATCH1 HELLO ..." and lets the Mac drive the cable protocol over the session. Then the radio is stopped cleanly
 * (disconnect + stop, waiting for both events); the driver and its STA netif are initialized once per boot and kept
 * across syncs, and only torn down via wnet_release_ram() when the cards need the heap.
 * The radio and the microphone never run together: the capture asks through wnet_mic_claim and waits for the radio
 * to be down. Nothing here logs a network name, a password, a key or an address: states, reasons and counts only. */

void wnet_init(void); /* once, before the capture and the link start */

/* From the main loop, about every 100 ms: runs the policy and starts or stops the radio. */
void wnet_tick(uint32_t now_ms);
/* What the main loop knows: USB power and the battery's voltage (once a second), the cards on screen. */
void wnet_set_power(bool usb, bool vbat_known, int vbat_mv);
/* 0.6.7: boot count, esp_reset_reason(), and cell mV at boot (-1 if unknown), sent once on the next Wi-Fi sync. */
void wnet_set_boot_info(uint32_t boot, int reset_reason, int vbat_mv);
void wnet_set_cards_open(bool open);
/* RAM fallback for the cards: tears down the Wi-Fi driver and netif only when stopped (STA_STOP seen) and idle. */
void wnet_release_ram(void);
/* true while the Wi-Fi driver and STA netif are initialized (holding heap). */
bool wnet_driver_inited(void);
/* true while no Wi-Fi sync or pairing key task is running the radio. */
bool wnet_radio_down(void);

/* true while a session with the Mac is open (the Wi-Fi glyph). */
bool wnet_session_up(void);
/* The pairing changed: forget the backoff and look at the triggers afresh. */
void wnet_settings_changed(void);
/* On the Wi-Fi task, inside a long piece of work (reading a clip from flash): true = a hold, the policy or the heap
 * wants the radio off now. Leave the work as it is (nothing is deleted without an ACK) and return. */
bool wnet_stop_wanted(void);
/* The Wi-Fi sync just had its first clip ACKed in this session: one heap line. */
void wnet_note_clip(void);

/* ---- the microphone's side of the rule (the capture's audio task) ---- */
/* 0.6.4: asks for the air and returns AT ONCE (true): a hold never waits for the radio. A radio that is on is told
 * to stop in the same moment and goes down in its own orderly way beside the open mic; no radio starts until
 * wnet_mic_release(). *radio_was_on (may be NULL) says whether it was on, for the hold's record.
 * (Built with WNET_MIC_WAITS_FOR_RADIO 1 it waits as 0.4.0..0.6.3 did; false = let go while waiting.) */
bool wnet_mic_claim(bool (*still_wanted)(void), bool *radio_was_on);
void wnet_mic_release(void);

/* ---- pairing (the link task, cable only) ---- */
typedef enum { WNET_KEY_OK = 0, WNET_KEY_BUSY, WNET_KEY_RADIO, WNET_KEY_FAILED } wnet_key_t;
/* A fresh X25519 key pair for this watch, made while the radio runs (the hardware RNG is a true source only then):
 * a running session is ended first, the radio is turned on for a moment if it was off, and off again. */
wnet_key_t wnet_make_key(uint8_t priv[32], uint8_t pub[32]);
