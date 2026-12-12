#ifndef FAMILIAR_WIFIREC_H
#define FAMILIAR_WIFIREC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "familiar_flash_region.h"
#include "familiar_wlink.h"

/*
 * The saved Wi-Fi networks (Wi-Fi settings v1, docs/devices/WIFI_SETTINGS.md): up to four networks in priority order plus the Mac link (host, port, pairing key), as ONE checksummed record,
 * the same 639 bytes on Mochi (the wlink sector) and Ultron (his own store). Pure C, no IDF, host-tested; the layout is shared with the Ultron session (tools/wireless/wifi_record.py is the
 * reference encoder, with test vectors).
 *
 *   [0]'W' [1]'L' [2]version=2 [3]key_id (0 = the secrets are plain; >= 1 reserved for AES-GCM, not supported here) [4]count 0..4 [5..7]reserved, zero
 *   4 slots at 8 + 132*k: ssid_len(1) ssid[32] secret_len(1) secret[96] pos(1) flags(1)         flags: bit0 hidden SSID, bit1 open network (no secret)
 *   link at 536: host_len(1) host[64] port u16 big endian(2) key[32]                           (all zero when there is no Mac link)
 *   crc32 at 635: CRC-32 / zlib, little endian, over bytes 0..634                              Total 639.
 * Anything that breaks any rule is "absent": a record is never half used. Unused fields are zero, so encode(decode(x)) == x.
 *
 * In the flash sector the records are an APPEND-ONLY LOG so that the power failing at any point leaves the old record or the new one, never neither: a v1 record (familiar_wlink.h) may sit
 * at offset 0 (legacy, read only); v2 records go to the slots at 256 + 768*k (k = 0..4), each written into erased bytes and read back before anything older is touched; then the older
 * slots (and the v1 bytes) are overwritten with zeros, which flash allows without an erase, so a removed network's secret does not linger. The newest valid slot wins. Only when no slot is
 * free is the sector erased and the record written to slot 0; the Keychain on the Mac (wifi.py sync) restores the networks if the power fails in that moment.
 */
#define FAMILIAR_WIFIREC_MAX_NETWORKS 4U
#define FAMILIAR_WIFIREC_SSID_MAX 32U
#define FAMILIAR_WIFIREC_PASS_MIN 8U
#define FAMILIAR_WIFIREC_PASS_MAX 63U
#define FAMILIAR_WIFIREC_SECRET_FIELD 96U
#define FAMILIAR_WIFIREC_HOST_MAX 64U
#define FAMILIAR_WIFIREC_BYTES 639U
#define FAMILIAR_WIFIREC_SLOT_BASE 256U
#define FAMILIAR_WIFIREC_SLOT_STRIDE 768U
#define FAMILIAR_WIFIREC_SLOTS 5U
#define FAMILIAR_WIFIREC_FLAG_HIDDEN 1U
#define FAMILIAR_WIFIREC_FLAG_OPEN 2U

typedef struct {
    uint8_t ssid[FAMILIAR_WIFIREC_SSID_MAX];
    uint8_t ssid_len;
    char pass[FAMILIAR_WIFIREC_PASS_MAX + 1U];      /* printable ASCII, NUL ended; empty for an open network */
    uint8_t flags;
} familiar_wifinet_t;

/*
 * The voice block (VB v1, Wi-Fi voice S2): the three secrets of the encrypted voice link, kept INSIDE each slot after the unchanged 639-byte record, so an older firmware still reads the networks.
 *   'V' 'B' version=1 flags | mac_pub[32] | psk[32] | board_priv[32] | crc32/zlib little endian over the first 100 bytes        (104 bytes; flags bit0 = voice over Wi-Fi allowed, bits 1..7 zero)
 * Mochi: slot + 640. Ultron: his own offset (648): ONE decoder takes the offset. Anything that breaks any rule (or is absent) is "unpaired": voice is off, and the networks beside it are untouched.
 * It holds a private key and the PSK in plain flash: every backup taken after pairing has them (tools/flash labels such backups). Shared vectors: tools/wireless/voice_record_vectors.json.
 */
#define FAMILIAR_VOICEREC_BYTES 104U
#define FAMILIAR_VOICEREC_KEY 32U
#define FAMILIAR_VOICEREC_OFFSET 640U                   /* inside a Mochi slot */
#define FAMILIAR_VOICEREC_SLOT_USED 744U                /* the record (639), one zero pad, then the block: the most a slot ever holds (the stride is 768) */

typedef struct {
    bool paired;                                    /* a valid block was found: the keys below are real */
    bool allowed;                                   /* flag bit0: the voice link may run over Wi-Fi (default 0; set over USB only) */
    uint8_t mac_pub[FAMILIAR_VOICEREC_KEY];
    uint8_t psk[FAMILIAR_VOICEREC_KEY];
    uint8_t board_priv[FAMILIAR_VOICEREC_KEY];
} familiar_voicerec_t;

typedef enum {
    FAMILIAR_VOICEREC_OK = 0,
    FAMILIAR_VOICEREC_ABSENT,                       /* all zero or all 0xFF: nothing was ever written */
    FAMILIAR_VOICEREC_TRUNCATED,                    /* the buffer ends inside the block */
    FAMILIAR_VOICEREC_BAD_MAGIC,
    FAMILIAR_VOICEREC_BAD_VERSION,
    FAMILIAR_VOICEREC_BAD_CRC,
    FAMILIAR_VOICEREC_BAD_FLAGS,
    FAMILIAR_VOICEREC_BAD_KEY,                      /* a key field is all zero */
} familiar_voicerec_status_t;

/* 104 bytes, or 0 when `voice` is not paired or a key is all zero. */
size_t familiar_voicerec_encode(const familiar_voicerec_t *voice, uint8_t *out, size_t capacity);
/* Decodes the block at `offset` of `buffer` (the slot, or any bytes). On anything but OK, `out` is cleared (unpaired). */
familiar_voicerec_status_t familiar_voicerec_decode(const uint8_t *buffer, size_t length, size_t offset, familiar_voicerec_t *out);
const char *familiar_voicerec_status_name(familiar_voicerec_status_t status);

typedef struct {
    uint8_t count;                                  /* the networks in priority order: net[0] is tried first */
    familiar_wifinet_t net[FAMILIAR_WIFIREC_MAX_NETWORKS];
    char host[FAMILIAR_WIFIREC_HOST_MAX + 1U];      /* "" = no Mac link */
    uint16_t port;
    uint8_t key[FAMILIAR_WLINK_KEY_BYTES];
    familiar_voicerec_t voice;                      /* not part of the 639 bytes: the block beside them in the slot (familiar_wifistore_load/save carry it; the 639-byte encode/decode never see it) */
} familiar_wifirec_t;

typedef enum {
    FAMILIAR_WIFIREC_OK = 0,
    FAMILIAR_WIFIREC_ABSENT,
    FAMILIAR_WIFIREC_BAD_SIZE,
    FAMILIAR_WIFIREC_BAD_MAGIC,
    FAMILIAR_WIFIREC_BAD_VERSION,
    FAMILIAR_WIFIREC_BAD_CRC,
    FAMILIAR_WIFIREC_BAD_VALUE,
    FAMILIAR_WIFIREC_ENCRYPTED,                     /* key_id >= 1: a record this firmware cannot open (treated as absent) */
} familiar_wifirec_status_t;

bool familiar_wifinet_valid(const familiar_wifinet_t *net);
bool familiar_wifirec_valid(const familiar_wifirec_t *rec);
size_t familiar_wifirec_encode(const familiar_wifirec_t *rec, uint8_t *out, size_t capacity);                 /* 639, or 0 when the record is not valid */
familiar_wifirec_status_t familiar_wifirec_decode(const uint8_t *blob, size_t length, familiar_wifirec_t *out);   /* on anything but OK, `out` is cleared */
const char *familiar_wifirec_status_name(familiar_wifirec_status_t status);
uint32_t familiar_wifirec_crc32(const uint8_t *data, size_t length);
uint16_t familiar_wifirec_crc16(const uint8_t *data, size_t length);                                           /* CRC-16/CCITT-FALSE (the staging checksum) */

/* A v1 record becomes a v2 one: its network at position 0 and the same link. */
void familiar_wifirec_from_v1(const familiar_wlink_config_t *v1, familiar_wifirec_t *out);
/* The settings the net task joins with: network `index` plus the link. False when there is no such network. */
bool familiar_wifirec_config_for(const familiar_wifirec_t *rec, unsigned index, familiar_wlink_config_t *out);

typedef enum {
    FAMILIAR_WIFIREC_EDIT_OK = 0,
    FAMILIAR_WIFIREC_EDIT_FULL,                     /* a fifth distinct network */
    FAMILIAR_WIFIREC_EDIT_NO_SUCH,
    FAMILIAR_WIFIREC_EDIT_BAD_VALUE,
} familiar_wifirec_edit_t;

/* Adds a network at `pos` (< 0 or past the end = last), or replaces the saved one with the same SSID (and moves it when pos >= 0). */
familiar_wifirec_edit_t familiar_wifirec_upsert(familiar_wifirec_t *rec, const familiar_wifinet_t *net, int pos);
familiar_wifirec_edit_t familiar_wifirec_forget(familiar_wifirec_t *rec, unsigned index);
familiar_wifirec_edit_t familiar_wifirec_move(familiar_wifirec_t *rec, unsigned index, unsigned pos);

/* ---------------------------------------------------------------------------------------- staging an added network (USB only) */
#define FAMILIAR_WIFISTAGE_IDLE_MS 60000U

typedef enum {
    FAMILIAR_WIFISTAGE_OK = 0,
    FAMILIAR_WIFISTAGE_NOT_STARTED,
    FAMILIAR_WIFISTAGE_BAD_FIELD,
    FAMILIAR_WIFISTAGE_BAD_HEX,
    FAMILIAR_WIFISTAGE_BAD_OFFSET,
    FAMILIAR_WIFISTAGE_TOO_LONG,
    FAMILIAR_WIFISTAGE_BAD_VALUE,
    FAMILIAR_WIFISTAGE_INCOMPLETE,
    FAMILIAR_WIFISTAGE_BAD_CRC,
} familiar_wifistage_result_t;

typedef struct {
    bool begun;
    familiar_wifinet_t net;
    uint8_t ssid_got;                               /* bytes staged so far */
    uint8_t pass_got;
    bool has_meta;
    uint8_t pos;
} familiar_wifistage_t;

void familiar_wifistage_begin(familiar_wifistage_t *stage);
void familiar_wifistage_clear(familiar_wifistage_t *stage);
bool familiar_wifistage_expired(const familiar_wifistage_t *stage, uint64_t last_ms, uint64_t now_ms);
/* field 's' (ssid) or 'p' (password); a chunk of 1..40 bytes as lower-case hex at exactly the next offset */
familiar_wifistage_result_t familiar_wifistage_put(familiar_wifistage_t *stage, char field, unsigned offset, const char *hex, size_t hex_length);
familiar_wifistage_result_t familiar_wifistage_meta(familiar_wifistage_t *stage, unsigned pos, unsigned flags);
/* The checksum a WIFI COMMIT carries (CRC-16/CCITT-FALSE over ssid_len, ssid, pass_len, pass, pos, flags). */
uint16_t familiar_wifistage_crc(const familiar_wifinet_t *net, unsigned pos);
/* Checks everything; on OK hands back the network and its position and clears the stage (a secret must not linger in RAM). A refused step wipes the stage. */
familiar_wifistage_result_t familiar_wifistage_commit(familiar_wifistage_t *stage, unsigned crc, familiar_wifinet_t *net, unsigned *pos);

/* ---------------------------------------------------------------------------------------- the sector (power-fail safe log) */
typedef enum {
    FAMILIAR_WIFISRC_NONE = 0,
    FAMILIAR_WIFISRC_V1,
    FAMILIAR_WIFISRC_V2,
} familiar_wifisrc_t;

/* The newest valid record (v2 slots, newest first, then a v1 record), or false with `out` cleared. `source` says which when not NULL. */
bool familiar_wifistore_load(const familiar_flash_region_t *region, familiar_wifirec_t *out, familiar_wifisrc_t *source);
/* Saves `rec` as the newest record: written into a free slot and read back, then everything older is overwritten with zeros. False leaves the previous record in place (or, when the sector was
 * full and had to be erased first, nothing). */
bool familiar_wifistore_save(const familiar_flash_region_t *region, const familiar_wifirec_t *rec);
/* Forgets everything: erases the whole sector and proves every byte is 0xFF (the link section goes too). */
bool familiar_wifistore_forget_all(const familiar_flash_region_t *region);

#endif
