/* vlink's crypto, on mbedTLS (ESP-IDF's copy: the boards build it with IDF's own mbedtls component and config; the host tests build the same
 * sources with tests/host_mbedtls_config.h). Nothing here keeps state between calls. */
#include "vlink_crypto.h"

#include <string.h>

#include "mbedtls/ecp.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"

typedef struct {
    vl_random_fn random;
    void *ctx;
} rng_t;

static int rng_adapter(void *p, unsigned char *out, size_t n)
{
    const rng_t *r = (const rng_t *)p;
    if (r == NULL || r->random == NULL) return -1;
    return r->random(r->ctx, out, n) == 0 ? 0 : -1;
}

int vlc_x25519(const uint8_t priv[32], const uint8_t *pub, uint8_t out[32], vl_random_fn random, void *random_ctx)
{
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point q, r;
    uint8_t k[32];
    rng_t rng = {random, random_ctx};
    size_t olen = 0;
    int rc;
    memcpy(k, priv, 32);
    k[0] &= 248U; /* RFC 7748 clamping */
    k[31] &= 127U;
    k[31] |= 64U;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&q);
    mbedtls_ecp_point_init(&r);
    rc = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519);
    if (rc == 0) rc = mbedtls_mpi_read_binary_le(&d, k, 32);
    if (rc == 0 && pub != NULL) rc = mbedtls_ecp_point_read_binary(&grp, &q, pub, 32); /* little-endian u, top bit masked */
    if (rc == 0) rc = mbedtls_ecp_mul(&grp, &r, &d, pub != NULL ? &q : &grp.G, rng_adapter, &rng); /* the RNG blinds the ladder */
    if (rc == 0) rc = mbedtls_ecp_point_write_binary(&grp, &r, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, out, 32);
    if (rc == 0 && olen != 32) rc = -1;
    if (rc == 0) {
        uint8_t any = 0;
        for (int i = 0; i < 32; i++) any |= out[i];
        if (any == 0) rc = -1; /* a low-order peer key: no shared secret at all */
    }
    if (rc != 0) mbedtls_platform_zeroize(out, 32);
    mbedtls_platform_zeroize(k, sizeof(k));
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_point_free(&r);
    mbedtls_ecp_group_free(&grp);
    return rc == 0 ? 0 : -1;
}

static void nonce_of(uint64_t n, uint8_t iv[12])
{
    memset(iv, 0, 4);
    for (int i = 0; i < 8; i++) iv[4 + i] = (uint8_t)(n >> (56 - 8 * i));
}

int vlc_aesgcm_seal(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_length, const uint8_t *in, size_t length, uint8_t *out)
{
    /* ESP-IDF's hardware GCM refuses a NULL input or output even at length 0 (esp_aes_gcm.c, "No input supplied"), and the
     * handshake seals an EMPTY payload: on the board every message 1 failed (VL_ERR_CRYPTO) while the host passed (2026-11-07). */
    static const uint8_t none_in[1] = {0};
    if (in == NULL) { if (length != 0) return -1; in = none_in; } /* "nothing" only: the dummy is never read as data */
#ifdef VLC_STRICT_INPUTS /* host tests: refuse a NULL out exactly as the board's GCM does (in can no longer be NULL here) */
    if (out == NULL) return -1;
#endif
    mbedtls_gcm_context g;
    uint8_t iv[12];
    nonce_of(n, iv);
    mbedtls_gcm_init(&g);
    int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0) rc = mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, length, iv, sizeof(iv), ad, ad_length, in, out, VLC_TAG_BYTES, out + length);
    mbedtls_gcm_free(&g);
    return rc == 0 ? 0 : -1;
}

int vlc_aesgcm_open(const uint8_t key[32], uint64_t n, const uint8_t *ad, size_t ad_length, const uint8_t *in, size_t length, uint8_t *out)
{
    if (length < VLC_TAG_BYTES) return -1;
    uint8_t none_out[1] = {0}; /* an empty payload still needs a real output buffer on the board (see vlc_aesgcm_seal) */
    if (out == NULL) { if (length != VLC_TAG_BYTES) return -1; out = none_out; } /* a tag alone: nothing is written into it */
#ifdef VLC_STRICT_INPUTS
    if (in == NULL) return -1;
#endif
    mbedtls_gcm_context g;
    uint8_t iv[12];
    nonce_of(n, iv);
    mbedtls_gcm_init(&g);
    int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    const size_t body = length - VLC_TAG_BYTES;
    if (rc == 0) rc = mbedtls_gcm_auth_decrypt(&g, body, iv, sizeof(iv), ad, ad_length, in + body, VLC_TAG_BYTES, in, out); /* checks the tag in constant time */
    mbedtls_gcm_free(&g);
    if (rc != 0 && body > 0) mbedtls_platform_zeroize(out, body);
    return rc == 0 ? 0 : -1;
}

int vlc_aead_key(vlc_aead_t *a, const uint8_t key[32])
{
    mbedtls_gcm_init(&a->g);
    a->ready = mbedtls_gcm_setkey(&a->g, MBEDTLS_CIPHER_ID_AES, key, 256) == 0;
    if (!a->ready) mbedtls_gcm_free(&a->g);
    return a->ready ? 0 : -1;
}

int vlc_aead_seal(vlc_aead_t *a, uint64_t n, const uint8_t *in, size_t length, uint8_t *out)
{
    uint8_t iv[12];
    if (!a->ready) return -1;
    nonce_of(n, iv);
    return mbedtls_gcm_crypt_and_tag(&a->g, MBEDTLS_GCM_ENCRYPT, length, iv, sizeof(iv), NULL, 0, in, out, VLC_TAG_BYTES, out + length) == 0 ? 0 : -1;
}

int vlc_aead_open(vlc_aead_t *a, uint64_t n, const uint8_t *in, size_t length, uint8_t *out)
{
    uint8_t iv[12];
    if (!a->ready || length < VLC_TAG_BYTES) return -1;
    nonce_of(n, iv);
    const size_t body = length - VLC_TAG_BYTES;
    const int rc = mbedtls_gcm_auth_decrypt(&a->g, body, iv, sizeof(iv), NULL, 0, in + body, VLC_TAG_BYTES, in, out);
    if (rc != 0 && body > 0) mbedtls_platform_zeroize(out, body);
    return rc == 0 ? 0 : -1;
}

void vlc_aead_free(vlc_aead_t *a)
{
    if (a->ready) mbedtls_gcm_free(&a->g); /* zeroizes the key schedule and frees the AES context */
    a->ready = 0;
}

int vlc_sha256(const uint8_t *a, size_t a_length, const uint8_t *b, size_t b_length, uint8_t out[32])
{
    /* into a local first: mix_hash passes h as both input and output */
    uint8_t digest[32];
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    int rc = mbedtls_sha256_starts(&c, 0);
    if (rc == 0) rc = mbedtls_sha256_update(&c, a, a_length);
    if (rc == 0 && b_length > 0) rc = mbedtls_sha256_update(&c, b, b_length);
    if (rc == 0) rc = mbedtls_sha256_finish(&c, digest);
    mbedtls_sha256_free(&c);
    if (rc == 0) memcpy(out, digest, 32);
    else mbedtls_platform_zeroize(out, 32);
    mbedtls_platform_zeroize(digest, sizeof(digest));
    return rc == 0 ? 0 : -1;
}

int vlc_hmac(const uint8_t key[32], const uint8_t *a, size_t a_length, const uint8_t *b, size_t b_length, uint8_t out[32])
{
    uint8_t mac[32];
    mbedtls_md_context_t c;
    mbedtls_md_init(&c);
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    int rc = info == NULL ? -1 : mbedtls_md_setup(&c, info, 1); /* allocates the HMAC pads: can fail */
    if (rc == 0) rc = mbedtls_md_hmac_starts(&c, key, 32);
    if (rc == 0) rc = mbedtls_md_hmac_update(&c, a, a_length);
    if (rc == 0 && b_length > 0) rc = mbedtls_md_hmac_update(&c, b, b_length);
    if (rc == 0) rc = mbedtls_md_hmac_finish(&c, mac);
    mbedtls_md_free(&c);
    if (rc == 0) memcpy(out, mac, 32);
    else mbedtls_platform_zeroize(out, 32); /* never a stale or uninitialised key (JARVIS's review, finding 1) */
    mbedtls_platform_zeroize(mac, sizeof(mac));
    return rc == 0 ? 0 : -1;
}

void vlc_wipe(void *p, size_t n) { mbedtls_platform_zeroize(p, n); }
