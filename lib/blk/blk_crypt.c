#include "micros/blk_crypt.h"

#include <stddef.h>
#include <stdint.h>

static uint32_t load_le32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void store_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static uint64_t load_le64(const uint8_t *p)
{
    return (uint64_t)load_le32(p) | ((uint64_t)load_le32(p + 4) << 32);
}

static void store_le64(uint8_t *p, uint64_t v)
{
    store_le32(p, (uint32_t)v);
    store_le32(p + 4, (uint32_t)(v >> 32));
}

static void copy_bytes(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0; i < n; ++i) {
        d[i] = s[i];
    }
}

void micros_blk_crypt_zeroize(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;

    if (p == NULL) {
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        p[i] = 0U;
    }
}

bool micros_blk_crypt_ct_eq(const uint8_t *a, const uint8_t *b, size_t len)
{
    uint8_t diff = 0U;

    for (size_t i = 0; i < len; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0U;
}

/* ---------- RFC 7693 BLAKE2s ---------- */

struct blk_blake2s_ctx {
    uint32_t h[8];
    uint32_t t[2];
    uint8_t buf[64];
    size_t buf_len;
    size_t out_len;
};

static const uint32_t k_b2s_iv[8] = {
    0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
    0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U,
};

static const uint8_t k_b2s_sigma[10][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
    {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
    {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0},
};

static inline uint32_t rotr32(uint32_t x, unsigned int n)
{
    return (x >> n) | (x << (32U - n));
}

static inline uint32_t rotl32(uint32_t x, unsigned int n)
{
    return (x << n) | (x >> (32U - n));
}

#define B2S_G(v, a, b, c, d, x, y) \
    do { \
        (v)[a] += (v)[b] + (x); \
        (v)[d] = rotr32((v)[d] ^ (v)[a], 16U); \
        (v)[c] += (v)[d]; \
        (v)[b] = rotr32((v)[b] ^ (v)[c], 12U); \
        (v)[a] += (v)[b] + (y); \
        (v)[d] = rotr32((v)[d] ^ (v)[a], 8U); \
        (v)[c] += (v)[d]; \
        (v)[b] = rotr32((v)[b] ^ (v)[c], 7U); \
    } while (0)

static __attribute__((noinline)) void b2s_compress(
    struct blk_blake2s_ctx *ctx,
    const uint8_t block[64],
    uint32_t inc,
    bool last
)
{
    uint32_t v[16];
    uint32_t m[16];

    ctx->t[0] += inc;
    if (ctx->t[0] < inc) {
        ++ctx->t[1];
    }
    for (size_t i = 0; i < 8U; ++i) {
        v[i] = ctx->h[i];
        v[i + 8U] = k_b2s_iv[i];
    }
    v[12] ^= ctx->t[0];
    v[13] ^= ctx->t[1];
    if (last) {
        v[14] = ~v[14];
    }
    for (size_t i = 0; i < 16U; ++i) {
        m[i] = load_le32(&block[i * 4U]);
    }
    for (size_t r = 0; r < 10U; ++r) {
        const uint8_t *s = k_b2s_sigma[r];

        B2S_G(v, 0, 4, 8, 12, m[s[0]], m[s[1]]);
        B2S_G(v, 1, 5, 9, 13, m[s[2]], m[s[3]]);
        B2S_G(v, 2, 6, 10, 14, m[s[4]], m[s[5]]);
        B2S_G(v, 3, 7, 11, 15, m[s[6]], m[s[7]]);
        B2S_G(v, 0, 5, 10, 15, m[s[8]], m[s[9]]);
        B2S_G(v, 1, 6, 11, 12, m[s[10]], m[s[11]]);
        B2S_G(v, 2, 7, 8, 13, m[s[12]], m[s[13]]);
        B2S_G(v, 3, 4, 9, 14, m[s[14]], m[s[15]]);
    }
    for (size_t i = 0; i < 8U; ++i) {
        ctx->h[i] ^= v[i] ^ v[i + 8U];
    }
    micros_blk_crypt_zeroize(v, sizeof(v));
    micros_blk_crypt_zeroize(m, sizeof(m));
}

static void b2s_init(
    struct blk_blake2s_ctx *ctx,
    size_t out_len,
    const uint8_t *key,
    size_t key_len
)
{
    if (out_len == 0U || out_len > 32U) {
        out_len = 32U;
    }
    if (key == NULL) {
        key_len = 0U;
    }
    if (key_len > 32U) {
        key_len = 32U;
    }
    micros_blk_crypt_zeroize(ctx, sizeof(*ctx));
    ctx->out_len = out_len;
    for (size_t i = 0; i < 8U; ++i) {
        ctx->h[i] = k_b2s_iv[i];
    }
    ctx->h[0] ^= 0x01010000U ^ ((uint32_t)key_len << 8) ^ (uint32_t)out_len;
    if (key_len > 0U) {
        copy_bytes(ctx->buf, key, key_len);
        ctx->buf_len = 64U;
    }
}

static void b2s_update(struct blk_blake2s_ctx *ctx, const uint8_t *in, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (ctx->buf_len == 64U) {
            b2s_compress(ctx, ctx->buf, 64U, false);
            ctx->buf_len = 0U;
        }
        ctx->buf[ctx->buf_len++] = in[i];
    }
}

static void b2s_final(struct blk_blake2s_ctx *ctx, uint8_t *out)
{
    uint8_t full[32];

    for (size_t i = ctx->buf_len; i < 64U; ++i) {
        ctx->buf[i] = 0U;
    }
    b2s_compress(ctx, ctx->buf, (uint32_t)ctx->buf_len, true);
    for (size_t i = 0; i < 8U; ++i) {
        store_le32(&full[i * 4U], ctx->h[i]);
    }
    copy_bytes(out, full, ctx->out_len);
    micros_blk_crypt_zeroize(full, sizeof(full));
    micros_blk_crypt_zeroize(ctx, sizeof(*ctx));
}

void micros_blk_crypt_blake2s(
    uint8_t *out,
    size_t out_len,
    const uint8_t *key,
    size_t key_len,
    const uint8_t *in,
    size_t in_len
)
{
    struct blk_blake2s_ctx ctx;

    b2s_init(&ctx, out_len, key, key_len);
    if (in != NULL && in_len > 0U) {
        b2s_update(&ctx, in, in_len);
    }
    b2s_final(&ctx, out);
}

static void hmac_blake2s(
    uint8_t out[32],
    const uint8_t *key,
    size_t key_len,
    const uint8_t *in1,
    size_t len1,
    const uint8_t *in2,
    size_t len2
)
{
    uint8_t kblk[64];
    uint8_t pad[64];
    uint8_t inner[32];
    struct blk_blake2s_ctx ctx;

    micros_blk_crypt_zeroize(kblk, sizeof(kblk));
    if (key_len > 64U) {
        micros_blk_crypt_blake2s(kblk, 32U, NULL, 0U, key, key_len);
    } else if (key != NULL && key_len > 0U) {
        copy_bytes(kblk, key, key_len);
    }
    for (size_t i = 0; i < 64U; ++i) {
        pad[i] = (uint8_t)(kblk[i] ^ 0x36U);
    }
    b2s_init(&ctx, 32U, NULL, 0U);
    b2s_update(&ctx, pad, 64U);
    if (in1 != NULL && len1 > 0U) {
        b2s_update(&ctx, in1, len1);
    }
    if (in2 != NULL && len2 > 0U) {
        b2s_update(&ctx, in2, len2);
    }
    b2s_final(&ctx, inner);

    for (size_t i = 0; i < 64U; ++i) {
        pad[i] = (uint8_t)(kblk[i] ^ 0x5cU);
    }
    b2s_init(&ctx, 32U, NULL, 0U);
    b2s_update(&ctx, pad, 64U);
    b2s_update(&ctx, inner, 32U);
    b2s_final(&ctx, out);

    micros_blk_crypt_zeroize(kblk, sizeof(kblk));
    micros_blk_crypt_zeroize(pad, sizeof(pad));
    micros_blk_crypt_zeroize(inner, sizeof(inner));
}

void micros_blk_crypt_pbkdf2_blake2s(
    const uint8_t *pass,
    size_t pass_len,
    const uint8_t *salt,
    size_t salt_len,
    uint32_t iterations,
    uint8_t out_key[MICROS_BLK_CRYPT_KEY_BYTES]
)
{
    uint8_t u[32];
    uint8_t t[32];
    uint8_t ctr_be[4] = {0U, 0U, 0U, 1U};

    if (iterations == 0U) {
        iterations = 1U;
    }
    hmac_blake2s(u, pass, pass_len, salt, salt_len, ctr_be, sizeof(ctr_be));
    copy_bytes(t, u, 32U);
    for (uint32_t i = 1U; i < iterations; ++i) {
        hmac_blake2s(u, pass, pass_len, u, 32U, NULL, 0U);
        for (size_t j = 0; j < 32U; ++j) {
            t[j] ^= u[j];
        }
    }
    copy_bytes(out_key, t, 32U);
    micros_blk_crypt_zeroize(u, sizeof(u));
    micros_blk_crypt_zeroize(t, sizeof(t));
}

/* ---------- RFC 8439 ChaCha20-Poly1305 AEAD ---------- */

#define CC_QR(x, a, b, c, d) \
    do { \
        (x)[a] += (x)[b]; (x)[d] = rotl32((x)[d] ^ (x)[a], 16U); \
        (x)[c] += (x)[d]; (x)[b] = rotl32((x)[b] ^ (x)[c], 12U); \
        (x)[a] += (x)[b]; (x)[d] = rotl32((x)[d] ^ (x)[a], 8U); \
        (x)[c] += (x)[d]; (x)[b] = rotl32((x)[b] ^ (x)[c], 7U); \
    } while (0)

static __attribute__((noinline)) void chacha20_block(const uint32_t init[16], uint8_t out[64])
{
    uint32_t x[16];

    for (size_t i = 0; i < 16U; ++i) {
        x[i] = init[i];
    }
    for (size_t r = 0; r < 10U; ++r) {
        CC_QR(x, 0, 4, 8, 12);
        CC_QR(x, 1, 5, 9, 13);
        CC_QR(x, 2, 6, 10, 14);
        CC_QR(x, 3, 7, 11, 15);
        CC_QR(x, 0, 5, 10, 15);
        CC_QR(x, 1, 6, 11, 12);
        CC_QR(x, 2, 7, 8, 13);
        CC_QR(x, 3, 4, 9, 14);
    }
    for (size_t i = 0; i < 16U; ++i) {
        store_le32(&out[i * 4U], x[i] + init[i]);
    }
    micros_blk_crypt_zeroize(x, sizeof(x));
}

static void chacha20_init(
    uint32_t st[16],
    const uint8_t key[32],
    uint32_t counter,
    const uint8_t nonce[12]
)
{
    st[0] = 0x61707865U;
    st[1] = 0x3320646eU;
    st[2] = 0x79622d32U;
    st[3] = 0x6b206574U;
    for (size_t i = 0; i < 8U; ++i) {
        st[4U + i] = load_le32(&key[i * 4U]);
    }
    st[12] = counter;
    st[13] = load_le32(&nonce[0]);
    st[14] = load_le32(&nonce[4]);
    st[15] = load_le32(&nonce[8]);
}

static void chacha20_xor(
    const uint8_t key[32],
    const uint8_t nonce[12],
    uint32_t start_ctr,
    const uint8_t *in,
    uint8_t *out,
    size_t len
)
{
    uint32_t st[16];
    uint8_t ks[64];
    size_t off = 0U;

    chacha20_init(st, key, start_ctr, nonce);
    while (off < len) {
        size_t take = len - off;

        if (take > 64U) {
            take = 64U;
        }
        chacha20_block(st, ks);
        ++st[12];
        for (size_t i = 0; i < take; ++i) {
            out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
        }
        off += take;
    }
    micros_blk_crypt_zeroize(st, sizeof(st));
    micros_blk_crypt_zeroize(ks, sizeof(ks));
}

struct blk_poly1305 {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t buf[16];
    size_t buf_len;
};

static void poly_init(struct blk_poly1305 *st, const uint8_t key[32])
{
    micros_blk_crypt_zeroize(st, sizeof(*st));
    st->r[0] = (load_le32(&key[0])) & 0x03ffffffU;
    st->r[1] = (load_le32(&key[3]) >> 2) & 0x03ffff03U;
    st->r[2] = (load_le32(&key[6]) >> 4) & 0x03ffc0ffU;
    st->r[3] = (load_le32(&key[9]) >> 6) & 0x03f03fffU;
    st->r[4] = (load_le32(&key[12]) >> 8) & 0x000fffffU;
    st->pad[0] = load_le32(&key[16]);
    st->pad[1] = load_le32(&key[20]);
    st->pad[2] = load_le32(&key[24]);
    st->pad[3] = load_le32(&key[28]);
}

static __attribute__((noinline)) void poly_block(
    struct blk_poly1305 *st,
    const uint8_t blk[16],
    uint32_t hibit
)
{
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t s1 = r1 * 5U, s2 = r2 * 5U, s3 = r3 * 5U, s4 = r4 * 5U;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint64_t d0, d1, d2, d3, d4;
    uint32_t c;

    h0 += (load_le32(&blk[0])) & 0x03ffffffU;
    h1 += (load_le32(&blk[3]) >> 2) & 0x03ffffffU;
    h2 += (load_le32(&blk[6]) >> 4) & 0x03ffffffU;
    h3 += (load_le32(&blk[9]) >> 6) & 0x03ffffffU;
    h4 += (load_le32(&blk[12]) >> 8) | hibit;

    d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3
        + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4
        + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0
        + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1
        + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2
        + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x03ffffffU; d1 += c;
    c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x03ffffffU; d2 += c;
    c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x03ffffffU; d3 += c;
    c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x03ffffffU; d4 += c;
    c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x03ffffffU; h0 += c * 5U;
    c = h0 >> 26; h0 &= 0x03ffffffU; h1 += c;

    st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static void poly_update(struct blk_poly1305 *st, const uint8_t *msg, size_t len)
{
    size_t i = 0U;

    if (st->buf_len > 0U) {
        while (i < len && st->buf_len < 16U) {
            st->buf[st->buf_len++] = msg[i++];
        }
        if (st->buf_len == 16U) {
            poly_block(st, st->buf, 1U << 24);
            st->buf_len = 0U;
        }
    }
    while (len - i >= 16U) {
        poly_block(st, &msg[i], 1U << 24);
        i += 16U;
    }
    while (i < len) {
        st->buf[st->buf_len++] = msg[i++];
    }
}

static void poly_finish(struct blk_poly1305 *st, uint8_t tag[16])
{
    uint32_t h0, h1, h2, h3, h4, c;
    uint32_t g0, g1, g2, g3, g4, mask;
    uint64_t f;

    if (st->buf_len > 0U) {
        st->buf[st->buf_len++] = 1U;
        while (st->buf_len < 16U) {
            st->buf[st->buf_len++] = 0U;
        }
        poly_block(st, st->buf, 0U);
    }
    h0 = st->h[0]; h1 = st->h[1]; h2 = st->h[2]; h3 = st->h[3]; h4 = st->h[4];
    c = h1 >> 26; h1 &= 0x03ffffffU; h2 += c;
    c = h2 >> 26; h2 &= 0x03ffffffU; h3 += c;
    c = h3 >> 26; h3 &= 0x03ffffffU; h4 += c;
    c = h4 >> 26; h4 &= 0x03ffffffU; h0 += c * 5U;
    c = h0 >> 26; h0 &= 0x03ffffffU; h1 += c;

    g0 = h0 + 5U; c = g0 >> 26; g0 &= 0x03ffffffU;
    g1 = h1 + c;  c = g1 >> 26; g1 &= 0x03ffffffU;
    g2 = h2 + c;  c = g2 >> 26; g2 &= 0x03ffffffU;
    g3 = h3 + c;  c = g3 >> 26; g3 &= 0x03ffffffU;
    g4 = h4 + c - (1U << 26);

    mask = (g4 >> 31) - 1U;
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);

    h0 = (h0) | (h1 << 26);
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);

    f = (uint64_t)h0 + st->pad[0]; h0 = (uint32_t)f;
    f = (uint64_t)h1 + st->pad[1] + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + st->pad[2] + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + st->pad[3] + (f >> 32); h3 = (uint32_t)f;

    store_le32(&tag[0], h0);
    store_le32(&tag[4], h1);
    store_le32(&tag[8], h2);
    store_le32(&tag[12], h3);
    micros_blk_crypt_zeroize(st, sizeof(*st));
}

static void aead_compute_tag(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    uint8_t tag[16]
)
{
    uint32_t st[16];
    uint8_t otk[64];
    uint8_t zeros[16] = {0};
    uint8_t lens[16];
    struct blk_poly1305 p;

    chacha20_init(st, key, 0U, nonce);
    chacha20_block(st, otk);
    poly_init(&p, otk);
    if (aad != NULL && aad_len > 0U) {
        poly_update(&p, aad, aad_len);
        if ((aad_len & 15U) != 0U) {
            poly_update(&p, zeros, 16U - (aad_len & 15U));
        }
    }
    if (ct != NULL && ct_len > 0U) {
        poly_update(&p, ct, ct_len);
        if ((ct_len & 15U) != 0U) {
            poly_update(&p, zeros, 16U - (ct_len & 15U));
        }
    }
    store_le64(&lens[0], (uint64_t)aad_len);
    store_le64(&lens[8], (uint64_t)ct_len);
    poly_update(&p, lens, 16U);
    poly_finish(&p, tag);
    micros_blk_crypt_zeroize(st, sizeof(st));
    micros_blk_crypt_zeroize(otk, sizeof(otk));
}

void micros_blk_crypt_aead_seal(
    const uint8_t key[MICROS_BLK_CRYPT_KEY_BYTES],
    const uint8_t nonce[MICROS_BLK_CRYPT_NONCE_BYTES],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *pt,
    size_t len,
    uint8_t *ct,
    uint8_t tag[MICROS_BLK_CRYPT_TAG_BYTES]
)
{
    if (len > 0U) {
        chacha20_xor(key, nonce, 1U, pt, ct, len);
    }
    aead_compute_tag(key, nonce, aad, aad_len, ct, len, tag);
}

bool micros_blk_crypt_aead_open(
    const uint8_t key[MICROS_BLK_CRYPT_KEY_BYTES],
    const uint8_t nonce[MICROS_BLK_CRYPT_NONCE_BYTES],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t len,
    const uint8_t tag[MICROS_BLK_CRYPT_TAG_BYTES],
    uint8_t *pt
)
{
    uint8_t expected[16];
    bool ok;

    aead_compute_tag(key, nonce, aad, aad_len, ct, len, expected);
    ok = micros_blk_crypt_ct_eq(expected, tag, 16U);
    micros_blk_crypt_zeroize(expected, sizeof(expected));
    if (!ok) {
        if (pt != NULL && len > 0U) {
            micros_blk_crypt_zeroize(pt, len);
        }
        return false;
    }
    if (len > 0U) {
        chacha20_xor(key, nonce, 1U, ct, pt, len);
    }
    return true;
}

/* ---------- MCRYPT1 Volume Format & Per-Block AEAD ---------- */

bool micros_blk_crypt_calc_geometry(
    uint64_t backing_blocks,
    uint64_t *tag_blocks_out,
    uint64_t *data_blocks_out
)
{
    if (backing_blocks < MICROS_BLK_CRYPT_MIN_BACKING_BLOCKS
        || backing_blocks > UINT64_MAX / (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE) {
        return false;
    }
    /* Find max data_blocks N such that 1 + ceil(N / 128) + N <= backing_blocks,
     * computing the initial estimate overflow-free for all 64-bit inputs. */
    uint64_t avail = backing_blocks - 1U;
    uint64_t n = (avail / 129U) * 128U + ((avail % 129U) * 128U) / 129U;

    while (n > 0U) {
        uint64_t t = ((n - 1U) / 128U) + 1U;

        if (t <= avail && n <= avail - t) {
            while (n < avail) {
                uint64_t n2 = n + 1U;
                uint64_t t2 = ((n2 - 1U) / 128U) + 1U;

                if (t2 <= avail && n2 <= avail - t2) {
                    n = n2;
                    t = t2;
                } else {
                    break;
                }
            }
            if (tag_blocks_out != NULL) {
                *tag_blocks_out = t;
            }
            if (data_blocks_out != NULL) {
                *data_blocks_out = n;
            }
            return true;
        }
        --n;
    }
    return false;
}

static void derive_hdr_mac_key(
    const uint8_t master_key[32],
    const uint8_t uuid[16],
    uint8_t out_key[32]
)
{
    uint8_t msg[31];
    static const char tag_str[15] = "MCRYPT1-HDR-KEY";

    copy_bytes(&msg[0], tag_str, 15U);
    copy_bytes(&msg[15], uuid, 16U);
    micros_blk_crypt_blake2s(out_key, 32U, master_key, 32U, msg, sizeof(msg));
    micros_blk_crypt_zeroize(msg, sizeof(msg));
}

static void derive_block_key(
    const uint8_t master_key[32],
    const uint8_t uuid[16],
    uint64_t block_index,
    uint8_t out_key[32]
)
{
    uint8_t msg[39];
    static const char tag_str[15] = "MCRYPT1-BLK-KEY";

    copy_bytes(&msg[0], tag_str, 15U);
    copy_bytes(&msg[15], uuid, 16U);
    store_le64(&msg[31], block_index);
    micros_blk_crypt_blake2s(out_key, 32U, master_key, 32U, msg, sizeof(msg));
    micros_blk_crypt_zeroize(msg, sizeof(msg));
}

static void build_keyslot_aad(
    uint32_t slot_index,
    const uint8_t uuid[16],
    uint8_t aad[35]
)
{
    static const char tag_str[15] = "MCRYPT1-KEYSLOT";

    copy_bytes(&aad[0], tag_str, 15U);
    store_le32(&aad[15], slot_index);
    copy_bytes(&aad[19], uuid, 16U);
}

static void serialize_header_body(
    const struct micros_blk_crypt_header *hdr,
    uint8_t block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    micros_blk_crypt_zeroize(block, MICROS_BLK_CRYPT_BLOCK_SIZE);
    block[0] = MICROS_BLK_CRYPT_MAGIC_0;
    block[1] = MICROS_BLK_CRYPT_MAGIC_1;
    block[2] = MICROS_BLK_CRYPT_MAGIC_2;
    block[3] = MICROS_BLK_CRYPT_MAGIC_3;
    block[4] = MICROS_BLK_CRYPT_MAGIC_4;
    block[5] = MICROS_BLK_CRYPT_MAGIC_5;
    block[6] = MICROS_BLK_CRYPT_MAGIC_6;
    block[7] = MICROS_BLK_CRYPT_MAGIC_7;
    store_le32(&block[8], hdr->version);
    store_le32(&block[12], hdr->cipher_id);
    store_le32(&block[16], hdr->kdf_id);
    store_le32(&block[20], hdr->block_size);
    store_le64(&block[24], hdr->backing_blocks);
    store_le64(&block[32], hdr->tag_blocks);
    store_le64(&block[40], hdr->data_blocks);
    copy_bytes(&block[48], hdr->uuid, MICROS_BLK_CRYPT_UUID_BYTES);

    size_t off = 64U;
    for (uint32_t i = 0U; i < MICROS_BLK_CRYPT_KEYSLOTS; ++i) {
        const struct micros_blk_crypt_keyslot *ks = &hdr->slots[i];

        store_le32(&block[off + 0U], ks->state);
        store_le32(&block[off + 4U], ks->iterations);
        copy_bytes(&block[off + 8U], ks->salt, MICROS_BLK_CRYPT_SALT_BYTES);
        copy_bytes(&block[off + 40U], ks->nonce, MICROS_BLK_CRYPT_NONCE_BYTES);
        copy_bytes(&block[off + 56U], ks->wrapped_key, MICROS_BLK_CRYPT_KEY_BYTES);
        copy_bytes(&block[off + 88U], ks->wrap_tag, MICROS_BLK_CRYPT_TAG_BYTES);
        off += 104U;
    }
}

enum micros_blk_crypt_error micros_blk_crypt_encode_header(
    const struct micros_blk_crypt_header *hdr,
    const uint8_t master_key[MICROS_BLK_CRYPT_KEY_BYTES],
    uint8_t header_block_out[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    uint8_t mac_key[32];

    if (hdr == NULL || master_key == NULL || header_block_out == NULL) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    serialize_header_body(hdr, header_block_out);
    derive_hdr_mac_key(master_key, hdr->uuid, mac_key);
    micros_blk_crypt_blake2s(
        &header_block_out[MICROS_BLK_CRYPT_BLOCK_SIZE - MICROS_BLK_CRYPT_MAC_BYTES],
        MICROS_BLK_CRYPT_MAC_BYTES,
        mac_key,
        sizeof(mac_key),
        header_block_out,
        MICROS_BLK_CRYPT_BLOCK_SIZE - MICROS_BLK_CRYPT_MAC_BYTES
    );
    micros_blk_crypt_zeroize(mac_key, sizeof(mac_key));
    return MICROS_BLK_CRYPT_OK;
}

enum micros_blk_crypt_error micros_blk_crypt_format_header(
    uint64_t backing_blocks,
    uint32_t iterations,
    const uint8_t uuid[MICROS_BLK_CRYPT_UUID_BYTES],
    const uint8_t master_key[MICROS_BLK_CRYPT_KEY_BYTES],
    const uint8_t salt[MICROS_BLK_CRYPT_SALT_BYTES],
    const uint8_t nonce[MICROS_BLK_CRYPT_NONCE_BYTES],
    const uint8_t *passphrase,
    size_t pass_len,
    uint8_t header_block_out[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    struct micros_blk_crypt_header hdr;
    uint64_t tag_blocks = 0U;
    uint64_t data_blocks = 0U;
    uint8_t kek[32];
    uint8_t aad[35];

    if (
        uuid == NULL || master_key == NULL || salt == NULL || nonce == NULL
        || passphrase == NULL || pass_len == 0U || header_block_out == NULL
        || iterations == 0U || iterations > MICROS_BLK_CRYPT_MAX_ITERS
    ) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    if (!micros_blk_crypt_calc_geometry(backing_blocks, &tag_blocks, &data_blocks)) {
        return MICROS_BLK_CRYPT_ERR_RANGE;
    }
    micros_blk_crypt_zeroize(&hdr, sizeof(hdr));
    hdr.version = MICROS_BLK_CRYPT_VERSION;
    hdr.cipher_id = MICROS_BLK_CRYPT_CIPHER_CHACHA20_POLY1305;
    hdr.kdf_id = MICROS_BLK_CRYPT_KDF_PBKDF2_BLAKE2S;
    hdr.block_size = MICROS_BLK_CRYPT_BLOCK_SIZE;
    hdr.backing_blocks = backing_blocks;
    hdr.tag_blocks = tag_blocks;
    hdr.data_blocks = data_blocks;
    copy_bytes(hdr.uuid, uuid, MICROS_BLK_CRYPT_UUID_BYTES);

    hdr.slots[0].state = 1U;
    hdr.slots[0].iterations = iterations;
    copy_bytes(hdr.slots[0].salt, salt, MICROS_BLK_CRYPT_SALT_BYTES);
    copy_bytes(hdr.slots[0].nonce, nonce, MICROS_BLK_CRYPT_NONCE_BYTES);

    micros_blk_crypt_pbkdf2_blake2s(
        passphrase, pass_len, salt, MICROS_BLK_CRYPT_SALT_BYTES, iterations, kek
    );
    build_keyslot_aad(0U, uuid, aad);
    micros_blk_crypt_aead_seal(
        kek,
        nonce,
        aad,
        sizeof(aad),
        master_key,
        MICROS_BLK_CRYPT_KEY_BYTES,
        hdr.slots[0].wrapped_key,
        hdr.slots[0].wrap_tag
    );
    micros_blk_crypt_zeroize(kek, sizeof(kek));
    micros_blk_crypt_zeroize(aad, sizeof(aad));

    enum micros_blk_crypt_error err = micros_blk_crypt_encode_header(&hdr, master_key, header_block_out);
    micros_blk_crypt_zeroize(&hdr, sizeof(hdr));
    return err;
}

enum micros_blk_crypt_error micros_blk_crypt_parse_header(
    const uint8_t header_block[MICROS_BLK_CRYPT_BLOCK_SIZE],
    struct micros_blk_crypt_header *hdr_out
)
{
    struct micros_blk_crypt_header hdr;
    uint64_t exp_tags = 0U;
    uint64_t exp_data = 0U;

    if (header_block == NULL || hdr_out == NULL) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    if (
        header_block[0] != MICROS_BLK_CRYPT_MAGIC_0
        || header_block[1] != MICROS_BLK_CRYPT_MAGIC_1
        || header_block[2] != MICROS_BLK_CRYPT_MAGIC_2
        || header_block[3] != MICROS_BLK_CRYPT_MAGIC_3
        || header_block[4] != MICROS_BLK_CRYPT_MAGIC_4
        || header_block[5] != MICROS_BLK_CRYPT_MAGIC_5
        || header_block[6] != MICROS_BLK_CRYPT_MAGIC_6
        || header_block[7] != MICROS_BLK_CRYPT_MAGIC_7
    ) {
        return MICROS_BLK_CRYPT_ERR_FORMAT;
    }
    micros_blk_crypt_zeroize(&hdr, sizeof(hdr));
    hdr.version = load_le32(&header_block[8]);
    hdr.cipher_id = load_le32(&header_block[12]);
    hdr.kdf_id = load_le32(&header_block[16]);
    hdr.block_size = load_le32(&header_block[20]);
    hdr.backing_blocks = load_le64(&header_block[24]);
    hdr.tag_blocks = load_le64(&header_block[32]);
    hdr.data_blocks = load_le64(&header_block[40]);
    copy_bytes(hdr.uuid, &header_block[48], MICROS_BLK_CRYPT_UUID_BYTES);

    if (
        hdr.version != MICROS_BLK_CRYPT_VERSION
        || hdr.cipher_id != MICROS_BLK_CRYPT_CIPHER_CHACHA20_POLY1305
        || hdr.kdf_id != MICROS_BLK_CRYPT_KDF_PBKDF2_BLAKE2S
        || hdr.block_size != MICROS_BLK_CRYPT_BLOCK_SIZE
        || !micros_blk_crypt_calc_geometry(hdr.backing_blocks, &exp_tags, &exp_data)
        || hdr.tag_blocks != exp_tags
        || hdr.data_blocks != exp_data
    ) {
        return MICROS_BLK_CRYPT_ERR_FORMAT;
    }

    size_t off = 64U;
    for (uint32_t i = 0U; i < MICROS_BLK_CRYPT_KEYSLOTS; ++i) {
        struct micros_blk_crypt_keyslot *ks = &hdr.slots[i];

        ks->state = load_le32(&header_block[off + 0U]);
        ks->iterations = load_le32(&header_block[off + 4U]);
        copy_bytes(ks->salt, &header_block[off + 8U], MICROS_BLK_CRYPT_SALT_BYTES);
        copy_bytes(ks->nonce, &header_block[off + 40U], MICROS_BLK_CRYPT_NONCE_BYTES);
        copy_bytes(ks->wrapped_key, &header_block[off + 56U], MICROS_BLK_CRYPT_KEY_BYTES);
        copy_bytes(ks->wrap_tag, &header_block[off + 88U], MICROS_BLK_CRYPT_TAG_BYTES);
        if (ks->state > 1U) {
            return MICROS_BLK_CRYPT_ERR_FORMAT;
        }
        if (ks->state == 1U && (ks->iterations == 0U || ks->iterations > MICROS_BLK_CRYPT_MAX_ITERS)) {
            return MICROS_BLK_CRYPT_ERR_FORMAT;
        }
        off += 104U;
    }
    copy_bytes(
        hdr.header_mac,
        &header_block[MICROS_BLK_CRYPT_BLOCK_SIZE - MICROS_BLK_CRYPT_MAC_BYTES],
        MICROS_BLK_CRYPT_MAC_BYTES
    );
    *hdr_out = hdr;
    return MICROS_BLK_CRYPT_OK;
}

enum micros_blk_crypt_error micros_blk_crypt_unlock_passphrase(
    const uint8_t header_block[MICROS_BLK_CRYPT_BLOCK_SIZE],
    const uint8_t *passphrase,
    size_t pass_len,
    struct micros_blk_crypt_header *hdr_out,
    uint8_t master_key_out[MICROS_BLK_CRYPT_KEY_BYTES],
    uint32_t *slot_out
)
{
    struct micros_blk_crypt_header hdr;
    enum micros_blk_crypt_error err;
    uint8_t kek[32];
    uint8_t aad[35];
    uint8_t candidate[32];
    uint8_t mac_key[32];
    uint8_t exp_mac[32];

    if (header_block == NULL || passphrase == NULL || pass_len == 0U || master_key_out == NULL) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    err = micros_blk_crypt_parse_header(header_block, &hdr);
    if (err != MICROS_BLK_CRYPT_OK) {
        return err;
    }
    for (uint32_t i = 0U; i < MICROS_BLK_CRYPT_KEYSLOTS; ++i) {
        if (hdr.slots[i].state != 1U) {
            continue;
        }
        micros_blk_crypt_pbkdf2_blake2s(
            passphrase,
            pass_len,
            hdr.slots[i].salt,
            MICROS_BLK_CRYPT_SALT_BYTES,
            hdr.slots[i].iterations,
            kek
        );
        build_keyslot_aad(i, hdr.uuid, aad);
        bool unwrapped = micros_blk_crypt_aead_open(
            kek,
            hdr.slots[i].nonce,
            aad,
            sizeof(aad),
            hdr.slots[i].wrapped_key,
            MICROS_BLK_CRYPT_KEY_BYTES,
            hdr.slots[i].wrap_tag,
            candidate
        );
        micros_blk_crypt_zeroize(kek, sizeof(kek));
        micros_blk_crypt_zeroize(aad, sizeof(aad));
        if (!unwrapped) {
            continue;
        }
        derive_hdr_mac_key(candidate, hdr.uuid, mac_key);
        micros_blk_crypt_blake2s(
            exp_mac,
            MICROS_BLK_CRYPT_MAC_BYTES,
            mac_key,
            sizeof(mac_key),
            header_block,
            MICROS_BLK_CRYPT_BLOCK_SIZE - MICROS_BLK_CRYPT_MAC_BYTES
        );
        bool mac_ok = micros_blk_crypt_ct_eq(exp_mac, hdr.header_mac, MICROS_BLK_CRYPT_MAC_BYTES);
        micros_blk_crypt_zeroize(mac_key, sizeof(mac_key));
        micros_blk_crypt_zeroize(exp_mac, sizeof(exp_mac));
        if (!mac_ok) {
            micros_blk_crypt_zeroize(candidate, sizeof(candidate));
            return MICROS_BLK_CRYPT_ERR_AUTH;
        }
        copy_bytes(master_key_out, candidate, MICROS_BLK_CRYPT_KEY_BYTES);
        micros_blk_crypt_zeroize(candidate, sizeof(candidate));
        if (hdr_out != NULL) {
            *hdr_out = hdr;
        }
        if (slot_out != NULL) {
            *slot_out = i;
        }
        return MICROS_BLK_CRYPT_OK;
    }
    micros_blk_crypt_zeroize(master_key_out, MICROS_BLK_CRYPT_KEY_BYTES);
    return MICROS_BLK_CRYPT_ERR_AUTH;
}

enum micros_blk_crypt_error micros_blk_crypt_add_keyslot(
    uint8_t header_block[MICROS_BLK_CRYPT_BLOCK_SIZE],
    const uint8_t *existing_pass,
    size_t existing_len,
    const uint8_t *new_pass,
    size_t new_len,
    uint32_t new_iterations,
    const uint8_t new_salt[MICROS_BLK_CRYPT_SALT_BYTES],
    const uint8_t new_nonce[MICROS_BLK_CRYPT_NONCE_BYTES],
    uint32_t *new_slot_out
)
{
    struct micros_blk_crypt_header hdr;
    uint8_t master_key[32];
    uint8_t kek[32];
    uint8_t aad[35];
    enum micros_blk_crypt_error err;
    uint32_t free_slot = MICROS_BLK_CRYPT_KEYSLOTS;

    if (
        header_block == NULL || existing_pass == NULL || existing_len == 0U
        || new_pass == NULL || new_len == 0U || new_salt == NULL || new_nonce == NULL
        || new_iterations == 0U || new_iterations > MICROS_BLK_CRYPT_MAX_ITERS
    ) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    err = micros_blk_crypt_unlock_passphrase(
        header_block, existing_pass, existing_len, &hdr, master_key, NULL
    );
    if (err != MICROS_BLK_CRYPT_OK) {
        return err;
    }
    for (uint32_t i = 0U; i < MICROS_BLK_CRYPT_KEYSLOTS; ++i) {
        if (hdr.slots[i].state == 0U) {
            free_slot = i;
            break;
        }
    }
    if (free_slot >= MICROS_BLK_CRYPT_KEYSLOTS) {
        micros_blk_crypt_zeroize(master_key, sizeof(master_key));
        return MICROS_BLK_CRYPT_ERR_NO_SLOT;
    }
    hdr.slots[free_slot].state = 1U;
    hdr.slots[free_slot].iterations = new_iterations;
    copy_bytes(hdr.slots[free_slot].salt, new_salt, MICROS_BLK_CRYPT_SALT_BYTES);
    copy_bytes(hdr.slots[free_slot].nonce, new_nonce, MICROS_BLK_CRYPT_NONCE_BYTES);

    micros_blk_crypt_pbkdf2_blake2s(
        new_pass, new_len, new_salt, MICROS_BLK_CRYPT_SALT_BYTES, new_iterations, kek
    );
    build_keyslot_aad(free_slot, hdr.uuid, aad);
    micros_blk_crypt_aead_seal(
        kek,
        new_nonce,
        aad,
        sizeof(aad),
        master_key,
        MICROS_BLK_CRYPT_KEY_BYTES,
        hdr.slots[free_slot].wrapped_key,
        hdr.slots[free_slot].wrap_tag
    );
    micros_blk_crypt_zeroize(kek, sizeof(kek));
    micros_blk_crypt_zeroize(aad, sizeof(aad));

    err = micros_blk_crypt_encode_header(&hdr, master_key, header_block);
    micros_blk_crypt_zeroize(master_key, sizeof(master_key));
    micros_blk_crypt_zeroize(&hdr, sizeof(hdr));
    if (err == MICROS_BLK_CRYPT_OK && new_slot_out != NULL) {
        *new_slot_out = free_slot;
    }
    return err;
}

enum micros_blk_crypt_error micros_blk_crypt_kill_keyslot(
    uint8_t header_block[MICROS_BLK_CRYPT_BLOCK_SIZE],
    const uint8_t *existing_pass,
    size_t existing_len,
    uint32_t kill_slot
)
{
    struct micros_blk_crypt_header hdr;
    uint8_t master_key[32];
    enum micros_blk_crypt_error err;
    uint32_t active = 0U;

    if (
        header_block == NULL || existing_pass == NULL || existing_len == 0U
        || kill_slot >= MICROS_BLK_CRYPT_KEYSLOTS
    ) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    err = micros_blk_crypt_unlock_passphrase(
        header_block, existing_pass, existing_len, &hdr, master_key, NULL
    );
    if (err != MICROS_BLK_CRYPT_OK) {
        return err;
    }
    if (hdr.slots[kill_slot].state != 1U) {
        micros_blk_crypt_zeroize(master_key, sizeof(master_key));
        return MICROS_BLK_CRYPT_ERR_NO_SLOT;
    }
    for (uint32_t i = 0U; i < MICROS_BLK_CRYPT_KEYSLOTS; ++i) {
        if (hdr.slots[i].state == 1U) {
            ++active;
        }
    }
    if (active <= 1U) {
        micros_blk_crypt_zeroize(master_key, sizeof(master_key));
        return MICROS_BLK_CRYPT_ERR_LAST_SLOT;
    }
    micros_blk_crypt_zeroize(&hdr.slots[kill_slot], sizeof(hdr.slots[kill_slot]));
    err = micros_blk_crypt_encode_header(&hdr, master_key, header_block);
    micros_blk_crypt_zeroize(master_key, sizeof(master_key));
    micros_blk_crypt_zeroize(&hdr, sizeof(hdr));
    return err;
}

void micros_blk_crypt_encode_tag_entry(
    const struct micros_blk_crypt_tag_entry *entry,
    uint8_t out[32]
)
{
    copy_bytes(&out[0], entry->tag, MICROS_BLK_CRYPT_TAG_BYTES);
    store_le64(&out[16], entry->counter);
    store_le64(&out[24], entry->reserved);
}

void micros_blk_crypt_decode_tag_entry(
    const uint8_t in[32],
    struct micros_blk_crypt_tag_entry *entry_out
)
{
    copy_bytes(entry_out->tag, &in[0], MICROS_BLK_CRYPT_TAG_BYTES);
    entry_out->counter = load_le64(&in[16]);
    entry_out->reserved = load_le64(&in[24]);
}

enum micros_blk_crypt_error micros_blk_crypt_encrypt_block(
    const uint8_t master_key[MICROS_BLK_CRYPT_KEY_BYTES],
    const uint8_t uuid[MICROS_BLK_CRYPT_UUID_BYTES],
    uint64_t block_index,
    uint64_t new_counter,
    const uint8_t pt[MICROS_BLK_CRYPT_BLOCK_SIZE],
    uint8_t ct[MICROS_BLK_CRYPT_BLOCK_SIZE],
    struct micros_blk_crypt_tag_entry *tag_out
)
{
    uint8_t block_key[32];
    uint8_t nonce[12];
    uint8_t aad[32];

    if (
        master_key == NULL || uuid == NULL || pt == NULL || ct == NULL
        || tag_out == NULL || new_counter == 0U
    ) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    derive_block_key(master_key, uuid, block_index, block_key);
    store_le32(&nonce[0], 0U);
    store_le64(&nonce[4], new_counter);
    copy_bytes(&aad[0], uuid, 16U);
    store_le64(&aad[16], block_index);
    store_le64(&aad[24], new_counter);

    micros_blk_crypt_aead_seal(
        block_key,
        nonce,
        aad,
        sizeof(aad),
        pt,
        MICROS_BLK_CRYPT_BLOCK_SIZE,
        ct,
        tag_out->tag
    );
    tag_out->counter = new_counter;
    tag_out->reserved = 0U;
    micros_blk_crypt_zeroize(block_key, sizeof(block_key));
    return MICROS_BLK_CRYPT_OK;
}

enum micros_blk_crypt_error micros_blk_crypt_decrypt_block(
    const uint8_t master_key[MICROS_BLK_CRYPT_KEY_BYTES],
    const uint8_t uuid[MICROS_BLK_CRYPT_UUID_BYTES],
    uint64_t block_index,
    const struct micros_blk_crypt_tag_entry *tag_in,
    const uint8_t ct[MICROS_BLK_CRYPT_BLOCK_SIZE],
    uint8_t pt[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    uint8_t block_key[32];
    uint8_t nonce[12];
    uint8_t aad[32];

    if (
        master_key == NULL || uuid == NULL || tag_in == NULL || ct == NULL || pt == NULL
    ) {
        return MICROS_BLK_CRYPT_ERR_ARG;
    }
    if (tag_in->reserved != 0U) {
        micros_blk_crypt_zeroize(pt, MICROS_BLK_CRYPT_BLOCK_SIZE);
        return MICROS_BLK_CRYPT_ERR_AUTH;
    }
    if (tag_in->counter == 0U) {
        uint8_t nonzero = 0U;

        for (size_t i = 0; i < MICROS_BLK_CRYPT_TAG_BYTES; ++i) {
            nonzero |= tag_in->tag[i];
        }
        for (size_t i = 0; i < MICROS_BLK_CRYPT_BLOCK_SIZE; ++i) {
            nonzero |= ct[i];
        }
        micros_blk_crypt_zeroize(pt, MICROS_BLK_CRYPT_BLOCK_SIZE);
        return nonzero == 0U ? MICROS_BLK_CRYPT_OK : MICROS_BLK_CRYPT_ERR_AUTH;
    }
    derive_block_key(master_key, uuid, block_index, block_key);
    store_le32(&nonce[0], 0U);
    store_le64(&nonce[4], tag_in->counter);
    copy_bytes(&aad[0], uuid, 16U);
    store_le64(&aad[16], block_index);
    store_le64(&aad[24], tag_in->counter);

    bool ok = micros_blk_crypt_aead_open(
        block_key,
        nonce,
        aad,
        sizeof(aad),
        ct,
        MICROS_BLK_CRYPT_BLOCK_SIZE,
        tag_in->tag,
        pt
    );
    micros_blk_crypt_zeroize(block_key, sizeof(block_key));
    return ok ? MICROS_BLK_CRYPT_OK : MICROS_BLK_CRYPT_ERR_AUTH;
}

void micros_mcrypt_zeroize(void *ptr, size_t len)
{
    micros_blk_crypt_zeroize(ptr, len);
}

int micros_mcrypt_format_block(
    uint64_t backing_blocks,
    uint32_t iterations,
    const uint8_t uuid[16],
    const uint8_t master_key[32],
    const uint8_t salt[32],
    const uint8_t nonce[12],
    const uint8_t *pass,
    size_t pass_len,
    uint8_t header_block_out[4096],
    uint64_t *data_blocks_out
)
{
    enum micros_blk_crypt_error err = micros_blk_crypt_format_header(
        backing_blocks, iterations, uuid, master_key, salt, nonce, pass, pass_len, header_block_out
    );

    if (err == MICROS_BLK_CRYPT_OK && data_blocks_out != NULL) {
        uint64_t tb = 0U;

        (void)micros_blk_crypt_calc_geometry(backing_blocks, &tb, data_blocks_out);
    }
    return (int)err;
}

int micros_mcrypt_inspect_block(
    const uint8_t header_block[4096],
    uint32_t *version_out,
    uint32_t *sector_size_out,
    uint64_t *backing_blocks_out,
    uint64_t *tag_blocks_out,
    uint64_t *data_blocks_out,
    uint8_t uuid_out[16],
    uint32_t slot_state_out[2],
    uint32_t slot_iters_out[2]
)
{
    struct micros_blk_crypt_header hdr;
    enum micros_blk_crypt_error err = micros_blk_crypt_parse_header(header_block, &hdr);

    if (err != MICROS_BLK_CRYPT_OK) {
        return (int)err;
    }
    if (version_out != NULL) *version_out = hdr.version;
    if (sector_size_out != NULL) *sector_size_out = hdr.block_size;
    if (backing_blocks_out != NULL) *backing_blocks_out = hdr.backing_blocks;
    if (tag_blocks_out != NULL) *tag_blocks_out = hdr.tag_blocks;
    if (data_blocks_out != NULL) *data_blocks_out = hdr.data_blocks;
    if (uuid_out != NULL) copy_bytes(uuid_out, hdr.uuid, MICROS_BLK_CRYPT_UUID_BYTES);
    for (size_t s = 0U; s < MICROS_BLK_CRYPT_KEYSLOTS; ++s) {
        if (slot_state_out != NULL) slot_state_out[s] = hdr.slots[s].state;
        if (slot_iters_out != NULL) slot_iters_out[s] = hdr.slots[s].iterations;
    }
    micros_blk_crypt_zeroize(&hdr, sizeof(hdr));
    return 0;
}

int micros_mcrypt_add_keyslot_block(
    uint8_t header_block[4096],
    const uint8_t *existing_pass,
    size_t existing_len,
    const uint8_t *new_pass,
    size_t new_len,
    uint32_t new_iterations,
    const uint8_t new_salt[32],
    const uint8_t new_nonce[12],
    uint32_t *new_slot_out
)
{
    return (int)micros_blk_crypt_add_keyslot(
        header_block, existing_pass, existing_len, new_pass, new_len,
        new_iterations, new_salt, new_nonce, new_slot_out
    );
}

int micros_mcrypt_kill_keyslot_block(
    uint8_t header_block[4096],
    const uint8_t *existing_pass,
    size_t existing_len,
    uint32_t kill_slot
)
{
    return (int)micros_blk_crypt_kill_keyslot(header_block, existing_pass, existing_len, kill_slot);
}
