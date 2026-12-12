#pragma once
/*
 * OCV1, the encrypted voice link: the BOARD's side (docs/WIFI_VOICE_DESIGN.md §3). One shared pure module (shared/vlink/), owned by Ultron's
 * session, vendored unmodified into both firmwares (MANIFEST.sha256). No IDF or LVGL includes, no malloc of its own; mbedTLS (the sources
 * ESP-IDF ships, see MANIFEST) provides X25519, AES-256-GCM and SHA-256 through vlink_crypto.c. Randomness comes in through a function pointer.
 *
 * Noise_KKpsk0_25519_AESGCM_SHA256. The board is the initiator; it pins the Mac's static public key, the Mac pins the board's, both hold the PSK.
 *   -> psk, e, es, ss      (message 1, board to Mac: 32 + 16 bytes)
 *   <- e, ee, se           (message 2, Mac to board: 32 + 16 bytes)
 * Rules on top of Noise (the review's, each tested):
 *   - handshake payloads are EMPTY: a non-empty one is refused, and this side never sends one;
 *   - the prologue is "OCV1" || board id (6 bytes) || protocol version (1 byte);
 *   - frames are a 2-byte big-endian length + body; a handshake body is at most 256 bytes, a transport record at most VL_MAX_RECORD;
 *   - transport nonce = 32 zero bits || 64-bit big-endian counter, never sent, never reused; only the exact next record opens;
 *   - the Mac side counts a session only after the board's first record decrypts (vl_established); the board may send that first record;
 *   - any failure ends the session for good (keys wiped); a new handshake is the only way on.
 * Memory: vl_session_t (static, the caller's). The handshake allocates briefly through mbedTLS's calloc (X25519 bignums, HMAC pads, the
 * one-shot GCM) and frees before returning; keying the two transport directions allocates one AES context each, kept until vl_wipe.
 * Records themselves (the steady state) allocate nothing.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vlink_crypto.h"

#define VL_KEY_BYTES 32U
#define VL_BOARD_ID_BYTES 6U
#define VL_VERSION 1U
#define VL_TAG_BYTES VLC_TAG_BYTES
#define VL_MAX_HANDSHAKE 256U
#define VL_MAX_RECORD 1400U                         /* a record body: ciphertext + tag */
#define VL_MAX_PAYLOAD (VL_MAX_RECORD - VL_TAG_BYTES)
#define VL_MSG_BYTES (32U + VL_TAG_BYTES)            /* each handshake message body: an ephemeral key and the empty payload's tag */

typedef enum { VL_INITIATOR = 0, VL_RESPONDER = 1 } vl_role_t;

typedef struct {
    /* the handshake (Noise SymmetricState + HandshakeState) */
    uint8_t ck[32], h[32], k[32];
    uint64_t n;
    bool has_k;
    uint8_t s_priv[32], s_pub[32], rs[32], e_priv[32], e_pub[32], re[32], psk[32];
    uint8_t role, step;                              /* step: 0 = before message 1, 1 = message 1 done, 2 = open */
    /* the transport (after Split): each direction keyed once, its raw key wiped */
    vlc_aead_t send, recv;
    uint64_t send_n, recv_n;
    bool established, dead;
    uint32_t live;                                   /* VL_LIVE once the transport contexts are keyed */
    vl_random_fn random;
    void *random_ctx;
} vl_session_t;

typedef enum {
    VL_OK = 0,
    VL_NEED_MORE = 1,         /* vl_unframe: the frame is not all here yet */
    VL_ERR_ARG = -1,
    VL_ERR_STATE = -2,        /* the wrong call for this step, or the session has ended */
    VL_ERR_FRAME = -3,        /* a frame length of 0 or over the limit */
    VL_ERR_AUTH = -4,         /* a handshake or record that does not authenticate (wrong key, tamper, replay, reorder, drop) */
    VL_ERR_PAYLOAD = -5,      /* a non-empty handshake payload, or an empty record */
    VL_ERR_CRYPTO = -6,       /* the crypto layer failed (or a DH result of all zeros: a low-order key) */
    VL_ERR_LIMIT = -7,        /* the record counter reached its ceiling */
} vl_result_t;

/* The prologue both sides bind into the handshake: "OCV1" || board_id || VL_VERSION (11 bytes). */
void vl_prologue(const uint8_t board_id[VL_BOARD_ID_BYTES], uint8_t out[11]);

/* Start a session. s_priv: this side's static private key; remote_pub: the other side's pinned static public key.
 * `s` must be all zero (a static) or a session this module made: a keyed one is wiped (its AES contexts freed) before it is reused.
 * Call it only once the random source is a true one (on the boards: after the radio is up); an RNG failure fails the session. */
vl_result_t vl_init(vl_session_t *s, vl_role_t role, const uint8_t s_priv[32], const uint8_t remote_pub[32], const uint8_t psk[32],
                    const uint8_t board_id[VL_BOARD_ID_BYTES], vl_random_fn random, void *random_ctx);

/* The public key that belongs to a private one (to read back at pairing). mbedTLS needs randomness even here (it blinds the ladder). */
vl_result_t vl_public_key(const uint8_t priv[32], uint8_t pub[32], vl_random_fn random, void *random_ctx);

/* Board: message 1, framed (2 + 48 bytes) into `out`; *written is set. */
vl_result_t vl_write_message1(vl_session_t *s, uint8_t *out, size_t capacity, size_t *written);
/* Mac (and the tests): read message 1's body, write message 2 framed into `out`. */
vl_result_t vl_read_message1(vl_session_t *s, const uint8_t *body, size_t length, uint8_t *out, size_t capacity, size_t *written);
/* Board: read message 2's body; the session is then open for records (the board's first record establishes it on the Mac's side). */
vl_result_t vl_read_message2(vl_session_t *s, const uint8_t *body, size_t length);

/* One transport record: `payload` (1..VL_MAX_PAYLOAD) sealed and framed into `out` (needs 2 + length + 16 bytes). */
vl_result_t vl_seal(vl_session_t *s, const uint8_t *payload, size_t length, uint8_t *out, size_t capacity, size_t *written);
/* One received record body -> its payload in `out` (capacity >= length - 16). Any failure ends the session. */
vl_result_t vl_open(vl_session_t *s, const uint8_t *body, size_t length, uint8_t *out, size_t capacity, size_t *payload_length);

/* Frames: find one complete frame at the start of `buffer`. VL_OK: *body and *body_length set, and *consumed = 2 + body length. */
vl_result_t vl_unframe(const uint8_t *buffer, size_t length, size_t limit, const uint8_t **body, size_t *body_length, size_t *consumed);

bool vl_established(const vl_session_t *s);
bool vl_dead(const vl_session_t *s);
/* Wipe every key and end the session (also done by any failure). */
void vl_wipe(vl_session_t *s);
