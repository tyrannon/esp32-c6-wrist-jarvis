#pragma once
/* The only file that touches mbedTLS (vlink_crypto.c): X25519, AES-256-GCM, SHA-256, HMAC-SHA256, wiping. 0 = success. */
#include <stddef.h>
#include <stdint.h>

#include "mbedtls/gcm.h"

/* Fill `out` with `n` bytes from a true random source and return 0, or non-zero when it cannot (the session then fails: nothing is guessed).
 * On the boards: esp_fill_random, and only after the radio is running (the hardware RNG is a true source only then): call vl_init after that. */
typedef int (*vl_random_fn)(void *ctx, uint8_t *out, size_t n);

#define VLC_TAG_BYTES 16U

/* A transport direction's AES-256-GCM, keyed ONCE when the handshake ends: records then need no allocation (the AES context mbedTLS
 * allocates at keying lives until vlc_aead_free). */
typedef struct {
    mbedtls_gcm_context g;
    int ready;
} vlc_aead_t;

int vlc_aead_key(vlc_aead_t *a, const uint8_t key[32]);
int vlc_aead_seal(vlc_aead_t *a, uint64_t n, const uint8_t *in, size_t length, uint8_t *out);  /* no associated data (Noise transport) */
int vlc_aead_open(vlc_aead_t *a, uint64_t n, const uint8_t *in, size_t length, uint8_t *out);
void vlc_aead_free(vlc_aead_t *a);

/* X25519(priv, pub) into out (RFC 7748, the private key clamped here). pub NULL = the base point (a public key from a private one).
 * Refuses (-1) an all-zero result: a low-order peer key. */
int vlc_x25519(const uint8_t priv[32], const uint8_t *pub, uint8_t out[32], vl_random_fn random, void *random_ctx);
/* One-shot AES-256-GCM for the handshake, with Noise's nonce: 4 zero bytes || n as 8 bytes big-endian. seal writes length + 16 bytes. */
int vlc_aesgcm_seal(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_length, const uint8_t *in, size_t length, uint8_t *out);
int vlc_aesgcm_open(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_length, const uint8_t *in, size_t length, uint8_t *out);
/* SHA-256(a || b) (b may be NULL with b_length 0). 0 = success; on any failure `out` is zeroed and -1 returned. */
int vlc_sha256(const uint8_t *a, size_t a_length, const uint8_t *b, size_t b_length, uint8_t out[32]);
/* HMAC-SHA256(key, a || b) (b may be NULL with b_length 0). 0 = success; on any failure (mbedTLS allocates the HMAC pads) `out` is zeroed. */
int vlc_hmac(const uint8_t key[32], const uint8_t *a, size_t a_length, const uint8_t *b, size_t b_length, uint8_t out[32]);
void vlc_wipe(void *p, size_t n);
