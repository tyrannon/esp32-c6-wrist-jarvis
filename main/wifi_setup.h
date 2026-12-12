#pragma once

#include <stdbool.h>

#include "familiar_wifirec.h"

/* 0.4.0: the watch's Wi-Fi settings and pairing. The record (up to four networks, the Mac's name and port) and the
 * voice block (the Mac's public key, the PSK, the watch's own private key) are the vendored wifi/ code's formats,
 * kept as ONE blob in NVS ("watchnet"/"rec": the record's 639 bytes, a zero, the 104-byte block at 640, as in a
 * Mochi slot). The lines come over the CABLE only. Nothing here logs, prints or echoes a name, a password or a key. */

void wsetup_init(void); /* once, after store_init (NVS is up) */

/* A network, the Mac's address and all three keys are stored: the radio policy may run. */
bool wsetup_paired(void);
/* A copy for one radio session (the caller wipes it). false = not paired. */
bool wsetup_copy(familiar_wifirec_t *out);

/* One "WATCH1 WIFI ..." line from the cable, on the link task. The caller wipes the line afterwards. */
void wsetup_handle_line(const char *line);
/* About once a second on the link task: a half-staged network that went quiet for a minute is wiped from RAM. */
void wsetup_idle(void);
