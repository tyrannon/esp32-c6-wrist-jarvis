#ifndef FAMILIAR_MDNS_H
#define FAMILIAR_MDNS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Finding the Mac by its name on the local network (docs/WIRELESS_10.md section 4): the one thing multicast DNS is needed for. Pure C, no IDF, no sockets, host-tested: it builds the
 * question ("what is the IPv4 address of my-mac.local?") and reads the answer; the device sends the question to 224.0.0.251:5353 from an ordinary port, and the Mac's mDNS responder
 * answers it directly (RFC 6762 section 6.7: a one-shot query). Anything that is not a well formed answer for exactly that name is ignored: the bytes come from the network.
 */

#define FAMILIAR_MDNS_NAME_MAX 64U               /* the longest host name accepted: exactly what the provisioning record allows (FAMILIAR_WLINK_HOST_MAX; familiar_net.c asserts it) */

/* Does the name end in ".local" (so that it needs mDNS), as opposed to a dotted address? */
bool familiar_mdns_is_local_name(const char *host);

/* "192.168.1.20" -> the four bytes; false for anything that is not exactly four decimal numbers 0..255 (no leading zeros, no extras). */
bool familiar_mdns_parse_ipv4_literal(const char *text, uint8_t ipv4[4]);

/* The question for `host`: type A, class IN. Returns its length, or 0 when the name is empty, too long, or has an empty or oversize label. */
size_t familiar_mdns_build_query(const char *host, uint8_t *out, size_t capacity);

/* Does `packet` answer `host` with an IPv4 address? The name is compared without regard to case; a compressed name is followed (with a bound on the hops); the answer and
 * additional sections are both read. On success the address is written, in order (a.b.c.d), and true is returned. Nothing else is trusted. */
bool familiar_mdns_parse_answer(const uint8_t *packet, size_t length, const char *host, uint8_t ipv4[4]);

#endif
