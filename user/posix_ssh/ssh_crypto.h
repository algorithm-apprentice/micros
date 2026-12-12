#ifndef MICROS_USER_POSIX_SSH_CRYPTO_H
#define MICROS_USER_POSIX_SSH_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void ssh_zero_mem(void *p, size_t n);
bool ssh_ct_eq(const uint8_t *a, const uint8_t *b, size_t n);
bool ssh_random_bytes(uint8_t *out, size_t len);

/* SHA-256 (FIPS 180-4) */
struct ssh_sha256_ctx {
    uint32_t state[8];
    uint64_t total_len;
    uint8_t buf[64];
    size_t buf_len;
};

void ssh_sha256_init(struct ssh_sha256_ctx *ctx);
void ssh_sha256_update(struct ssh_sha256_ctx *ctx, const uint8_t *data, size_t len);
void ssh_sha256_final(struct ssh_sha256_ctx *ctx, uint8_t out[32]);
void ssh_sha256(const uint8_t *data, size_t len, uint8_t out[32]);

/* SHA-512 (FIPS 180-4) */
struct ssh_sha512_ctx {
    uint64_t state[8];
    uint64_t total_lo;
    uint64_t total_hi;
    uint8_t buf[128];
    size_t buf_len;
};

void ssh_sha512_init(struct ssh_sha512_ctx *ctx);
void ssh_sha512_update(struct ssh_sha512_ctx *ctx, const uint8_t *data, size_t len);
void ssh_sha512_final(struct ssh_sha512_ctx *ctx, uint8_t out[64]);
void ssh_sha512(const uint8_t *data, size_t len, uint8_t out[64]);

/* ChaCha20 & Poly1305 (RFC 8439 + OpenSSH chacha20-poly1305@openssh.com) */
void ssh_chacha20_ietf_xor(
    const uint8_t key[32],
    uint32_t counter,
    const uint8_t nonce[12],
    const uint8_t *in,
    uint8_t *out,
    size_t len
);

void ssh_chacha20_djb_xor(
    const uint8_t key[32],
    uint64_t counter,
    const uint8_t nonce[8],
    const uint8_t *in,
    uint8_t *out,
    size_t len
);

void ssh_poly1305_mac(
    const uint8_t key[32],
    const uint8_t *msg,
    size_t len,
    uint8_t tag[16]
);

bool ssh_aead_chacha20_poly1305_seal(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *pt,
    size_t pt_len,
    uint8_t *ct,
    uint8_t tag[16]
);

bool ssh_aead_chacha20_poly1305_open(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    const uint8_t tag[16],
    uint8_t *pt
);

/* OpenSSH chacha20-poly1305@openssh.com packet cipher (key = K_1[32] || K_2[32]) */
void ssh_openssh_chacha_encrypt_packet(
    const uint8_t key[64],
    uint32_t seqno,
    const uint8_t *plain_pkt, /* 4-byte length || payload[pkt_len] */
    size_t total_plain_len,
    uint8_t *wire_out /* total_plain_len + 16 bytes (tag appended) */
);

uint32_t ssh_openssh_chacha_decrypt_length(
    const uint8_t key[64],
    uint32_t seqno,
    const uint8_t enc_len[4]
);

bool ssh_openssh_chacha_decrypt_packet(
    const uint8_t key[64],
    uint32_t seqno,
    const uint8_t *enc_pkt, /* 4-byte enc_len || enc_payload[pkt_len] */
    size_t enc_len_plus_payload,
    const uint8_t tag[16],
    uint8_t *plain_payload_out /* pkt_len bytes (excludes 4-byte length) */
);

/* X25519 (RFC 7748) */
bool ssh_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
bool ssh_x25519_base(uint8_t out[32], const uint8_t scalar[32]);

/* Ed25519 (RFC 8032) */
bool ssh_ed25519_keypair(uint8_t pk[32], uint8_t sk[64], const uint8_t seed[32]);
bool ssh_ed25519_sign(
    uint8_t sig[64],
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t sk[64]
);
bool ssh_ed25519_verify(
    const uint8_t sig[64],
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t pk[32]
);

/* Base64 helpers */
size_t ssh_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap, bool pad);
bool ssh_b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap, size_t *out_len);

#endif
