#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The wireless link's settings, as one small versioned, checksummed record (like the prefs): which Wi-Fi network, the Mac's name and port, and the pairing secret. Pure C, no IDF, host-tested.
 * The NVS backend (familiar_wlink_store.c) only moves the bytes; every rule about what a stored or provisioned value may be lives here, so a missing, truncated, corrupt or future
 * record can only ever mean "not provisioned" and never a surprising network connection.
 *
 * The settings reach the device ONLY over USB, in a few short protocol lines (docs/WIRELESS_10.md section 4): a BEGIN, a PUT of each field in chunks (as hex, so any byte is safe on a
 * text line), the port, and a COMMIT that carries a checksum of everything staged. Nothing is saved until the commit's checksum and every rule below hold. Nothing here ever logs or prints
 * a value: the password and the secret are not even in the replies (a status says only whether the device is provisioned).
 */

#define FAMILIAR_WLINK_SSID_MAX 32U
#define FAMILIAR_WLINK_PASS_MIN 8U
#define FAMILIAR_WLINK_PASS_MAX 63U
#define FAMILIAR_WLINK_HOST_MAX 64U
#define FAMILIAR_WLINK_PORT_MIN 1024U
#define FAMILIAR_WLINK_KEY_BYTES 32U
#define FAMILIAR_WLINK_BLOB_BYTES 208U
#define FAMILIAR_WLINK_VERSION 1U
#define FAMILIAR_WLINK_CHUNK_MAX 40U            /* bytes per PUT (80 hex digits), so a line stays well inside the 128 a line may have */

typedef struct {
    uint8_t ssid[FAMILIAR_WLINK_SSID_MAX];
    uint8_t ssid_len;
    char pass[FAMILIAR_WLINK_PASS_MAX + 1U];    /* printable ASCII, NUL ended */
    char host[FAMILIAR_WLINK_HOST_MAX + 1U];    /* a lower-case name or address, NUL ended ("some-mac.local") */
    uint16_t port;
    uint8_t key[FAMILIAR_WLINK_KEY_BYTES];
} familiar_wlink_config_t;

typedef enum {
    FAMILIAR_WLINK_OK = 0,
    FAMILIAR_WLINK_ABSENT,           /* nothing stored: not provisioned, which is not an error */
    FAMILIAR_WLINK_BAD_SIZE,
    FAMILIAR_WLINK_BAD_MAGIC,
    FAMILIAR_WLINK_BAD_VERSION,
    FAMILIAR_WLINK_BAD_CRC,
    FAMILIAR_WLINK_BAD_VALUE,        /* a record that checks out but holds a value no provisioning could have made */
} familiar_wlink_status_t;

/* Whether `config` is something that may be saved and used (every field within its rules). */
bool familiar_wlink_valid(const familiar_wlink_config_t *config);

size_t familiar_wlink_encode(const familiar_wlink_config_t *config, uint8_t *out, size_t capacity);
/* On anything but FAMILIAR_WLINK_OK, `out` is cleared (and so never usable). */
familiar_wlink_status_t familiar_wlink_decode(const uint8_t *blob, size_t length, familiar_wlink_config_t *out);
const char *familiar_wlink_status_name(familiar_wlink_status_t status);

/* ------------------------------------------------------------------------------------------ provisioning */

typedef enum {
    FAMILIAR_WLINK_FIELD_SSID = 0,
    FAMILIAR_WLINK_FIELD_PASS,
    FAMILIAR_WLINK_FIELD_HOST,
    FAMILIAR_WLINK_FIELD_KEY,
} familiar_wlink_field_t;

typedef enum {
    FAMILIAR_WLINK_STAGE_OK = 0,
    FAMILIAR_WLINK_STAGE_NOT_STARTED,   /* a PUT or a COMMIT with no BEGIN before it */
    FAMILIAR_WLINK_STAGE_BAD_FIELD,
    FAMILIAR_WLINK_STAGE_BAD_HEX,
    FAMILIAR_WLINK_STAGE_BAD_OFFSET,    /* chunks must arrive in order, with no gap and no overlap */
    FAMILIAR_WLINK_STAGE_TOO_LONG,
    FAMILIAR_WLINK_STAGE_BAD_VALUE,     /* a port or a field that breaks its rule */
    FAMILIAR_WLINK_STAGE_INCOMPLETE,    /* a COMMIT before every field is staged */
    FAMILIAR_WLINK_STAGE_BAD_CRC,       /* the commit's checksum does not match what was staged */
} familiar_wlink_stage_result_t;

#define FAMILIAR_WLINK_STAGE_IDLE_MS 60000U       /* a provisioning that has been quiet this long is forgotten: partial secrets never wait around in RAM */

typedef struct {
    bool begun;
    familiar_wlink_config_t config;
    uint8_t have;                       /* a bit per familiar_wlink_field_t that has at least one chunk, plus bit 4 for the port */
    uint8_t length[4];                  /* bytes staged so far in each field */
} familiar_wlink_stage_t;

/* Whether a staged provisioning that was last touched at `last_ms` has been idle too long at `now_ms` (false when nothing is staged or the clock went backwards). */
bool familiar_wlink_stage_expired(const familiar_wlink_stage_t *stage, uint64_t last_ms, uint64_t now_ms);

void familiar_wlink_stage_begin(familiar_wlink_stage_t *stage);
/* One chunk of a field at its offset: `hex` is `hex_length` digits (lower case), 1..FAMILIAR_WLINK_CHUNK_MAX bytes. */
familiar_wlink_stage_result_t familiar_wlink_stage_put(familiar_wlink_stage_t *stage, familiar_wlink_field_t field, unsigned offset, const char *hex, size_t hex_length);
familiar_wlink_stage_result_t familiar_wlink_stage_port(familiar_wlink_stage_t *stage, unsigned port);
/* The checksum the provisioning tool sends with COMMIT, over the canonical form of the staged settings (see the function in familiar_wlink.c). */
uint16_t familiar_wlink_stage_crc(const familiar_wlink_config_t *config);
/* Checks everything and, when all of it holds, hands back the finished settings (and clears the stage: a secret must not linger in RAM). */
familiar_wlink_stage_result_t familiar_wlink_stage_commit(familiar_wlink_stage_t *stage, unsigned crc, familiar_wlink_config_t *out);
void familiar_wlink_stage_clear(familiar_wlink_stage_t *stage);

/* ------------------------------------------------------------------------------------------ the USB lines */

/*
 *   OCFY1 LINK BEGIN  seq=N
 *   OCFY1 LINK PUT    seq=N f=<s ssid | p password | h host | k key> o=<offset> h=<hex>
 *   OCFY1 LINK PORT   seq=N n=<port>
 *   OCFY1 LINK COMMIT seq=N c=<4 hex digits: familiar_wlink_stage_crc of what was staged>
 *   OCFY1 LINK ABORT  seq=N
 *   OCFY1 LINK FORGET seq=N          erases the stored settings
 *   OCFY1 LINK STATUS seq=N          says only whether the device is provisioned, and where it would keep the settings
 * and the device answers each with  OCFY1 LINKACK seq=N op=<OP>   or   OCFY1 LINKNAK seq=N op=<OP> r=<reason>   (STATUS: OCFY1 LINKSTAT seq=N p=<0|1> s=<link state> st=<part|none>; firmware that predates the partition sends no st).
 * These lines are handled before anything else sees them, only when they arrive over USB, and are never logged, echoed or counted. A refused step wipes what was staged, and so does a minute of
 * silence (checked when the next USB provisioning line arrives; RAM is only certainly clean after a reboot).
 */
typedef enum {
    FAMILIAR_WLINK_OP_NONE = 0,
    FAMILIAR_WLINK_OP_BEGIN,
    FAMILIAR_WLINK_OP_PUT,
    FAMILIAR_WLINK_OP_PORT,
    FAMILIAR_WLINK_OP_COMMIT,
    FAMILIAR_WLINK_OP_ABORT,
    FAMILIAR_WLINK_OP_FORGET,
    FAMILIAR_WLINK_OP_STATUS,
} familiar_wlink_op_t;

typedef struct {
    familiar_wlink_op_t op;
    uint32_t seq;
    familiar_wlink_field_t field;
    unsigned offset;
    const char *hex;                  /* PUT: points into the line that was parsed (valid while that line is) */
    size_t hex_length;
    unsigned number;                  /* PORT: the port; COMMIT: the checksum */
} familiar_wlink_command_t;

typedef enum {
    FAMILIAR_WLINK_PARSE_NOT_LINK = 0,   /* not one of these lines: someone else's */
    FAMILIAR_WLINK_PARSE_OK,
    FAMILIAR_WLINK_PARSE_BAD,            /* it is a LINK line but not a lawful one */
} familiar_wlink_parse_result_t;

familiar_wlink_parse_result_t familiar_wlink_parse(const char *line, familiar_wlink_command_t *out);
const char *familiar_wlink_op_name(familiar_wlink_op_t op);
const char *familiar_wlink_stage_reason(familiar_wlink_stage_result_t result);

/* Runs one parsed command against the stage. BEGIN/PUT/PORT/ABORT only change the stage; COMMIT, when it succeeds, fills `committed` (the caller saves it); FORGET and STATUS are the caller's. */
familiar_wlink_stage_result_t familiar_wlink_apply(familiar_wlink_stage_t *stage, const familiar_wlink_command_t *command, familiar_wlink_config_t *committed, bool *did_commit);

size_t familiar_wlink_format_ack(char *out, size_t capacity, uint32_t seq, familiar_wlink_op_t op);
size_t familiar_wlink_format_nak(char *out, size_t capacity, uint32_t seq, familiar_wlink_op_t op, const char *reason);
/* "OCFY1 LINKSTAT seq=N p=<provisioned> s=<link state> st=<where the settings are kept>": st=part when this firmware keeps them in the wlink partition, st=none when this device cannot save them (no
 * such partition). Firmware that predates the partition does not send st at all, which is how provision.py knows to refuse it. */
size_t familiar_wlink_format_status(char *out, size_t capacity, uint32_t seq, bool provisioned, const char *link_state, const char *store);
