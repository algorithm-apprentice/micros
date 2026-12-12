#include "user/posix_ssh/ssh_crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

void ssh_zero_mem(void *p, size_t n)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;

    for (size_t i = 0U; i < n; ++i) {
        vp[i] = 0U;
    }
}

bool ssh_ct_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0U;

    for (size_t i = 0U; i < n; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0U;
}

bool ssh_random_bytes(uint8_t *out, size_t len)
{
    if (out == NULL) {
        return false;
    }
    if (len == 0U) {
        return true;
    }
    int fd = open("/dev/urandom", O_RDONLY);

    if (fd < 0) {
        return false;
    }
    size_t got = 0U;

    while (got < len) {
        ssize_t n = read(fd, out + got, len - got);

        if (n < 0) {
            if (errno == EINTR) continue;
            (void)close(fd);
            return false;
        }
        if (n == 0) {
            (void)close(fd);
            return false;
        }
        got += (size_t)n;
    }
    (void)close(fd);
    return true;
}

static inline uint32_t rd32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void wr32_be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static inline uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint64_t rd64_be(const uint8_t *p)
{
    return ((uint64_t)rd32_be(p) << 32) | (uint64_t)rd32_be(p + 4U);
}

static inline void wr64_be(uint8_t *p, uint64_t v)
{
    wr32_be(p, (uint32_t)(v >> 32));
    wr32_be(p + 4U, (uint32_t)v);
}

static inline void wr64_le(uint8_t *p, uint64_t v)
{
    wr32_le(p, (uint32_t)v);
    wr32_le(p + 4U, (uint32_t)(v >> 32));
}

static inline uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32U - n));
}

static inline uint32_t rotl32(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32U - n));
}

static inline uint64_t rotr64(uint64_t x, unsigned n)
{
    return (x >> n) | (x << (64U - n));
}

/* ==================== SHA-256 ==================== */

static const uint32_t k_sha256[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static __attribute__((noinline)) void sha256_compress(uint32_t st[8], const uint8_t blk[64])
{
    uint32_t w[64];

    for (size_t i = 0U; i < 16U; ++i) {
        w[i] = rd32_be(blk + i * 4U);
    }
    for (size_t i = 16U; i < 64U; ++i) {
        uint32_t s0 = rotr32(w[i - 15U], 7U) ^ rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
        uint32_t s1 = rotr32(w[i - 2U], 17U) ^ rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);

        w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    uint32_t e = st[4], f = st[5], g = st[6], h = st[7];

    for (size_t i = 0U; i < 64U; ++i) {
        uint32_t s1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k_sha256[i] + w[i];
        uint32_t s0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
    ssh_zero_mem(w, sizeof(w));
}

void ssh_sha256_init(struct ssh_sha256_ctx *ctx)
{
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->total_len = 0U;
    ctx->buf_len = 0U;
}

void ssh_sha256_update(struct ssh_sha256_ctx *ctx, const uint8_t *data, size_t len)
{
    if (len == 0U) {
        return;
    }
    ctx->total_len += (uint64_t)len;
    size_t off = 0U;

    if (ctx->buf_len > 0U) {
        size_t need = 64U - ctx->buf_len;
        size_t take = len < need ? len : need;

        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take;
        off += take;
        if (ctx->buf_len == 64U) {
            sha256_compress(ctx->state, ctx->buf);
            ctx->buf_len = 0U;
        }
    }
    while (off + 64U <= len) {
        sha256_compress(ctx->state, data + off);
        off += 64U;
    }
    if (off < len) {
        memcpy(ctx->buf, data + off, len - off);
        ctx->buf_len = len - off;
    }
}

void ssh_sha256_final(struct ssh_sha256_ctx *ctx, uint8_t out[32])
{
    uint64_t bits = ctx->total_len * 8U;

    ctx->buf[ctx->buf_len++] = 0x80U;
    if (ctx->buf_len > 56U) {
        memset(ctx->buf + ctx->buf_len, 0, 64U - ctx->buf_len);
        sha256_compress(ctx->state, ctx->buf);
        ctx->buf_len = 0U;
    }
    memset(ctx->buf + ctx->buf_len, 0, 56U - ctx->buf_len);
    wr64_be(ctx->buf + 56U, bits);
    sha256_compress(ctx->state, ctx->buf);
    for (size_t i = 0U; i < 8U; ++i) {
        wr32_be(out + i * 4U, ctx->state[i]);
    }
    ssh_zero_mem(ctx, sizeof(*ctx));
}

void ssh_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    struct ssh_sha256_ctx ctx;

    ssh_sha256_init(&ctx);
    ssh_sha256_update(&ctx, data, len);
    ssh_sha256_final(&ctx, out);
}

/* ==================== SHA-512 ==================== */

static const uint64_t k_sha512[80] = {
    UINT64_C(0x428a2f98d728ae22), UINT64_C(0x7137449123ef65cd),
    UINT64_C(0xb5c0fbcfec4d3b2f), UINT64_C(0xe9b5dba58189dbbc),
    UINT64_C(0x3956c25bf348b538), UINT64_C(0x59f111f1b605d019),
    UINT64_C(0x923f82a4af194f9b), UINT64_C(0xab1c5ed5da6d8118),
    UINT64_C(0xd807aa98a3030242), UINT64_C(0x12835b0145706fbe),
    UINT64_C(0x243185be4ee4b28c), UINT64_C(0x550c7dc3d5ffb4e2),
    UINT64_C(0x72be5d74f27b896f), UINT64_C(0x80deb1fe3b1696b1),
    UINT64_C(0x9bdc06a725c71235), UINT64_C(0xc19bf174cf692694),
    UINT64_C(0xe49b69c19ef14ad2), UINT64_C(0xefbe4786384f25e3),
    UINT64_C(0x0fc19dc68b8cd5b5), UINT64_C(0x240ca1cc77ac9c65),
    UINT64_C(0x2de92c6f592b0275), UINT64_C(0x4a7484aa6ea6e483),
    UINT64_C(0x5cb0a9dcbd41fbd4), UINT64_C(0x76f988da831153b5),
    UINT64_C(0x983e5152ee66dfab), UINT64_C(0xa831c66d2db43210),
    UINT64_C(0xb00327c898fb213f), UINT64_C(0xbf597fc7beef0ee4),
    UINT64_C(0xc6e00bf33da88fc2), UINT64_C(0xd5a79147930aa725),
    UINT64_C(0x06ca6351e003826f), UINT64_C(0x142929670a0e6e70),
    UINT64_C(0x27b70a8546d22ffc), UINT64_C(0x2e1b21385c26c926),
    UINT64_C(0x4d2c6dfc5ac42aed), UINT64_C(0x53380d139d95b3df),
    UINT64_C(0x650a73548baf63de), UINT64_C(0x766a0abb3c77b2a8),
    UINT64_C(0x81c2c92e47edaee6), UINT64_C(0x92722c851482353b),
    UINT64_C(0xa2bfe8a14cf10364), UINT64_C(0xa81a664bbc423001),
    UINT64_C(0xc24b8b70d0f89791), UINT64_C(0xc76c51a30654be30),
    UINT64_C(0xd192e819d6ef5218), UINT64_C(0xd69906245565a910),
    UINT64_C(0xf40e35855771202a), UINT64_C(0x106aa07032bbd1b8),
    UINT64_C(0x19a4c116b8d2d0c8), UINT64_C(0x1e376c085141ab53),
    UINT64_C(0x2748774cdf8eeb99), UINT64_C(0x34b0bcb5e19b48a8),
    UINT64_C(0x391c0cb3c5c95a63), UINT64_C(0x4ed8aa4ae3418acb),
    UINT64_C(0x5b9cca4f7763e373), UINT64_C(0x682e6ff3d6b2b8a3),
    UINT64_C(0x748f82ee5defb2fc), UINT64_C(0x78a5636f43172f60),
    UINT64_C(0x84c87814a1f0ab72), UINT64_C(0x8cc702081a6439ec),
    UINT64_C(0x90befffa23631e28), UINT64_C(0xa4506cebde82bde9),
    UINT64_C(0xbef9a3f7b2c67915), UINT64_C(0xc67178f2e372532b),
    UINT64_C(0xca273eceea26619c), UINT64_C(0xd186b8c721c0c207),
    UINT64_C(0xeada7dd6cde0eb1e), UINT64_C(0xf57d4f7fee6ed178),
    UINT64_C(0x06f067aa72176fba), UINT64_C(0x0a637dc5a2c898a6),
    UINT64_C(0x113f9804bef90dae), UINT64_C(0x1b710b35131c471b),
    UINT64_C(0x28db77f523047d84), UINT64_C(0x32caab7b40c72493),
    UINT64_C(0x3c9ebe0a15c9bebc), UINT64_C(0x431d67c49c100d4c),
    UINT64_C(0x4cc5d4becb3e42b6), UINT64_C(0x597f299cfc657e2a),
    UINT64_C(0x5fcb6fab3ad6faec), UINT64_C(0x6c44198c4a475817),
};

static __attribute__((noinline)) void sha512_compress(uint64_t st[8], const uint8_t blk[128])
{
    /* Rolling 16-word message schedule keeps stack frame well under 300 bytes. */
    uint64_t w[16];

    for (size_t i = 0U; i < 16U; ++i) {
        w[i] = rd64_be(blk + i * 8U);
    }
    uint64_t a = st[0], b = st[1], c = st[2], d = st[3];
    uint64_t e = st[4], f = st[5], g = st[6], h = st[7];

    for (size_t i = 0U; i < 80U; ++i) {
        uint64_t wi;

        if (i < 16U) {
            wi = w[i];
        } else {
            uint64_t w15 = w[(i - 15U) & 15U];
            uint64_t w2 = w[(i - 2U) & 15U];
            uint64_t s0 = rotr64(w15, 1U) ^ rotr64(w15, 8U) ^ (w15 >> 7);
            uint64_t s1 = rotr64(w2, 19U) ^ rotr64(w2, 61U) ^ (w2 >> 6);

            wi = w[i & 15U] + s0 + w[(i - 7U) & 15U] + s1;
            w[i & 15U] = wi;
        }
        uint64_t s1 = rotr64(e, 14U) ^ rotr64(e, 18U) ^ rotr64(e, 41U);
        uint64_t ch = (e & f) ^ ((~e) & g);
        uint64_t t1 = h + s1 + ch + k_sha512[i] + wi;
        uint64_t s0 = rotr64(a, 28U) ^ rotr64(a, 34U) ^ rotr64(a, 39U);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t t2 = s0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
    ssh_zero_mem(w, sizeof(w));
}

void ssh_sha512_init(struct ssh_sha512_ctx *ctx)
{
    ctx->state[0] = UINT64_C(0x6a09e667f3bcc908);
    ctx->state[1] = UINT64_C(0xbb67ae8584caa73b);
    ctx->state[2] = UINT64_C(0x3c6ef372fe94f82b);
    ctx->state[3] = UINT64_C(0xa54ff53a5f1d36f1);
    ctx->state[4] = UINT64_C(0x510e527fade682d1);
    ctx->state[5] = UINT64_C(0x9b05688c2b3e6c1f);
    ctx->state[6] = UINT64_C(0x1f83d9abfb41bd6b);
    ctx->state[7] = UINT64_C(0x5be0cd19137e2179);
    ctx->total_lo = 0U;
    ctx->total_hi = 0U;
    ctx->buf_len = 0U;
}

void ssh_sha512_update(struct ssh_sha512_ctx *ctx, const uint8_t *data, size_t len)
{
    if (len == 0U) {
        return;
    }
    uint64_t prev = ctx->total_lo;

    ctx->total_lo += (uint64_t)len;
    if (ctx->total_lo < prev) {
        ++ctx->total_hi;
    }
    size_t off = 0U;

    if (ctx->buf_len > 0U) {
        size_t need = 128U - ctx->buf_len;
        size_t take = len < need ? len : need;

        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take;
        off += take;
        if (ctx->buf_len == 128U) {
            sha512_compress(ctx->state, ctx->buf);
            ctx->buf_len = 0U;
        }
    }
    while (off + 128U <= len) {
        sha512_compress(ctx->state, data + off);
        off += 128U;
    }
    if (off < len) {
        memcpy(ctx->buf, data + off, len - off);
        ctx->buf_len = len - off;
    }
}

void ssh_sha512_final(struct ssh_sha512_ctx *ctx, uint8_t out[64])
{
    uint64_t bits_hi = (ctx->total_hi << 3) | (ctx->total_lo >> 61);
    uint64_t bits_lo = ctx->total_lo << 3;

    ctx->buf[ctx->buf_len++] = 0x80U;
    if (ctx->buf_len > 112U) {
        memset(ctx->buf + ctx->buf_len, 0, 128U - ctx->buf_len);
        sha512_compress(ctx->state, ctx->buf);
        ctx->buf_len = 0U;
    }
    memset(ctx->buf + ctx->buf_len, 0, 112U - ctx->buf_len);
    wr64_be(ctx->buf + 112U, bits_hi);
    wr64_be(ctx->buf + 120U, bits_lo);
    sha512_compress(ctx->state, ctx->buf);
    for (size_t i = 0U; i < 8U; ++i) {
        wr64_be(out + i * 8U, ctx->state[i]);
    }
    ssh_zero_mem(ctx, sizeof(*ctx));
}

void ssh_sha512(const uint8_t *data, size_t len, uint8_t out[64])
{
    struct ssh_sha512_ctx ctx;

    ssh_sha512_init(&ctx);
    ssh_sha512_update(&ctx, data, len);
    ssh_sha512_final(&ctx, out);
}

/* ==================== ChaCha20 ==================== */

static inline void chacha_qr(uint32_t x[16], size_t a, size_t b, size_t c, size_t d)
{
    x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 16U);
    x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 12U);
    x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 8U);
    x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 7U);
}

static __attribute__((noinline)) void chacha20_block(const uint32_t init[16], uint8_t out[64])
{
    uint32_t x[16];

    for (size_t i = 0U; i < 16U; ++i) {
        x[i] = init[i];
    }
    for (size_t r = 0U; r < 10U; ++r) {
        chacha_qr(x, 0, 4, 8, 12);
        chacha_qr(x, 1, 5, 9, 13);
        chacha_qr(x, 2, 6, 10, 14);
        chacha_qr(x, 3, 7, 11, 15);
        chacha_qr(x, 0, 5, 10, 15);
        chacha_qr(x, 1, 6, 11, 12);
        chacha_qr(x, 2, 7, 8, 13);
        chacha_qr(x, 3, 4, 9, 14);
    }
    for (size_t i = 0U; i < 16U; ++i) {
        wr32_le(out + i * 4U, x[i] + init[i]);
    }
    ssh_zero_mem(x, sizeof(x));
}

static void chacha20_init_common(uint32_t st[16], const uint8_t key[32])
{
    st[0] = 0x61707865U;
    st[1] = 0x3320646eU;
    st[2] = 0x79622d32U;
    st[3] = 0x6b206574U;
    for (size_t i = 0U; i < 8U; ++i) {
        st[4U + i] = rd32_le(key + i * 4U);
    }
}

void ssh_chacha20_ietf_xor(
    const uint8_t key[32],
    uint32_t counter,
    const uint8_t nonce[12],
    const uint8_t *in,
    uint8_t *out,
    size_t len
)
{
    uint32_t st[16];
    uint8_t ks[64];

    chacha20_init_common(st, key);
    st[12] = counter;
    st[13] = rd32_le(nonce + 0U);
    st[14] = rd32_le(nonce + 4U);
    st[15] = rd32_le(nonce + 8U);

    size_t off = 0U;

    while (off < len) {
        chacha20_block(st, ks);
        ++st[12];
        size_t take = len - off;

        if (take > 64U) take = 64U;
        for (size_t i = 0U; i < take; ++i) {
            out[off + i] = (in != NULL ? in[off + i] : 0U) ^ ks[i];
        }
        off += take;
    }
    ssh_zero_mem(ks, sizeof(ks));
    ssh_zero_mem(st, sizeof(st));
}

void ssh_chacha20_djb_xor(
    const uint8_t key[32],
    uint64_t counter,
    const uint8_t nonce[8],
    const uint8_t *in,
    uint8_t *out,
    size_t len
)
{
    uint32_t st[16];
    uint8_t ks[64];

    chacha20_init_common(st, key);
    st[12] = (uint32_t)(counter & UINT32_C(0xffffffff));
    st[13] = (uint32_t)(counter >> 32);
    st[14] = rd32_le(nonce + 0U);
    st[15] = rd32_le(nonce + 4U);

    size_t off = 0U;

    while (off < len) {
        chacha20_block(st, ks);
        ++counter;
        st[12] = (uint32_t)(counter & UINT32_C(0xffffffff));
        st[13] = (uint32_t)(counter >> 32);
        size_t take = len - off;

        if (take > 64U) take = 64U;
        for (size_t i = 0U; i < take; ++i) {
            out[off + i] = (in != NULL ? in[off + i] : 0U) ^ ks[i];
        }
        off += take;
    }
    ssh_zero_mem(ks, sizeof(ks));
    ssh_zero_mem(st, sizeof(st));
}

/* ==================== Poly1305 (RFC 8439, 26-bit limbs, pure C17) ==================== */

struct poly1305_state {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t buf[16];
    size_t buf_len;
};

static void poly1305_init(struct poly1305_state *st, const uint8_t key[32])
{
    uint32_t t0 = rd32_le(key + 0U);
    uint32_t t1 = rd32_le(key + 4U);
    uint32_t t2 = rd32_le(key + 8U);
    uint32_t t3 = rd32_le(key + 12U);

    /* Clamp r per RFC 8439 Section 2.5 */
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

static void poly1305_block(struct poly1305_state *st, const uint8_t m[16], uint32_t hibit)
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

    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

    uint32_t c;

    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x03ffffffU; d1 += c;
    c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x03ffffffU; d2 += c;
    c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x03ffffffU; d3 += c;
    c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x03ffffffU; d4 += c;
    c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x03ffffffU; h0 += c * 5U;
    c = h0 >> 26; h0 &= 0x03ffffffU; h1 += c;

    st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static void poly1305_update(struct poly1305_state *st, const uint8_t *msg, size_t len)
{
    size_t off = 0U;

    if (st->buf_len > 0U) {
        size_t need = 16U - st->buf_len;
        size_t take = len < need ? len : need;

        memcpy(st->buf + st->buf_len, msg, take);
        st->buf_len += take;
        off += take;
        if (st->buf_len == 16U) {
            poly1305_block(st, st->buf, 1U);
            st->buf_len = 0U;
        }
    }
    while (off + 16U <= len) {
        poly1305_block(st, msg + off, 1U);
        off += 16U;
    }
    if (off < len) {
        memcpy(st->buf, msg + off, len - off);
        st->buf_len = len - off;
    }
}

static void poly1305_finish(struct poly1305_state *st, uint8_t tag[16])
{
    if (st->buf_len > 0U) {
        st->buf[st->buf_len++] = 1U;
        while (st->buf_len < 16U) {
            st->buf[st->buf_len++] = 0U;
        }
        poly1305_block(st, st->buf, 0U);
    }

    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t c;

    c = h1 >> 26; h1 &= 0x03ffffffU; h2 += c;
    c = h2 >> 26; h2 &= 0x03ffffffU; h3 += c;
    c = h3 >> 26; h3 &= 0x03ffffffU; h4 += c;
    c = h4 >> 26; h4 &= 0x03ffffffU; h0 += c * 5U;
    c = h0 >> 26; h0 &= 0x03ffffffU; h1 += c;

    /* Compute h + 5 - 2^130 */
    uint32_t g0 = h0 + 5U; c = g0 >> 26; g0 &= 0x03ffffffU;
    uint32_t g1 = h1 + c;  c = g1 >> 26; g1 &= 0x03ffffffU;
    uint32_t g2 = h2 + c;  c = g2 >> 26; g2 &= 0x03ffffffU;
    uint32_t g3 = h3 + c;  c = g3 >> 26; g3 &= 0x03ffffffU;
    uint32_t g4 = h4 + c - (1U << 26);

    uint32_t mask = (g4 >> 31) - 1U; /* 0xffffffff if h >= p, else 0 */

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
    ssh_zero_mem(st, sizeof(*st));
}

void ssh_poly1305_mac(
    const uint8_t key[32],
    const uint8_t *msg,
    size_t len,
    uint8_t tag[16]
)
{
    struct poly1305_state st;

    poly1305_init(&st, key);
    if (len > 0U) {
        poly1305_update(&st, msg, len);
    }
    poly1305_finish(&st, tag);
}

static void aead_poly1305_tag(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    uint8_t tag[16]
)
{
    static const uint8_t zeros[16] = {0};
    uint8_t otk[32];
    uint8_t lens[16];
    struct poly1305_state st;

    ssh_chacha20_ietf_xor(key, 0U, nonce, NULL, otk, sizeof(otk));
    poly1305_init(&st, otk);
    if (aad_len > 0U) {
        poly1305_update(&st, aad, aad_len);
        if ((aad_len & 15U) != 0U) {
            poly1305_update(&st, zeros, 16U - (aad_len & 15U));
        }
    }
    if (ct_len > 0U) {
        poly1305_update(&st, ct, ct_len);
        if ((ct_len & 15U) != 0U) {
            poly1305_update(&st, zeros, 16U - (ct_len & 15U));
        }
    }
    wr64_le(lens + 0U, (uint64_t)aad_len);
    wr64_le(lens + 8U, (uint64_t)ct_len);
    poly1305_update(&st, lens, 16U);
    poly1305_finish(&st, tag);
    ssh_zero_mem(otk, sizeof(otk));
}

bool ssh_aead_chacha20_poly1305_seal(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *pt,
    size_t pt_len,
    uint8_t *ct,
    uint8_t tag[16]
)
{
    if (pt_len > 0U) {
        ssh_chacha20_ietf_xor(key, 1U, nonce, pt, ct, pt_len);
    }
    aead_poly1305_tag(key, nonce, aad, aad_len, ct, pt_len, tag);
    return true;
}

bool ssh_aead_chacha20_poly1305_open(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    const uint8_t tag[16],
    uint8_t *pt
)
{
    uint8_t expected[16];

    aead_poly1305_tag(key, nonce, aad, aad_len, ct, ct_len, expected);
    bool ok = ssh_ct_eq(tag, expected, 16U);

    ssh_zero_mem(expected, sizeof(expected));
    if (!ok) {
        return false;
    }
    if (ct_len > 0U) {
        ssh_chacha20_ietf_xor(key, 1U, nonce, ct, pt, ct_len);
    }
    return true;
}

/* ==================== OpenSSH chacha20-poly1305@openssh.com ==================== */

static void seqno_to_iv(uint32_t seqno, uint8_t iv[8])
{
    iv[0] = 0U; iv[1] = 0U; iv[2] = 0U; iv[3] = 0U;
    wr32_be(iv + 4U, seqno);
}

void ssh_openssh_chacha_encrypt_packet(
    const uint8_t key[64],
    uint32_t seqno,
    const uint8_t *plain_pkt,
    size_t total_plain_len,
    uint8_t *wire_out
)
{
    uint8_t iv[8];
    uint8_t poly_key[32];

    seqno_to_iv(seqno, iv);
    /* OpenSSH PROTOCOL.chacha20poly1305: K_2 = key[0..31] (payload + Poly1305), K_1 = key[32..63] (length) */
    ssh_chacha20_djb_xor(key + 32U, 0U, iv, plain_pkt, wire_out, 4U);
    ssh_chacha20_djb_xor(key, 0U, iv, NULL, poly_key, 32U);
    if (total_plain_len > 4U) {
        ssh_chacha20_djb_xor(key, 1U, iv, plain_pkt + 4U, wire_out + 4U, total_plain_len - 4U);
    }
    ssh_poly1305_mac(poly_key, wire_out, total_plain_len, wire_out + total_plain_len);
    ssh_zero_mem(poly_key, sizeof(poly_key));
}

uint32_t ssh_openssh_chacha_decrypt_length(
    const uint8_t key[64],
    uint32_t seqno,
    const uint8_t enc_len[4]
)
{
    uint8_t iv[8];
    uint8_t plain_len[4];

    seqno_to_iv(seqno, iv);
    ssh_chacha20_djb_xor(key + 32U, 0U, iv, enc_len, plain_len, 4U);
    return rd32_be(plain_len);
}

bool ssh_openssh_chacha_decrypt_packet(
    const uint8_t key[64],
    uint32_t seqno,
    const uint8_t *enc_pkt,
    size_t enc_len_plus_payload,
    const uint8_t tag[16],
    uint8_t *plain_payload_out
)
{
    if (enc_len_plus_payload < 4U) {
        return false;
    }
    uint8_t iv[8];
    uint8_t poly_key[32];
    uint8_t expected[16];

    seqno_to_iv(seqno, iv);
    ssh_chacha20_djb_xor(key, 0U, iv, NULL, poly_key, 32U);
    ssh_poly1305_mac(poly_key, enc_pkt, enc_len_plus_payload, expected);
    ssh_zero_mem(poly_key, sizeof(poly_key));
    bool ok = ssh_ct_eq(tag, expected, 16U);

    ssh_zero_mem(expected, sizeof(expected));
    if (!ok) {
        return false;
    }
    if (enc_len_plus_payload > 4U) {
        ssh_chacha20_djb_xor(
            key, 1U, iv, enc_pkt + 4U, plain_payload_out, enc_len_plus_payload - 4U
        );
    }
    return true;
}

/* ==================== Base64 ==================== */

size_t ssh_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap, bool pad)
{
    static const char tbl[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t pos = 0U;

    for (size_t i = 0U; i < in_len; i += 3U) {
        uint32_t v = (uint32_t)in[i] << 16;
        size_t rem = in_len - i;

        if (rem > 1U) v |= (uint32_t)in[i + 1U] << 8;
        if (rem > 2U) v |= (uint32_t)in[i + 2U];

        if (pos + 1U < out_cap) out[pos++] = tbl[(v >> 18) & 63U];
        if (pos + 1U < out_cap) out[pos++] = tbl[(v >> 12) & 63U];
        if (rem > 1U) {
            if (pos + 1U < out_cap) out[pos++] = tbl[(v >> 6) & 63U];
        } else if (pad && pos + 1U < out_cap) {
            out[pos++] = '=';
        }
        if (rem > 2U) {
            if (pos + 1U < out_cap) out[pos++] = tbl[v & 63U];
        } else if (pad && pos + 1U < out_cap) {
            out[pos++] = '=';
        }
    }
    if (out_cap > 0U) {
        out[pos < out_cap ? pos : out_cap - 1U] = '\0';
    }
    return pos;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a') + 26;
    if (c >= '0' && c <= '9') return (int)(c - '0') + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool ssh_b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint32_t acc = 0U;
    int bits = 0;
    size_t pos = 0U;
    bool saw_pad = false;

    for (size_t i = 0U; i < in_len; ++i) {
        unsigned char c = (unsigned char)in[i];

        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        if (c == '=') {
            saw_pad = true;
            continue;
        }
        if (saw_pad) {
            return false;
        }
        int v = b64_val(c);

        if (v < 0) {
            return false;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (pos >= out_cap) {
                return false;
            }
            out[pos++] = (uint8_t)((acc >> bits) & 0xffU);
        }
    }
    if (bits >= 6) {
        return false;
    }
    if (bits > 0 && (acc & ((1U << bits) - 1U)) != 0U) {
        return false;
    }
    if (out_len != NULL) {
        *out_len = pos;
    }
    return true;
}
