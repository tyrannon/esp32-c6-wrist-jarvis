#pragma once

/* The watch's own Wi-Fi lines (0.4.0), beside the vendored WIFI BEGIN/PUT/META/COMMIT engine in wifi/ (which is
 * called with the prefix "WATCH1 "). Pure C, no ESP-IDF headers: host-tested in tests/test_net.c.
 * The Mac's pairing script (tools/warden/wifi_setup.py with the watch's prefix) sends, over the CABLE only:
 *   WATCH1 WIFI LINK <host as hex> <port>            -> WATCH1 WIFI LINKED            | WATCH1 WIFI LINK ERR <why>
 *   WATCH1 WIFI PAIR <mac pub 64 hex> <psk 64 hex>   -> WATCH1 WIFI PAIRED <64 hex>   | WATCH1 WIFI PAIR ERR <why>
 *   WATCH1 WIFI FORGET                               -> WATCH1 WIFI FORGOT            | WATCH1 WIFI FORGET ERR <why>
 * Nothing here prints a key; the callers wipe what these functions fill. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WWL_PREFIX "WATCH1 "
#define WWL_HOST_MAX 64
#define WWL_PORT_MIN 1024
#define WWL_KEY_BYTES 32

typedef enum {
    WWL_NOT_WIFI = 0, /* not a "WATCH1 WIFI" line */
    WWL_LINK,         /* host and port filled */
    WWL_LINK_BAD,
    WWL_PAIR,         /* both keys filled */
    WWL_PAIR_BAD,     /* both keys zeroed */
    WWL_FORGET,       /* exactly "WATCH1 WIFI FORGET" */
    WWL_ENGINE,       /* any other WIFI line: the vendored engine's (BEGIN, PUT, META, COMMIT, LIST, FORGET seq=...) */
} wwl_kind_t;

typedef struct {
    wwl_kind_t kind;
    char host[WWL_HOST_MAX + 1]; /* LINK: printable ASCII, no spaces */
    uint16_t port;               /* LINK: 1024..65535 */
    uint8_t mac_pub[WWL_KEY_BYTES];
    uint8_t psk[WWL_KEY_BYTES];
} wwl_cmd_t;

/* Always fills *out (zeroed first); returns out->kind. The line must have no trailing CR/LF. */
wwl_kind_t wwl_parse(const char *line, wwl_cmd_t *out);

/* "WATCH1 WIFI PAIRED <64 hex>"; returns the length (as snprintf). */
int wwl_paired_line(char *buf, size_t len, const uint8_t pub[WWL_KEY_BYTES]);

/* The watch's first record of a session:
 * "WATCH1 HELLO fw=<ver> clips=<n> results=<n> deck=<name|->" (deck NULL or "" = "-"). */
int wwl_hello(char *buf, size_t len, const char *fw, unsigned clips, unsigned results, const char *deck);

/* What a line that came over the Wi-Fi session may do. Everything the cable protocol has, except: */
typedef enum {
    WWL_NET_HANDLE = 0,  /* the one line handler, as on the cable */
    WWL_NET_DECK_REFUSE, /* a deck transfer step that gets an answer: reply "WATCH1 DECKERR wifi" */
    WWL_NET_DROP,        /* the rest of a deck transfer (its data lines), and every WIFI line (cable only): no reply */
    WWL_NET_BYE,         /* "WATCH1 BYE": the Mac is done, end the session now */
} wwl_net_t;

wwl_net_t wwl_net_route(const char *line);
