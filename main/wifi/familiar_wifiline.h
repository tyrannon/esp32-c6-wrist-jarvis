#ifndef FAMILIAR_WIFILINE_H
#define FAMILIAR_WIFILINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "familiar_wifirec.h"

/*
 * The USB lines that manage the saved Wi-Fi networks (Wi-Fi settings v1, docs/devices/WIFI_SETTINGS.md), parsed, answered and applied by pure code so the whole conversation is host-tested.
 * Same shape as the OCFY1 LINK lines. USB only (the caller refuses them from the network); the lines carry a password as hex, so nothing here logs a value, and no reply ever holds a password
 * or its length. SSIDs are always hex on the wire. Prefix "OCFY1 " (Ultron's tree uses "WARDEN1 " with the same text after it).
 *
 *   OCFY1 WIFI BEGIN seq=N                          stage a network
 *   OCFY1 WIFI PUT seq=N f=<s|p> o=<offset> h=<hex>   a chunk (1..40 bytes) of the ssid or the password, in order
 *   OCFY1 WIFI META seq=N pos=<0..3> fl=<0..3>        its place in the priority list, and flags (bit0 hidden, bit1 open)
 *   OCFY1 WIFI COMMIT seq=N c=<4 hex>                 CRC-16/CCITT-FALSE over ssid_len, ssid, pass_len, pass, pos, flags; saves it (replacing an entry with the same SSID)
 *   OCFY1 WIFI ABORT seq=N
 *   OCFY1 WIFI LIST seq=N                             -> OCFY1 WIFINET seq=N i=<idx> pos=<p> fl=<fl> ssid=<hex> (one per network), then OCFY1 WIFIACK seq=N op=LIST n=<count>
 *   OCFY1 WIFI FORGET seq=N i=<idx|all>               "all" erases the whole sector and proves it blank
 *   OCFY1 WIFI PRIORITY seq=N i=<idx> pos=<0..3>      move that entry to that place
 *   OCFY1 WIFI STATUS seq=N                           -> OCFY1 WIFISTAT seq=N j=<0|1> n=<count> ssid=<hex|-> rssi=<dBm|-> ip=<0|1> r=<reason|-> src=<none|v1|v2>
 *   OCFY1 WIFI SCAN seq=N                             -> OCFY1 WIFIAP seq=N ssid=<hex> rssi=<dBm> ch=<n> open=<0|1> (at most 10), then OCFY1 WIFIACK seq=N op=SCAN n=<k>
 *   replies: OCFY1 WIFIACK seq=N op=<OP> [n=..]   or   OCFY1 WIFINAK seq=N op=<OP> r=<not_started|bad_field|bad_hex|bad_offset|too_long|bad_value|incomplete|bad_crc|full|no_such|busy|store_failed|bad_line|usb_only>
 */
typedef enum {
    FAMILIAR_WIFIOP_NONE = 0,
    FAMILIAR_WIFIOP_BEGIN,
    FAMILIAR_WIFIOP_PUT,
    FAMILIAR_WIFIOP_META,
    FAMILIAR_WIFIOP_COMMIT,
    FAMILIAR_WIFIOP_ABORT,
    FAMILIAR_WIFIOP_LIST,
    FAMILIAR_WIFIOP_FORGET,
    FAMILIAR_WIFIOP_PRIORITY,
    FAMILIAR_WIFIOP_STATUS,
    FAMILIAR_WIFIOP_SCAN,
} familiar_wifiop_t;

typedef struct {
    familiar_wifiop_t op;
    uint32_t seq;
    char field;                       /* PUT: 's' or 'p' */
    unsigned offset;
    const char *hex;                  /* PUT: points into the parsed line */
    size_t hex_length;
    unsigned pos;                     /* META, PRIORITY */
    unsigned flags;                   /* META */
    unsigned crc;                     /* COMMIT */
    unsigned index;                   /* FORGET, PRIORITY */
    bool all;                         /* FORGET i=all */
} familiar_wifiline_t;

typedef enum {
    FAMILIAR_WIFIPARSE_NOT_WIFI = 0,
    FAMILIAR_WIFIPARSE_OK,
    FAMILIAR_WIFIPARSE_BAD,
} familiar_wifiparse_t;

/* True for a line whose verb is exactly WIFI (so the transport policy can route it). */
bool familiar_wifiline_is_wifi(const char *line, const char *prefix);
familiar_wifiparse_t familiar_wifiline_parse(const char *line, const char *prefix, familiar_wifiline_t *out);
const char *familiar_wifiline_op_name(familiar_wifiop_t op);
const char *familiar_wifiline_stage_reason(familiar_wifistage_result_t result);

size_t familiar_wifiline_format_ack(char *out, size_t capacity, const char *prefix, uint32_t seq, familiar_wifiop_t op, int count);        /* count < 0: no n= */
size_t familiar_wifiline_format_nak(char *out, size_t capacity, const char *prefix, uint32_t seq, familiar_wifiop_t op, const char *reason);
size_t familiar_wifiline_format_net(char *out, size_t capacity, const char *prefix, uint32_t seq, unsigned index, const familiar_wifinet_t *net);
size_t familiar_wifiline_format_ap(char *out, size_t capacity, const char *prefix, uint32_t seq, const uint8_t *ssid, size_t ssid_len, int rssi, unsigned channel, bool open);

/* What the engine needs from the world (all but `emit` may be NULL only in tests that do not use that verb). */
typedef struct {
    bool (*load)(void *context, familiar_wifirec_t *out);                   /* false = nothing saved (the engine starts from an empty record) */
    bool (*save)(void *context, const familiar_wifirec_t *rec);
    bool (*forget_all)(void *context);                                      /* erase the sector and prove it blank */
    void (*emit)(void *context, const char *line);
    void *context;
    const char *prefix;
} familiar_wifiline_ops_t;

typedef struct {
    int joined_index;                 /* the saved network the radio is joined to (its place in the list), -1 when not joined */
    bool has_rssi;
    int rssi;
    bool ip;
    const char *reason;               /* why not joined (a short fixed word), or NULL */
    int source;                       /* where the saved networks came from: 0 none, 1 an older single-network record (not yet migrated), 2 a v2 record */
} familiar_wifiline_env_t;

typedef enum {
    FAMILIAR_WIFIEFFECT_NONE = 0,
    FAMILIAR_WIFIEFFECT_CHANGED,      /* the saved networks changed (or were erased): the radio should look again */
    FAMILIAR_WIFIEFFECT_SCAN,         /* the caller must scan, emit the WIFIAP lines and the ACK itself */
} familiar_wifiline_effect_t;

/* Runs one parsed command: staging verbs change only `stage`; COMMIT/FORGET/PRIORITY change the saved record through `ops`; every command is answered through ops->emit. A refused staging step
 * wipes the stage. */
familiar_wifiline_effect_t familiar_wifiline_apply(familiar_wifistage_t *stage, const familiar_wifiline_t *command, const familiar_wifiline_ops_t *ops, const familiar_wifiline_env_t *env);

#endif
