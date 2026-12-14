#ifndef MICROS_SERVERS_NET_NET_WG_CRYPTO_H
#define MICROS_SERVERS_NET_NET_WG_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct net_wg_blake2s_ctx {
    uint32_t h[8];
    uint32_t t[2];
    uint8_t buf[64];
    size_t buf_len;
    size_t out_len;
};

struct net_wg_rng {
    uint32_t key[8];
    uint64_t counter;
    uint32_t mix_seq;
    bool seeded;
};

void net_wg_zero(void *p, size_t n);
bool net_wg_ct_eq(const uint8_t *a, const uint8_t *b, size_t n);

/* RFC 7693 BLAKE2s (out_len 1..32, optional key_len 0..32) */
void net_wg_blake2s_init(
    struct net_wg_blake2s_ctx *ctx,
    size_t out_len,
    const uint8_t *key,
    size_t key_len
);
void net_wg_blake2s_update(
    struct net_wg_blake2s_ctx *ctx,
    const uint8_t *data,
    size_t len
);
void net_wg_blake2s_final(
    struct net_wg_blake2s_ctx *ctx,
    uint8_t *out
);
void net_wg_blake2s(
    uint8_t *out,
    size_t out_len,
    const uint8_t *key,
    size_t key_len,
    const uint8_t *in,
    size_t in_len
);
void net_wg_blake2s_2(
    uint8_t out[32],
    const uint8_t *a,
    size_t alen,
    const uint8_t *b,
    size_t blen
);

/* WireGuard HMAC-BLAKE2s and HKDF (KDF1/KDF2/KDF3) */
void net_wg_hmac_blake2s(
    uint8_t out[32],
    const uint8_t *key,
    size_t key_len,
    const uint8_t *in,
    size_t in_len
);
void net_wg_kdf1(
    uint8_t t1[32],
    const uint8_t key[32],
    const uint8_t *input,
    size_t input_len
);
void net_wg_kdf2(
    uint8_t t1[32],
    uint8_t t2[32],
    const uint8_t key[32],
    const uint8_t *input,
    size_t input_len
);
void net_wg_kdf3(
    uint8_t t1[32],
    uint8_t t2[32],
    uint8_t t3[32],
    const uint8_t key[32],
    const uint8_t *input,
    size_t input_len
);

/* RFC 7748 constant-time X25519 (rejects all-zero shared secret) */
bool net_wg_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
bool net_wg_x25519_base(uint8_t out[32], const uint8_t scalar[32]);

/* RFC 8439 ChaCha20-Poly1305 AEAD (WireGuard nonce = 0x00000000 || LE64(counter)) */
void net_wg_aead_seal(
    const uint8_t key[32],
    uint64_t counter,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *pt,
    size_t pt_len,
    uint8_t *ct,
    uint8_t tag[16]
);
bool net_wg_aead_open(
    const uint8_t key[32],
    uint64_t counter,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    const uint8_t tag[16],
    uint8_t *pt
);

/* Fast-key-erasure ChaCha20 CSPRNG */
void net_wg_rng_mix(struct net_wg_rng *rng, const uint8_t *data, size_t len);
void net_wg_rng_bytes(struct net_wg_rng *rng, uint8_t *out, size_t len);

#endif
