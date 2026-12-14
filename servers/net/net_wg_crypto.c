#include "servers/net/net_wg_crypto.h"

/*
 * Freestanding, constant-time WireGuard cryptographic primitives:
 *   - RFC 7693 BLAKE2s + HMAC-BLAKE2s + WireGuard KDF1/KDF2/KDF3
 *   - RFC 7748 X25519 (16 signed 16-bit limbs, zero heap, bounded stack)
 *   - RFC 8439 ChaCha20-Poly1305 AEAD (26-bit limbs)
 *   - Fast-key-erasure ChaCha20 CSPRNG
 */

static void wg_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < n; ++i) {
        d[i] = s[i];
    }
}

void net_wg_zero(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;

    for (size_t i = 0U; i < n; ++i) {
        v[i] = 0U;
    }
}

bool net_wg_ct_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0U;

    for (size_t i = 0U; i < n; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0U;
}

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void wr64_le(uint8_t *p, uint64_t v)
{
    wr32_le(p, (uint32_t)(v & UINT64_C(0xffffffff)));
    wr32_le(p + 4U, (uint32_t)(v >> 32));
}

static uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32U - n));
}

static uint32_t rotl32(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32U - n));
}

/* ==================== RFC 7693 BLAKE2s ==================== */

static const uint32_t k_blake2s_iv[8] = {
    UINT32_C(0x6a09e667), UINT32_C(0xbb67ae85), UINT32_C(0x3c6ef372), UINT32_C(0xa54ff53a),
    UINT32_C(0x510e527f), UINT32_C(0x9b05688c), UINT32_C(0x1f83d9ab), UINT32_C(0x5be0cd19),
};

static const uint8_t k_blake2s_sigma[10][16] = {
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

#define B2S_G(v, a, b, c, d, x, y) \
    do { \
        v[a] += v[b] + (x); v[d] = rotr32(v[d] ^ v[a], 16U); \
        v[c] += v[d];       v[b] = rotr32(v[b] ^ v[c], 12U); \
        v[a] += v[b] + (y); v[d] = rotr32(v[d] ^ v[a], 8U);  \
        v[c] += v[d];       v[b] = rotr32(v[b] ^ v[c], 7U);  \
    } while (0)

static __attribute__((noinline)) void blake2s_compress(
    struct net_wg_blake2s_ctx *ctx,
    const uint8_t block[64],
    uint32_t inc,
    bool last
)
{
    uint32_t m[16];
    uint32_t v[16];

    ctx->t[0] += inc;
    if (ctx->t[0] < inc) {
        ctx->t[1] += 1U;
    }
    for (size_t i = 0U; i < 16U; ++i) {
        m[i] = rd32_le(block + i * 4U);
    }
    for (size_t i = 0U; i < 8U; ++i) {
        v[i] = ctx->h[i];
        v[i + 8U] = k_blake2s_iv[i];
    }
    v[12] ^= ctx->t[0];
    v[13] ^= ctx->t[1];
    if (last) {
        v[14] = ~v[14];
    }
    for (size_t r = 0U; r < 10U; ++r) {
        const uint8_t *s = k_blake2s_sigma[r];

        B2S_G(v, 0, 4, 8, 12, m[s[0]], m[s[1]]);
        B2S_G(v, 1, 5, 9, 13, m[s[2]], m[s[3]]);
        B2S_G(v, 2, 6, 10, 14, m[s[4]], m[s[5]]);
        B2S_G(v, 3, 7, 11, 15, m[s[6]], m[s[7]]);
        B2S_G(v, 0, 5, 10, 15, m[s[8]], m[s[9]]);
        B2S_G(v, 1, 6, 11, 12, m[s[10]], m[s[11]]);
        B2S_G(v, 2, 7, 8, 13, m[s[12]], m[s[13]]);
        B2S_G(v, 3, 4, 9, 14, m[s[14]], m[s[15]]);
    }
    for (size_t i = 0U; i < 8U; ++i) {
        ctx->h[i] ^= v[i] ^ v[i + 8U];
    }
    net_wg_zero(m, sizeof(m));
    net_wg_zero(v, sizeof(v));
}

void net_wg_blake2s_init(
    struct net_wg_blake2s_ctx *ctx,
    size_t out_len,
    const uint8_t *key,
    size_t key_len
)
{
    if (out_len == 0U || out_len > 32U) {
        out_len = 32U;
    }
    if (key == NULL || key_len > 32U) {
        key_len = 0U;
    }
    net_wg_zero(ctx, sizeof(*ctx));
    for (size_t i = 0U; i < 8U; ++i) {
        ctx->h[i] = k_blake2s_iv[i];
    }
    ctx->h[0] ^= UINT32_C(0x01010000) ^ ((uint32_t)key_len << 8) ^ (uint32_t)out_len;
    ctx->out_len = out_len;
    if (key_len > 0U) {
        wg_memcpy(ctx->buf, key, key_len);
        ctx->buf_len = 64U;
    }
}

void net_wg_blake2s_update(
    struct net_wg_blake2s_ctx *ctx,
    const uint8_t *data,
    size_t len
)
{
    if (data == NULL || len == 0U) {
        return;
    }
    size_t off = 0U;

    while (off < len) {
        if (ctx->buf_len == 64U) {
            blake2s_compress(ctx, ctx->buf, 64U, false);
            ctx->buf_len = 0U;
        }
        size_t take = 64U - ctx->buf_len;
        if (take > len - off) {
            take = len - off;
        }
        wg_memcpy(ctx->buf + ctx->buf_len, data + off, take);
        ctx->buf_len += take;
        off += take;
    }
}

void net_wg_blake2s_final(struct net_wg_blake2s_ctx *ctx, uint8_t *out)
{
    uint8_t digest[32];

    for (size_t i = ctx->buf_len; i < 64U; ++i) {
        ctx->buf[i] = 0U;
    }
    blake2s_compress(ctx, ctx->buf, (uint32_t)ctx->buf_len, true);
    for (size_t i = 0U; i < 8U; ++i) {
        wr32_le(digest + i * 4U, ctx->h[i]);
    }
    wg_memcpy(out, digest, ctx->out_len);
    net_wg_zero(digest, sizeof(digest));
    net_wg_zero(ctx, sizeof(*ctx));
}

void net_wg_blake2s(
    uint8_t *out,
    size_t out_len,
    const uint8_t *key,
    size_t key_len,
    const uint8_t *in,
    size_t in_len
)
{
    struct net_wg_blake2s_ctx ctx;

    net_wg_blake2s_init(&ctx, out_len, key, key_len);
    net_wg_blake2s_update(&ctx, in, in_len);
    net_wg_blake2s_final(&ctx, out);
}

void net_wg_blake2s_2(
    uint8_t out[32],
    const uint8_t *a,
    size_t alen,
    const uint8_t *b,
    size_t blen
)
{
    struct net_wg_blake2s_ctx ctx;

    net_wg_blake2s_init(&ctx, 32U, NULL, 0U);
    net_wg_blake2s_update(&ctx, a, alen);
    net_wg_blake2s_update(&ctx, b, blen);
    net_wg_blake2s_final(&ctx, out);
}

void net_wg_hmac_blake2s(
    uint8_t out[32],
    const uint8_t *key,
    size_t key_len,
    const uint8_t *in,
    size_t in_len
)
{
    uint8_t kblk[64];
    uint8_t pad[64];
    uint8_t inner[32];
    struct net_wg_blake2s_ctx ctx;

    net_wg_zero(kblk, sizeof(kblk));
    if (key_len > 64U) {
        net_wg_blake2s(kblk, 32U, NULL, 0U, key, key_len);
    } else if (key != NULL && key_len > 0U) {
        wg_memcpy(kblk, key, key_len);
    }
    for (size_t i = 0U; i < 64U; ++i) {
        pad[i] = (uint8_t)(kblk[i] ^ 0x36U);
    }
    net_wg_blake2s_init(&ctx, 32U, NULL, 0U);
    net_wg_blake2s_update(&ctx, pad, 64U);
    net_wg_blake2s_update(&ctx, in, in_len);
    net_wg_blake2s_final(&ctx, inner);

    for (size_t i = 0U; i < 64U; ++i) {
        pad[i] = (uint8_t)(kblk[i] ^ 0x5cU);
    }
    net_wg_blake2s_init(&ctx, 32U, NULL, 0U);
    net_wg_blake2s_update(&ctx, pad, 64U);
    net_wg_blake2s_update(&ctx, inner, 32U);
    net_wg_blake2s_final(&ctx, out);

    net_wg_zero(kblk, sizeof(kblk));
    net_wg_zero(pad, sizeof(pad));
    net_wg_zero(inner, sizeof(inner));
}

void net_wg_kdf1(
    uint8_t t1[32],
    const uint8_t key[32],
    const uint8_t *input,
    size_t input_len
)
{
    uint8_t prk[32];
    uint8_t c1 = 0x01U;

    net_wg_hmac_blake2s(prk, key, 32U, input, input_len);
    net_wg_hmac_blake2s(t1, prk, 32U, &c1, 1U);
    net_wg_zero(prk, sizeof(prk));
}

void net_wg_kdf2(
    uint8_t t1[32],
    uint8_t t2[32],
    const uint8_t key[32],
    const uint8_t *input,
    size_t input_len
)
{
    uint8_t prk[32];
    uint8_t tmp[33];
    uint8_t c1 = 0x01U;

    net_wg_hmac_blake2s(prk, key, 32U, input, input_len);
    net_wg_hmac_blake2s(tmp, prk, 32U, &c1, 1U);
    wg_memcpy(t1, tmp, 32U);
    tmp[32] = 0x02U;
    net_wg_hmac_blake2s(t2, prk, 32U, tmp, 33U);
    net_wg_zero(prk, sizeof(prk));
    net_wg_zero(tmp, sizeof(tmp));
}

void net_wg_kdf3(
    uint8_t t1[32],
    uint8_t t2[32],
    uint8_t t3[32],
    const uint8_t key[32],
    const uint8_t *input,
    size_t input_len
)
{
    uint8_t prk[32];
    uint8_t tmp[33];
    uint8_t c1 = 0x01U;

    net_wg_hmac_blake2s(prk, key, 32U, input, input_len);
    net_wg_hmac_blake2s(tmp, prk, 32U, &c1, 1U);
    wg_memcpy(t1, tmp, 32U);
    tmp[32] = 0x02U;
    net_wg_hmac_blake2s(tmp, prk, 32U, tmp, 33U);
    wg_memcpy(t2, tmp, 32U);
    tmp[32] = 0x03U;
    net_wg_hmac_blake2s(t3, prk, 32U, tmp, 33U);
    net_wg_zero(prk, sizeof(prk));
    net_wg_zero(tmp, sizeof(tmp));
}

/* ==================== RFC 7748 Constant-Time X25519 ==================== */

typedef int64_t wg_gf[16];

static struct {
    wg_gf g[7];
    wg_gf inv_c;
    wg_gf pack_t;
    wg_gf pack_m;
    int64_t mul_t[31];
    uint8_t z[32];
} g_x25519_ws;

static const wg_gf k_wg_gf0 = {0};
static const wg_gf k_wg_gf1 = {1};
static const wg_gf k_wg_121665 = {0xdb41, 1};

static void wg_gf_set(wg_gf o, const wg_gf a)
{
    for (int i = 0; i < 16; ++i) {
        o[i] = a[i];
    }
}

static void wg_gf_car(wg_gf o)
{
    for (int i = 0; i < 16; ++i) {
        o[i] += (INT64_C(1) << 16);
        int64_t c = o[i] >> 16;

        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * (INT64_C(1) << 16);
    }
}

static void wg_gf_sel(wg_gf p, wg_gf q, int b)
{
    int64_t c = ~(int64_t)(b - 1);

    for (int i = 0; i < 16; ++i) {
        int64_t t = c & (p[i] ^ q[i]);

        p[i] ^= t;
        q[i] ^= t;
    }
}

static void wg_gf_add(wg_gf o, const wg_gf a, const wg_gf b)
{
    for (int i = 0; i < 16; ++i) {
        o[i] = a[i] + b[i];
    }
}

static void wg_gf_sub(wg_gf o, const wg_gf a, const wg_gf b)
{
    for (int i = 0; i < 16; ++i) {
        o[i] = a[i] - b[i];
    }
}

static __attribute__((noinline)) void wg_gf_mul(wg_gf o, const wg_gf a, const wg_gf b)
{
    int64_t *t = g_x25519_ws.mul_t;

    for (int i = 0; i < 31; ++i) {
        t[i] = 0;
    }
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; ++i) {
        o[i] = t[i];
    }
    wg_gf_car(o);
    wg_gf_car(o);
}

static void wg_gf_sq(wg_gf o, const wg_gf a)
{
    wg_gf_mul(o, a, a);
}

static __attribute__((noinline)) void wg_gf_inv(wg_gf o, const wg_gf in)
{
    wg_gf_set(g_x25519_ws.inv_c, in);
    for (int a = 253; a >= 0; --a) {
        wg_gf_sq(g_x25519_ws.inv_c, g_x25519_ws.inv_c);
        if (a != 2 && a != 4) {
            wg_gf_mul(g_x25519_ws.inv_c, g_x25519_ws.inv_c, in);
        }
    }
    wg_gf_set(o, g_x25519_ws.inv_c);
}

static void wg_gf_unpack(wg_gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; ++i) {
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7fff;
}

static __attribute__((noinline)) void wg_gf_pack(uint8_t o[32], const wg_gf n)
{
    int64_t *t = g_x25519_ws.pack_t;
    int64_t *m = g_x25519_ws.pack_m;

    wg_gf_set(t, n);
    wg_gf_car(t);
    wg_gf_car(t);
    wg_gf_car(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);

        m[14] &= 0xffff;
        wg_gf_sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

bool net_wg_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    uint8_t *z = g_x25519_ws.z;
    wg_gf *g = g_x25519_ws.g;

    wg_memcpy(z, scalar, 32U);
    z[0] &= 248U;
    z[31] &= 127U;
    z[31] |= 64U;

    wg_gf_unpack(g[0], point); /* x */
    wg_gf_set(g[1], k_wg_gf1); /* a */
    wg_gf_set(g[2], g[0]);     /* b */
    wg_gf_set(g[3], k_wg_gf0); /* c */
    wg_gf_set(g[4], k_wg_gf1); /* d */

    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;

        wg_gf_sel(g[1], g[2], r);
        wg_gf_sel(g[3], g[4], r);
        wg_gf_add(g[5], g[1], g[3]);
        wg_gf_sub(g[1], g[1], g[3]);
        wg_gf_add(g[3], g[2], g[4]);
        wg_gf_sub(g[2], g[2], g[4]);
        wg_gf_sq(g[4], g[5]);
        wg_gf_sq(g[6], g[1]);
        wg_gf_mul(g[1], g[3], g[1]);
        wg_gf_mul(g[3], g[2], g[5]);
        wg_gf_add(g[5], g[1], g[3]);
        wg_gf_sub(g[1], g[1], g[3]);
        wg_gf_sq(g[2], g[1]);
        wg_gf_sub(g[3], g[4], g[6]);
        wg_gf_mul(g[1], g[3], k_wg_121665);
        wg_gf_add(g[1], g[1], g[4]);
        wg_gf_mul(g[3], g[3], g[1]);
        wg_gf_mul(g[1], g[4], g[6]);
        wg_gf_mul(g[4], g[2], g[0]);
        wg_gf_sq(g[2], g[5]);
        wg_gf_sel(g[1], g[2], r);
        wg_gf_sel(g[3], g[4], r);
    }

    wg_gf_inv(g[3], g[3]);
    wg_gf_mul(g[1], g[1], g[3]);
    wg_gf_pack(out, g[1]);
    net_wg_zero(&g_x25519_ws, sizeof(g_x25519_ws));

    uint8_t nonzero = 0U;

    for (size_t i = 0U; i < 32U; ++i) {
        nonzero |= out[i];
    }
    return nonzero != 0U;
}

bool net_wg_x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t k_base[32] = {9U};

    return net_wg_x25519(out, scalar, k_base);
}

/* ==================== RFC 8439 ChaCha20-Poly1305 AEAD ==================== */

#define WG_QR(x, a, b, c, d) \
    do { \
        x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 16U); \
        x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 12U); \
        x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 8U);  \
        x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 7U);  \
    } while (0)

static __attribute__((noinline)) void wg_chacha20_block(const uint32_t init[16], uint8_t out[64])
{
    uint32_t x[16];

    for (size_t i = 0U; i < 16U; ++i) {
        x[i] = init[i];
    }
    for (size_t i = 0U; i < 10U; ++i) {
        WG_QR(x, 0, 4, 8, 12);
        WG_QR(x, 1, 5, 9, 13);
        WG_QR(x, 2, 6, 10, 14);
        WG_QR(x, 3, 7, 11, 15);
        WG_QR(x, 0, 5, 10, 15);
        WG_QR(x, 1, 6, 11, 12);
        WG_QR(x, 2, 7, 8, 13);
        WG_QR(x, 3, 4, 9, 14);
    }
    for (size_t i = 0U; i < 16U; ++i) {
        wr32_le(out + i * 4U, x[i] + init[i]);
    }
    net_wg_zero(x, sizeof(x));
}

static void wg_chacha20_init(
    uint32_t st[16],
    const uint8_t key[32],
    uint32_t block_ctr,
    uint64_t wg_nonce
)
{
    st[0] = UINT32_C(0x61707865);
    st[1] = UINT32_C(0x3320646e);
    st[2] = UINT32_C(0x79622d32);
    st[3] = UINT32_C(0x6b206574);
    for (size_t i = 0U; i < 8U; ++i) {
        st[4U + i] = rd32_le(key + i * 4U);
    }
    st[12] = block_ctr;
    st[13] = 0U; /* WireGuard 12-byte nonce = 0x00000000 || LE64(counter) */
    st[14] = (uint32_t)(wg_nonce & UINT64_C(0xffffffff));
    st[15] = (uint32_t)(wg_nonce >> 32);
}

static void wg_chacha20_xor(
    const uint8_t key[32],
    uint64_t wg_nonce,
    uint32_t start_ctr,
    const uint8_t *in,
    uint8_t *out,
    size_t len
)
{
    uint32_t st[16];
    uint8_t ks[64];
    size_t off = 0U;

    wg_chacha20_init(st, key, start_ctr, wg_nonce);
    while (off < len) {
        wg_chacha20_block(st, ks);
        st[12] += 1U;
        size_t n = len - off < 64U ? (len - off) : 64U;

        for (size_t i = 0U; i < n; ++i) {
            out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
        }
        off += n;
    }
    net_wg_zero(st, sizeof(st));
    net_wg_zero(ks, sizeof(ks));
}

struct wg_poly1305 {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t buf[16];
    size_t buf_len;
};

static void wg_poly_init(struct wg_poly1305 *st, const uint8_t key[32])
{
    uint32_t t0 = rd32_le(key + 0U);
    uint32_t t1 = rd32_le(key + 4U);
    uint32_t t2 = rd32_le(key + 8U);
    uint32_t t3 = rd32_le(key + 12U);

    st->r[0] = (t0) & 0x03ffffffU;
    st->r[1] = ((t0 >> 26) | (t1 << 6)) & 0x03ffff03U;
    st->r[2] = ((t1 >> 20) | (t2 << 12)) & 0x03ffc0ffU;
    st->r[3] = ((t2 >> 14) | (t3 << 18)) & 0x03f03fffU;
    st->r[4] = (t3 >> 8) & 0x000fffffU;
    st->h[0] = st->h[1] = st->h[2] = st->h[3] = st->h[4] = 0U;
    st->pad[0] = rd32_le(key + 16U);
    st->pad[1] = rd32_le(key + 20U);
    st->pad[2] = rd32_le(key + 24U);
    st->pad[3] = rd32_le(key + 28U);
    st->buf_len = 0U;
}

static __attribute__((noinline)) void wg_poly_block(
    struct wg_poly1305 *st,
    const uint8_t m[16],
    uint32_t hibit
)
{
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t s1 = r1 * 5U, s2 = r2 * 5U, s3 = r3 * 5U, s4 = r4 * 5U;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t t0 = rd32_le(m + 0U);
    uint32_t t1 = rd32_le(m + 4U);
    uint32_t t2 = rd32_le(m + 8U);
    uint32_t t3 = rd32_le(m + 12U);

    h0 += t0 & 0x03ffffffU;
    h1 += ((t0 >> 26) | (t1 << 6)) & 0x03ffffffU;
    h2 += ((t1 >> 20) | (t2 << 12)) & 0x03ffffffU;
    h3 += ((t2 >> 14) | (t3 << 18)) & 0x03ffffffU;
    h4 += (t3 >> 8) | (hibit << 24);

    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3
        + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4
        + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0
        + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1
        + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2
        + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
    uint32_t c;

    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x03ffffffU; d1 += c;
    c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x03ffffffU; d2 += c;
    c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x03ffffffU; d3 += c;
    c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x03ffffffU; d4 += c;
    c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x03ffffffU; h0 += c * 5U;
    c = h0 >> 26; h0 &= 0x03ffffffU; h1 += c;

    st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static void wg_poly_update(struct wg_poly1305 *st, const uint8_t *msg, size_t len)
{
    size_t off = 0U;

    if (st->buf_len > 0U) {
        size_t need = 16U - st->buf_len;
        size_t take = len < need ? len : need;

        wg_memcpy(st->buf + st->buf_len, msg, take);
        st->buf_len += take;
        off += take;
        if (st->buf_len == 16U) {
            wg_poly_block(st, st->buf, 1U);
            st->buf_len = 0U;
        }
    }
    while (off + 16U <= len) {
        wg_poly_block(st, msg + off, 1U);
        off += 16U;
    }
    if (off < len) {
        wg_memcpy(st->buf, msg + off, len - off);
        st->buf_len = len - off;
    }
}

static void wg_poly_finish(struct wg_poly1305 *st, uint8_t tag[16])
{
    if (st->buf_len > 0U) {
        st->buf[st->buf_len++] = 1U;
        while (st->buf_len < 16U) {
            st->buf[st->buf_len++] = 0U;
        }
        wg_poly_block(st, st->buf, 0U);
    }

    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t c;

    c = h1 >> 26; h1 &= 0x03ffffffU; h2 += c;
    c = h2 >> 26; h2 &= 0x03ffffffU; h3 += c;
    c = h3 >> 26; h3 &= 0x03ffffffU; h4 += c;
    c = h4 >> 26; h4 &= 0x03ffffffU; h0 += c * 5U;
    c = h0 >> 26; h0 &= 0x03ffffffU; h1 += c;

    uint32_t g0 = h0 + 5U; c = g0 >> 26; g0 &= 0x03ffffffU;
    uint32_t g1 = h1 + c;  c = g1 >> 26; g1 &= 0x03ffffffU;
    uint32_t g2 = h2 + c;  c = g2 >> 26; g2 &= 0x03ffffffU;
    uint32_t g3 = h3 + c;  c = g3 >> 26; g3 &= 0x03ffffffU;
    uint32_t g4 = h4 + c - (1U << 26);
    uint32_t mask = (g4 >> 31) - 1U;

    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);

    uint32_t f0 = (h0) | (h1 << 26);
    uint32_t f1 = (h1 >> 6) | (h2 << 20);
    uint32_t f2 = (h2 >> 12) | (h3 << 14);
    uint32_t f3 = (h3 >> 18) | (h4 << 8);
    uint64_t f;

    f = (uint64_t)f0 + st->pad[0]; f0 = (uint32_t)f;
    f = (uint64_t)f1 + st->pad[1] + (f >> 32); f1 = (uint32_t)f;
    f = (uint64_t)f2 + st->pad[2] + (f >> 32); f2 = (uint32_t)f;
    f = (uint64_t)f3 + st->pad[3] + (f >> 32); f3 = (uint32_t)f;

    wr32_le(tag + 0U, f0);
    wr32_le(tag + 4U, f1);
    wr32_le(tag + 8U, f2);
    wr32_le(tag + 12U, f3);
    net_wg_zero(st, sizeof(*st));
}

static __attribute__((noinline)) void wg_aead_tag(
    const uint8_t key[32],
    uint64_t counter,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    uint8_t tag[16]
)
{
    static const uint8_t k_zeros[16] = {0};
    uint32_t st[16];
    uint8_t otk[64];
    uint8_t lens[16];
    struct wg_poly1305 p;

    wg_chacha20_init(st, key, 0U, counter);
    wg_chacha20_block(st, otk);
    wg_poly_init(&p, otk);
    if (aad != NULL && aad_len > 0U) {
        wg_poly_update(&p, aad, aad_len);
        if ((aad_len & 15U) != 0U) {
            wg_poly_update(&p, k_zeros, 16U - (aad_len & 15U));
        }
    }
    if (ct != NULL && ct_len > 0U) {
        wg_poly_update(&p, ct, ct_len);
        if ((ct_len & 15U) != 0U) {
            wg_poly_update(&p, k_zeros, 16U - (ct_len & 15U));
        }
    }
    wr64_le(lens + 0U, (uint64_t)aad_len);
    wr64_le(lens + 8U, (uint64_t)ct_len);
    wg_poly_update(&p, lens, 16U);
    wg_poly_finish(&p, tag);
    net_wg_zero(st, sizeof(st));
    net_wg_zero(otk, sizeof(otk));
}

void net_wg_aead_seal(
    const uint8_t key[32],
    uint64_t counter,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *pt,
    size_t pt_len,
    uint8_t *ct,
    uint8_t tag[16]
)
{
    if (pt_len > 0U && pt != NULL && ct != NULL) {
        wg_chacha20_xor(key, counter, 1U, pt, ct, pt_len);
    }
    wg_aead_tag(key, counter, aad, aad_len, ct, pt_len, tag);
}

bool net_wg_aead_open(
    const uint8_t key[32],
    uint64_t counter,
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    const uint8_t tag[16],
    uint8_t *pt
)
{
    uint8_t expected[16];

    wg_aead_tag(key, counter, aad, aad_len, ct, ct_len, expected);
    bool ok = net_wg_ct_eq(expected, tag, 16U);

    net_wg_zero(expected, sizeof(expected));
    if (!ok) {
        if (pt != NULL && ct_len > 0U) {
            net_wg_zero(pt, ct_len);
        }
        return false;
    }
    if (ct_len > 0U && ct != NULL && pt != NULL) {
        wg_chacha20_xor(key, counter, 1U, ct, pt, ct_len);
    }
    return true;
}

/* ==================== Fast-Key-Erasure ChaCha20 CSPRNG ==================== */

void net_wg_rng_mix(struct net_wg_rng *rng, const uint8_t *data, size_t len)
{
    struct net_wg_blake2s_ctx ctx;
    uint8_t cur[32];
    uint8_t next[32];
    uint8_t seq[4];

    for (size_t i = 0U; i < 8U; ++i) {
        wr32_le(cur + i * 4U, rng->key[i]);
    }
    wr32_le(seq, ++rng->mix_seq);
    net_wg_blake2s_init(&ctx, 32U, NULL, 0U);
    net_wg_blake2s_update(&ctx, cur, 32U);
    net_wg_blake2s_update(&ctx, seq, 4U);
    if (data != NULL && len > 0U) {
        net_wg_blake2s_update(&ctx, data, len);
    }
    net_wg_blake2s_final(&ctx, next);
    for (size_t i = 0U; i < 8U; ++i) {
        rng->key[i] = rd32_le(next + i * 4U);
    }
    rng->seeded = true;
    net_wg_zero(cur, sizeof(cur));
    net_wg_zero(next, sizeof(next));
}

void net_wg_rng_bytes(struct net_wg_rng *rng, uint8_t *out, size_t len)
{
    uint32_t st[16];
    uint8_t blk[64];
    size_t off = 0U;

    if (out == NULL) {
        len = 0U;
    }

    st[0] = UINT32_C(0x61707865);
    st[1] = UINT32_C(0x3320646e);
    st[2] = UINT32_C(0x79622d32);
    st[3] = UINT32_C(0x6b206574);
    for (size_t i = 0U; i < 8U; ++i) {
        st[4U + i] = rng->key[i];
    }
    st[12] = 0U;
    st[13] = rng->mix_seq;
    st[14] = (uint32_t)(rng->counter & UINT64_C(0xffffffff));
    st[15] = (uint32_t)(rng->counter >> 32);

    /* First 32 bytes rekey the CSPRNG immediately (fast-key-erasure forward secrecy). */
    wg_chacha20_block(st, blk);
    for (size_t i = 0U; i < 8U; ++i) {
        rng->key[i] = rd32_le(blk + i * 4U);
    }
    rng->counter += 1U;
    st[12] = 1U;

    if (len > 0U && out != NULL) {
        size_t take = len < 32U ? len : 32U;

        wg_memcpy(out, blk + 32U, take);
        off = take;
    }
    while (off < len) {
        wg_chacha20_block(st, blk);
        st[12] += 1U;
        size_t take = (len - off) < 64U ? (len - off) : 64U;

        wg_memcpy(out + off, blk, take);
        off += take;
    }
    net_wg_zero(st, sizeof(st));
    net_wg_zero(blk, sizeof(blk));
}
