/* OCV1's board side: Noise_KKpsk0_25519_AESGCM_SHA256 (Noise rev 34 §5, §7.5, §9) and the record layer. See vlink.h for the rules. */
#include "vlink.h"

#include <string.h>

#include "vlink_internal.h"

#ifndef VL_MAX_RECORDS
#define VL_MAX_RECORDS 0x100000000ULL /* per direction; a session is closed long before (30 min, between talks) */
#endif

static const char PROTOCOL[] = "Noise_KKpsk0_25519_AESGCM_SHA256"; /* exactly 32 bytes: h starts as the name itself */

/* ------------------------------------------------------------------------------------------------ Noise's SymmetricState */

/* Every step reports failure (JARVIS's review, finding 1: an HMAC whose pad allocation failed used to leave the keys unset while the
 * handshake said OK). A failed step leaves its outputs zeroed and the caller ends the session. */
static vl_result_t mix_hash(vl_session_t *s, const uint8_t *data, size_t length)
{
    return vlc_sha256(s->h, 32, data, length, s->h) == 0 ? VL_OK : VL_ERR_CRYPTO;
}

/* HKDF(ck, ikm) into two (or three, when out3 != NULL) 32-byte outputs (Noise §4.3). */
static vl_result_t hkdf(const uint8_t ck[32], const uint8_t *ikm, size_t ikm_length, uint8_t out1[32], uint8_t out2[32], uint8_t *out3)
{
    uint8_t temp[32], one = 1, two[33], three[33];
    int rc = vlc_hmac(ck, ikm, ikm_length, NULL, 0, temp);
    if (rc == 0) rc = vlc_hmac(temp, &one, 1, NULL, 0, out1);
    if (rc == 0) {
        memcpy(two, out1, 32);
        two[32] = 2;
        rc = vlc_hmac(temp, two, 33, NULL, 0, out2);
    }
    if (rc == 0 && out3 != NULL) {
        memcpy(three, out2, 32);
        three[32] = 3;
        rc = vlc_hmac(temp, three, 33, NULL, 0, out3);
    }
    if (rc != 0) {
        vlc_wipe(out1, 32);
        vlc_wipe(out2, 32);
        if (out3 != NULL) vlc_wipe(out3, 32);
    }
    vlc_wipe(temp, sizeof(temp));
    vlc_wipe(two, sizeof(two));
    vlc_wipe(three, sizeof(three));
    return rc == 0 ? VL_OK : VL_ERR_CRYPTO;
}

static vl_result_t mix_key(vl_session_t *s, const uint8_t *ikm, size_t length)
{
    uint8_t ck[32];
    const vl_result_t r = hkdf(s->ck, ikm, length, ck, s->k, NULL);
    if (r == VL_OK) memcpy(s->ck, ck, 32);
    vlc_wipe(ck, sizeof(ck));
    s->n = 0;
    s->has_k = r == VL_OK;
    return r;
}

static vl_result_t mix_key_and_hash(vl_session_t *s, const uint8_t psk[32])
{
    uint8_t ck[32], temp_h[32];
    vl_result_t r = hkdf(s->ck, psk, 32, ck, temp_h, s->k);
    if (r == VL_OK) {
        memcpy(s->ck, ck, 32);
        r = mix_hash(s, temp_h, 32);
    }
    vlc_wipe(ck, sizeof(ck));
    vlc_wipe(temp_h, sizeof(temp_h));
    s->n = 0;
    s->has_k = r == VL_OK;
    return r;
}

static vl_result_t encrypt_and_hash(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *out, size_t *written)
{
    if (!s->has_k) { /* not reached in KKpsk0 (the psk token keys it first), kept for Noise's definition */
        memmove(out, in, length);
        *written = length;
    }
    else {
        if (vlc_aesgcm_seal(s->k, s->n, s->h, 32, in, length, out) != 0) return VL_ERR_CRYPTO;
        s->n++;
        *written = length + VL_TAG_BYTES;
    }
    return mix_hash(s, out, *written);
}

static vl_result_t decrypt_and_hash(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *out, size_t *written)
{
    if (!s->has_k) {
        memmove(out, in, length);
        *written = length;
    }
    else {
        if (length < VL_TAG_BYTES || vlc_aesgcm_open(s->k, s->n, s->h, 32, in, length, out) != 0) return VL_ERR_AUTH;
        s->n++;
        *written = length - VL_TAG_BYTES;
    }
    return mix_hash(s, in, length);
}

static vl_result_t dh(vl_session_t *s, const uint8_t priv[32], const uint8_t pub[32])
{
    uint8_t shared[32];
    if (vlc_x25519(priv, pub, shared, s->random, s->random_ctx) != 0) return VL_ERR_CRYPTO;
    const vl_result_t r = mix_key(s, shared, 32);
    vlc_wipe(shared, sizeof(shared));
    return r;
}

static vl_result_t fail(vl_session_t *s, vl_result_t why)
{
    vl_wipe(s);
    return why;
}

#define VL_LIVE 0x564C4E4BU /* "VLNK": the transport contexts are keyed (so a re-init frees them first) */

/* Split (Noise §5.2): the initiator sends with the first key. Each direction is keyed once; the raw keys and the handshake are wiped. */
static vl_result_t split(vl_session_t *s)
{
    uint8_t k1[32], k2[32];
    vl_result_t r = hkdf(s->ck, NULL, 0, k1, k2, NULL);
    const bool init = s->role == VL_INITIATOR;
    if (r == VL_OK) {
        s->live = VL_LIVE; /* from here vl_wipe / a re-init frees whatever was keyed */
        if (vlc_aead_key(&s->send, init ? k1 : k2) != 0 || vlc_aead_key(&s->recv, init ? k2 : k1) != 0) r = VL_ERR_CRYPTO;
    }
    vlc_wipe(k1, sizeof(k1));
    vlc_wipe(k2, sizeof(k2));
    vlc_wipe(s->ck, 32);
    vlc_wipe(s->k, 32);
    vlc_wipe(s->e_priv, 32);
    vlc_wipe(s->s_priv, 32); /* the static key is in the board's record; this session no longer needs its copy */
    vlc_wipe(s->psk, 32);
    s->has_k = false;
    s->send_n = s->recv_n = 0;
    s->step = 2;
    return r;
}

/* ------------------------------------------------------------------------------------------------ the handshake (raw, for the vectors) */

vl_result_t vl__init_raw(vl_session_t *s, vl_role_t role, const uint8_t *prologue, size_t prologue_length, const uint8_t s_priv[32],
                         const uint8_t remote_pub[32], const uint8_t psk[32], const uint8_t *e_priv, vl_random_fn random, void *random_ctx)
{
    if (s == NULL || s_priv == NULL || remote_pub == NULL || psk == NULL || (role != VL_INITIATOR && role != VL_RESPONDER)) return VL_ERR_ARG;
    if (s->live == VL_LIVE) vl_wipe(s); /* a session that was keyed: free its AES contexts and their key schedules first (review finding 2) */
    memset(s, 0, sizeof(*s));
    s->role = (uint8_t)role;
    s->random = random;
    s->random_ctx = random_ctx;
    memcpy(s->h, PROTOCOL, 32);
    memcpy(s->ck, s->h, 32);
    if (mix_hash(s, prologue, prologue_length) != VL_OK) return fail(s, VL_ERR_CRYPTO);
    memcpy(s->s_priv, s_priv, 32);
    memcpy(s->rs, remote_pub, 32);
    memcpy(s->psk, psk, 32);
    if (vlc_x25519(s->s_priv, NULL, s->s_pub, random, random_ctx) != 0) return fail(s, VL_ERR_CRYPTO);
    /* pre-messages: -> s, then <- s (the initiator's static first, on both sides) */
    if (mix_hash(s, role == VL_INITIATOR ? s->s_pub : s->rs, 32) != VL_OK || mix_hash(s, role == VL_INITIATOR ? s->rs : s->s_pub, 32) != VL_OK)
        return fail(s, VL_ERR_CRYPTO);
    if (e_priv != NULL) memcpy(s->e_priv, e_priv, 32); /* the vectors only: a fixed ephemeral key */
    else {
        if (random == NULL) return fail(s, VL_ERR_ARG);
        if (random(random_ctx, s->e_priv, 32) != 0) return fail(s, VL_ERR_CRYPTO); /* no randomness: no session, never a guessed key */
    }
    if (vlc_x25519(s->e_priv, NULL, s->e_pub, random, random_ctx) != 0) return fail(s, VL_ERR_CRYPTO);
    return VL_OK;
}

/* Write this side's handshake message (unframed) with `payload`: message 1 for the initiator, message 2 for the responder. */
vl_result_t vl__write_handshake(vl_session_t *s, const uint8_t *payload, size_t payload_length, uint8_t *out, size_t capacity, size_t *written)
{
    const bool first = s->role == VL_INITIATOR;
    if (s->dead || s->step != (first ? 0 : 1)) return VL_ERR_STATE;
    if (capacity < 32 + payload_length + VL_TAG_BYTES) return VL_ERR_ARG;
    vl_result_t r;
    if (first && (r = mix_key_and_hash(s, s->psk)) != VL_OK) return fail(s, r); /* psk */
    memcpy(out, s->e_pub, 32);                                                     /* e */
    if ((r = mix_hash(s, s->e_pub, 32)) != VL_OK) return fail(s, r);
    if ((r = mix_key(s, s->e_pub, 32)) != VL_OK) return fail(s, r);               /* psk modes: e also mixes the key */
    if (first) {
        if ((r = dh(s, s->e_priv, s->rs)) != VL_OK) return fail(s, r); /* es */
        if ((r = dh(s, s->s_priv, s->rs)) != VL_OK) return fail(s, r); /* ss */
    }
    else {
        if ((r = dh(s, s->e_priv, s->re)) != VL_OK) return fail(s, r); /* ee */
        if ((r = dh(s, s->e_priv, s->rs)) != VL_OK) return fail(s, r); /* se: the initiator's static, our ephemeral */
    }
    size_t n = 0;
    if ((r = encrypt_and_hash(s, payload, payload_length, out + 32, &n)) != VL_OK) return fail(s, r);
    *written = 32 + n;
    if (first) {
        s->step = 1;
        return VL_OK;
    }
    return (r = split(s)) == VL_OK ? VL_OK : fail(s, r);
}

/* Read the other side's handshake message (unframed); its payload goes to `payload` (capacity bytes). */
vl_result_t vl__read_handshake(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *payload, size_t capacity, size_t *payload_length)
{
    const bool first = s->role == VL_RESPONDER; /* the responder reads message 1 */
    if (s->dead || s->step != (first ? 0 : 1)) return VL_ERR_STATE;
    if (length < 32 + VL_TAG_BYTES || length > VL_MAX_HANDSHAKE || capacity < length - 32 - VL_TAG_BYTES) return fail(s, VL_ERR_AUTH);
    vl_result_t r;
    if (first && (r = mix_key_and_hash(s, s->psk)) != VL_OK) return fail(s, r);
    memcpy(s->re, in, 32);
    if ((r = mix_hash(s, s->re, 32)) != VL_OK) return fail(s, r);
    if ((r = mix_key(s, s->re, 32)) != VL_OK) return fail(s, r);
    if (first) {
        if ((r = dh(s, s->s_priv, s->re)) != VL_OK) return fail(s, r); /* es: our static, their ephemeral */
        if ((r = dh(s, s->s_priv, s->rs)) != VL_OK) return fail(s, r); /* ss */
    }
    else {
        if ((r = dh(s, s->e_priv, s->re)) != VL_OK) return fail(s, r); /* ee */
        if ((r = dh(s, s->s_priv, s->re)) != VL_OK) return fail(s, r); /* se: our static, their ephemeral */
    }
    if ((r = decrypt_and_hash(s, in + 32, length - 32, payload, payload_length)) != VL_OK) return fail(s, r);
    if (first) {
        s->step = 1;
        return VL_OK;
    }
    return (r = split(s)) == VL_OK ? VL_OK : fail(s, r);
}

/* Transport (unframed): the raw Noise CipherState calls, used by vl_seal/vl_open and by the vectors. */
vl_result_t vl__encrypt(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *out)
{
    if (s->dead || s->step != 2) return VL_ERR_STATE;
    if (s->send_n >= VL_MAX_RECORDS) return fail(s, VL_ERR_LIMIT);
    if (vlc_aead_seal(&s->send, s->send_n, in, length, out) != 0) return fail(s, VL_ERR_CRYPTO);
    s->send_n++;
    return VL_OK;
}

vl_result_t vl__decrypt(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *out)
{
    if (s->dead || s->step != 2) return VL_ERR_STATE;
    if (s->recv_n >= VL_MAX_RECORDS) return fail(s, VL_ERR_LIMIT);
    if (length < VL_TAG_BYTES || vlc_aead_open(&s->recv, s->recv_n, in, length, out) != 0) return fail(s, VL_ERR_AUTH);
    s->recv_n++;
    return VL_OK;
}

/* ------------------------------------------------------------------------------------------------ the public, rule-keeping API */

void vl_prologue(const uint8_t board_id[VL_BOARD_ID_BYTES], uint8_t out[11])
{
    memcpy(out, "OCV1", 4);
    memcpy(out + 4, board_id, VL_BOARD_ID_BYTES);
    out[10] = VL_VERSION;
}

vl_result_t vl_init(vl_session_t *s, vl_role_t role, const uint8_t s_priv[32], const uint8_t remote_pub[32], const uint8_t psk[32],
                    const uint8_t board_id[VL_BOARD_ID_BYTES], vl_random_fn random, void *random_ctx)
{
    uint8_t prologue[11];
    if (board_id == NULL || random == NULL) return VL_ERR_ARG;
    vl_prologue(board_id, prologue);
    return vl__init_raw(s, role, prologue, sizeof(prologue), s_priv, remote_pub, psk, NULL, random, random_ctx);
}

vl_result_t vl_public_key(const uint8_t priv[32], uint8_t pub[32], vl_random_fn random, void *random_ctx)
{
    if (priv == NULL || pub == NULL || random == NULL) return VL_ERR_ARG;
    return vlc_x25519(priv, NULL, pub, random, random_ctx) == 0 ? VL_OK : VL_ERR_CRYPTO;
}

static void put_length(uint8_t *out, size_t n)
{
    out[0] = (uint8_t)(n >> 8);
    out[1] = (uint8_t)n;
}

vl_result_t vl_write_message1(vl_session_t *s, uint8_t *out, size_t capacity, size_t *written)
{
    if (s == NULL || out == NULL || written == NULL || capacity < 2 + VL_MSG_BYTES) return VL_ERR_ARG;
    if (s->role != VL_INITIATOR) return VL_ERR_STATE;
    size_t n = 0;
    const vl_result_t r = vl__write_handshake(s, NULL, 0, out + 2, capacity - 2, &n); /* the payload is always empty */
    if (r != VL_OK) return r;
    put_length(out, n);
    *written = 2 + n;
    return VL_OK;
}

vl_result_t vl_read_message1(vl_session_t *s, const uint8_t *body, size_t length, uint8_t *out, size_t capacity, size_t *written)
{
    if (s == NULL || body == NULL || out == NULL || written == NULL || capacity < 2 + VL_MSG_BYTES) return VL_ERR_ARG;
    if (s->role != VL_RESPONDER) return VL_ERR_STATE;
    uint8_t payload[1];
    size_t plen = 0;
    if (length != VL_MSG_BYTES) return s->step == 0 ? fail(s, VL_ERR_PAYLOAD) : VL_ERR_STATE; /* anything but an empty payload */
    vl_result_t r = vl__read_handshake(s, body, length, payload, sizeof(payload), &plen);
    if (r != VL_OK) return r;
    size_t n = 0;
    if ((r = vl__write_handshake(s, NULL, 0, out + 2, capacity - 2, &n)) != VL_OK) return r;
    put_length(out, n);
    *written = 2 + n;
    return VL_OK; /* the Mac side is open but not established until the board's first record decrypts */
}

vl_result_t vl_read_message2(vl_session_t *s, const uint8_t *body, size_t length)
{
    if (s == NULL || body == NULL) return VL_ERR_ARG;
    if (s->role != VL_INITIATOR) return VL_ERR_STATE;
    uint8_t payload[1];
    size_t plen = 0;
    if (length != VL_MSG_BYTES) return s->step == 1 ? fail(s, VL_ERR_PAYLOAD) : VL_ERR_STATE;
    const vl_result_t r = vl__read_handshake(s, body, length, payload, sizeof(payload), &plen);
    if (r == VL_OK) s->established = true; /* the board has proved the Mac: it may send */
    return r;
}

vl_result_t vl_seal(vl_session_t *s, const uint8_t *payload, size_t length, uint8_t *out, size_t capacity, size_t *written)
{
    if (s == NULL || payload == NULL || out == NULL || written == NULL || length == 0 || length > VL_MAX_PAYLOAD) return VL_ERR_ARG;
    if (capacity < 2 + length + VL_TAG_BYTES) return VL_ERR_ARG;
    if (!s->established) return VL_ERR_STATE; /* the Mac sends nothing before the board's first record has opened */
    const vl_result_t r = vl__encrypt(s, payload, length, out + 2);
    if (r != VL_OK) return r;
    put_length(out, length + VL_TAG_BYTES);
    *written = 2 + length + VL_TAG_BYTES;
    return VL_OK;
}

vl_result_t vl_open(vl_session_t *s, const uint8_t *body, size_t length, uint8_t *out, size_t capacity, size_t *payload_length)
{
    if (s == NULL || body == NULL || out == NULL || payload_length == NULL) return VL_ERR_ARG;
    if (s->dead || s->step != 2) return VL_ERR_STATE;
    if (length <= VL_TAG_BYTES || length > VL_MAX_RECORD) return fail(s, VL_ERR_PAYLOAD); /* nothing in it, or too long */
    if (capacity < length - VL_TAG_BYTES) return VL_ERR_ARG;
    const vl_result_t r = vl__decrypt(s, body, length, out);
    if (r != VL_OK) return r;
    *payload_length = length - VL_TAG_BYTES;
    s->established = true;
    return VL_OK;
}

vl_result_t vl_unframe(const uint8_t *buffer, size_t length, size_t limit, const uint8_t **body, size_t *body_length, size_t *consumed)
{
    if (buffer == NULL || body == NULL || body_length == NULL || consumed == NULL) return VL_ERR_ARG;
    if (length < 2) return VL_NEED_MORE;
    const size_t n = ((size_t)buffer[0] << 8) | buffer[1];
    if (n == 0 || n > limit) return VL_ERR_FRAME;
    if (length < 2 + n) return VL_NEED_MORE;
    *body = buffer + 2;
    *body_length = n;
    *consumed = 2 + n;
    return VL_OK;
}

bool vl_established(const vl_session_t *s) { return s != NULL && s->established && !s->dead; }
bool vl_dead(const vl_session_t *s) { return s == NULL || s->dead; }

void vl_wipe(vl_session_t *s)
{
    if (s == NULL) return;
    vlc_aead_free(&s->send);
    vlc_aead_free(&s->recv);
    vlc_wipe(s, sizeof(*s));
    s->dead = true;
}
