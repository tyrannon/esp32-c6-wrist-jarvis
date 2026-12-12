#pragma once
/* The raw Noise calls underneath vlink.h's rule-keeping API: the published test vectors need a fixed ephemeral key, an arbitrary prologue and
 * non-empty handshake payloads, which the public API refuses on purpose. Only the tests (and vlink.c) include this. */
#include "vlink.h"

vl_result_t vl__init_raw(vl_session_t *s, vl_role_t role, const uint8_t *prologue, size_t prologue_length, const uint8_t s_priv[32],
                         const uint8_t remote_pub[32], const uint8_t psk[32], const uint8_t *e_priv, vl_random_fn random, void *random_ctx);
vl_result_t vl__write_handshake(vl_session_t *s, const uint8_t *payload, size_t payload_length, uint8_t *out, size_t capacity, size_t *written);
vl_result_t vl__read_handshake(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *payload, size_t capacity, size_t *payload_length);
vl_result_t vl__encrypt(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *out);
vl_result_t vl__decrypt(vl_session_t *s, const uint8_t *in, size_t length, uint8_t *out);
