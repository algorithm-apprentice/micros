#include "user/posix_ssh/ssh_crypto.h"

#include <stdlib.h>
#include <string.h>

/*
 * Constant-time Curve25519 (X25519, RFC 7748) and Ed25519 (RFC 8032)
 * using 16 signed 16-bit limbs in int64_t (pure standard C17, zero __uint128_t).
 * Heap-allocated per-call workspaces keep every RV64 stack frame well below 768 bytes
 * and guarantee full secret erasure on return.
 */

typedef int64_t gf[16];

struct ed_pt {
    gf x, y, z, t;
};

struct curve_ws {
    gf g[10];
    struct ed_pt p[4];
    int64_t x64[64];
    uint8_t d[64];
    uint8_t r[64];
    uint8_t h[64];
    struct ssh_sha512_ctx sha;
};

static const gf k_gf0 = {0};
static const gf k_gf1 = {1};
static const gf k_121665 = {0xdb41, 1};
static const gf k_D = {
    0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
    0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203,
};
static const gf k_D2 = {
    0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
    0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406,
};
static const gf k_X = {
    0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
    0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169,
};
static const gf k_Y = {
    0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
};
static const gf k_I = {
    0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
    0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83,
};

/* Group order L = 2^252 + 27742317777372353535851937790883648493 (little-endian) */
static const uint8_t k_L[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
};

static void gf_set(gf o, const gf a)
{
    for (int i = 0; i < 16; ++i) o[i] = a[i];
}

static void gf_car(gf o)
{
    for (int i = 0; i < 16; ++i) {
        o[i] += (INT64_C(1) << 16);
        int64_t c = o[i] >> 16;

        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * (INT64_C(1) << 16);
    }
}

static void gf_sel(gf p, gf q, int b)
{
    int64_t c = ~(int64_t)(b - 1);

    for (int i = 0; i < 16; ++i) {
        int64_t t = c & (p[i] ^ q[i]);

        p[i] ^= t;
        q[i] ^= t;
    }
}

static void gf_add(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

static void gf_sub(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

static __attribute__((noinline)) void gf_mul(gf o, const gf a, const gf b)
{
    int64_t t[31];

    for (int i = 0; i < 31; ++i) t[i] = 0;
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
    gf_car(o);
    gf_car(o);
}

static void gf_sq(gf o, const gf a)
{
    gf_mul(o, a, a);
}

static __attribute__((noinline)) void gf_inv(gf o, const gf in)
{
    gf c;

    gf_set(c, in);
    for (int a = 253; a >= 0; --a) {
        gf_sq(c, c);
        if (a != 2 && a != 4) {
            gf_mul(c, c, in);
        }
    }
    gf_set(o, c);
    ssh_zero_mem(c, sizeof(c));
}

static __attribute__((noinline)) void gf_pow2523(gf o, const gf in)
{
    gf c;

    gf_set(c, in);
    for (int a = 250; a >= 0; --a) {
        gf_sq(c, c);
        if (a != 1) {
            gf_mul(c, c, in);
        }
    }
    gf_set(o, c);
    ssh_zero_mem(c, sizeof(c));
}

static void gf_unpack(gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; ++i) {
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7fff;
}

static __attribute__((noinline)) void gf_pack(uint8_t o[32], const gf n)
{
    gf t, m;

    gf_set(t, n);
    gf_car(t);
    gf_car(t);
    gf_car(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);

        m[14] &= 0xffff;
        gf_sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
    ssh_zero_mem(t, sizeof(t));
    ssh_zero_mem(m, sizeof(m));
}

static int gf_neq(const gf a, const gf b)
{
    uint8_t c[32], d[32];

    gf_pack(c, a);
    gf_pack(d, b);
    return ssh_ct_eq(c, d, 32U) ? 0 : 1;
}

static uint8_t gf_par(const gf a)
{
    uint8_t d[32];

    gf_pack(d, a);
    return (uint8_t)(d[0] & 1U);
}

/* ==================== X25519 (RFC 7748) ==================== */

bool ssh_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    struct curve_ws *ws = (struct curve_ws *)calloc(1U, sizeof(*ws));

    if (ws == NULL) {
        return false;
    }
    uint8_t *z = ws->d;

    memcpy(z, scalar, 32U);
    z[0] &= 248U;
    z[31] &= 127U;
    z[31] |= 64U;

    gf_unpack(ws->g[0], point); /* x */
    gf_set(ws->g[1], k_gf1);    /* a */
    gf_set(ws->g[2], ws->g[0]); /* b */
    gf_set(ws->g[3], k_gf0);    /* c */
    gf_set(ws->g[4], k_gf1);    /* d */

    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;

        gf_sel(ws->g[1], ws->g[2], r);
        gf_sel(ws->g[3], ws->g[4], r);
        gf_add(ws->g[5], ws->g[1], ws->g[3]);
        gf_sub(ws->g[1], ws->g[1], ws->g[3]);
        gf_add(ws->g[3], ws->g[2], ws->g[4]);
        gf_sub(ws->g[2], ws->g[2], ws->g[4]);
        gf_sq(ws->g[4], ws->g[5]);
        gf_sq(ws->g[6], ws->g[1]);
        gf_mul(ws->g[1], ws->g[3], ws->g[1]);
        gf_mul(ws->g[3], ws->g[2], ws->g[5]);
        gf_add(ws->g[5], ws->g[1], ws->g[3]);
        gf_sub(ws->g[1], ws->g[1], ws->g[3]);
        gf_sq(ws->g[2], ws->g[1]);
        gf_sub(ws->g[3], ws->g[4], ws->g[6]);
        gf_mul(ws->g[1], ws->g[3], k_121665);
        gf_add(ws->g[1], ws->g[1], ws->g[4]);
        gf_mul(ws->g[3], ws->g[3], ws->g[1]);
        gf_mul(ws->g[1], ws->g[4], ws->g[6]);
        gf_mul(ws->g[4], ws->g[2], ws->g[0]);
        gf_sq(ws->g[2], ws->g[5]);
        gf_sel(ws->g[1], ws->g[2], r);
        gf_sel(ws->g[3], ws->g[4], r);
    }
    gf_inv(ws->g[3], ws->g[3]);
    gf_mul(ws->g[1], ws->g[1], ws->g[3]);
    gf_pack(out, ws->g[1]);

    ssh_zero_mem(ws, sizeof(*ws));
    free(ws);

    /* Reject all-zero shared secret (low-order points) per RFC 7748 / RFC 8731 */
    uint8_t acc = 0U;

    for (size_t i = 0U; i < 32U; ++i) {
        acc |= out[i];
    }
    return acc != 0U;
}

bool ssh_x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t base[32] = {9};

    return ssh_x25519(out, scalar, base);
}

/* ==================== Ed25519 (RFC 8032) ==================== */

static __attribute__((noinline)) void ed_add(
    struct curve_ws *ws,
    struct ed_pt *p,
    const struct ed_pt *q
)
{
    /* Uses ws->g[0..8] as temporary field elements */
    gf_sub(ws->g[0], p->y, p->x);
    gf_sub(ws->g[4], q->y, q->x);
    gf_mul(ws->g[0], ws->g[0], ws->g[4]);
    gf_add(ws->g[1], p->x, p->y);
    gf_add(ws->g[4], q->x, q->y);
    gf_mul(ws->g[1], ws->g[1], ws->g[4]);
    gf_mul(ws->g[2], p->t, q->t);
    gf_mul(ws->g[2], ws->g[2], k_D2);
    gf_mul(ws->g[3], p->z, q->z);
    gf_add(ws->g[3], ws->g[3], ws->g[3]);
    gf_sub(ws->g[5], ws->g[1], ws->g[0]);
    gf_sub(ws->g[6], ws->g[3], ws->g[2]);
    gf_add(ws->g[7], ws->g[3], ws->g[2]);
    gf_add(ws->g[8], ws->g[1], ws->g[0]);
    gf_mul(p->x, ws->g[5], ws->g[6]);
    gf_mul(p->y, ws->g[8], ws->g[7]);
    gf_mul(p->t, ws->g[5], ws->g[8]);
    gf_mul(p->z, ws->g[6], ws->g[7]);
}

static void ed_cswap(struct ed_pt *p, struct ed_pt *q, int b)
{
    gf_sel(p->x, q->x, b);
    gf_sel(p->y, q->y, b);
    gf_sel(p->z, q->z, b);
    gf_sel(p->t, q->t, b);
}

static __attribute__((noinline)) void ed_pack(
    struct curve_ws *ws,
    uint8_t r[32],
    const struct ed_pt *p
)
{
    gf_inv(ws->g[2], p->z);
    gf_mul(ws->g[0], p->x, ws->g[2]);
    gf_mul(ws->g[1], p->y, ws->g[2]);
    gf_pack(r, ws->g[1]);
    r[31] ^= (uint8_t)(gf_par(ws->g[0]) << 7);
}

static __attribute__((noinline)) void ed_scalarmult(
    struct curve_ws *ws,
    struct ed_pt *p,
    const struct ed_pt *base,
    const uint8_t s[32]
)
{
    /* ws->p[3] holds accumulator q */
    struct ed_pt *q = &ws->p[3];

    *q = *base;
    gf_set(p->x, k_gf0);
    gf_set(p->y, k_gf1);
    gf_set(p->z, k_gf1);
    gf_set(p->t, k_gf0);

    for (int i = 255; i >= 0; --i) {
        int b = (s[i >> 3] >> (i & 7)) & 1;

        ed_cswap(p, q, b);
        ed_add(ws, q, p);
        ed_add(ws, p, p);
        ed_cswap(p, q, b);
    }
}

static void ed_scalarbase(struct curve_ws *ws, struct ed_pt *p, const uint8_t s[32])
{
    /* Use ws->p[2] as base point B (never aliases p when callers use p[0] or p[1]) */
    struct ed_pt *b = &ws->p[2];

    gf_set(b->x, k_X);
    gf_set(b->y, k_Y);
    gf_set(b->z, k_gf1);
    gf_mul(b->t, k_X, k_Y);
    ed_scalarmult(ws, p, b, s);
}

static bool is_canonical_field_bytes(const uint8_t s[32])
{
    static const uint8_t p_bytes[32] = {
        0xed, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f,
    };

    for (int i = 31; i >= 0; --i) {
        uint8_t b = (i == 31) ? (uint8_t)(s[i] & 0x7fU) : s[i];

        if (b < p_bytes[i]) return true;
        if (b > p_bytes[i]) return false;
    }
    return false;
}

static __attribute__((noinline)) bool ed_unpackneg(
    struct curve_ws *ws,
    struct ed_pt *r,
    const uint8_t p[32]
)
{
    if (!is_canonical_field_bytes(p)) {
        return false;
    }
    gf_set(r->z, k_gf1);
    gf_unpack(r->y, p);
    gf_sq(ws->g[2], r->y);          /* num */
    gf_mul(ws->g[3], ws->g[2], k_D); /* den */
    gf_sub(ws->g[2], ws->g[2], r->z);
    gf_add(ws->g[3], r->z, ws->g[3]);

    gf_sq(ws->g[4], ws->g[3]);           /* den2 */
    gf_sq(ws->g[5], ws->g[4]);           /* den4 */
    gf_mul(ws->g[6], ws->g[5], ws->g[4]); /* den6 */
    gf_mul(ws->g[0], ws->g[6], ws->g[2]); /* t */
    gf_mul(ws->g[0], ws->g[0], ws->g[3]);

    gf_pow2523(ws->g[0], ws->g[0]);
    gf_mul(ws->g[0], ws->g[0], ws->g[2]);
    gf_mul(ws->g[0], ws->g[0], ws->g[3]);
    gf_mul(ws->g[0], ws->g[0], ws->g[3]);
    gf_mul(r->x, ws->g[0], ws->g[3]);

    gf_sq(ws->g[1], r->x);
    gf_mul(ws->g[1], ws->g[1], ws->g[3]);
    if (gf_neq(ws->g[1], ws->g[2])) {
        gf_mul(r->x, r->x, k_I);
    }
    gf_sq(ws->g[1], r->x);
    gf_mul(ws->g[1], ws->g[1], ws->g[3]);
    if (gf_neq(ws->g[1], ws->g[2])) {
        return false;
    }
    uint8_t want_sign = (uint8_t)((p[31] >> 7) & 1U);

    if (gf_neq(r->x, k_gf0) == 0 && want_sign != 0U) {
        return false;
    }
    if (gf_par(r->x) == want_sign) {
        gf_sub(r->x, k_gf0, r->x);
    }
    gf_mul(r->t, r->x, r->y);
    return true;
}

static __attribute__((noinline)) void ed_modL(uint8_t r[32], int64_t x[64])
{
    for (int i = 63; i >= 32; --i) {
        int64_t carry = 0;

        for (int j = i - 32; j < i - 12; ++j) {
            x[j] += carry - 16 * x[i] * (int64_t)k_L[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= carry * 256;
        }
        x[i - 12] += carry;
        x[i] = 0;
    }
    int64_t carry = 0;

    for (int j = 0; j < 32; ++j) {
        x[j] += carry - (x[31] >> 4) * (int64_t)k_L[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; ++j) {
        x[j] -= carry * (int64_t)k_L[j];
    }
    for (int i = 0; i < 32; ++i) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}

static void ed_reduce(struct curve_ws *ws, uint8_t r[64])
{
    for (int i = 0; i < 64; ++i) {
        ws->x64[i] = (int64_t)r[i];
        r[i] = 0U;
    }
    ed_modL(r, ws->x64);
}

static bool ed_scalar_lt_L(const uint8_t s[32])
{
    for (int i = 31; i >= 0; --i) {
        if (s[i] < k_L[i]) return true;
        if (s[i] > k_L[i]) return false;
    }
    return false;
}

bool ssh_ed25519_keypair(uint8_t pk[32], uint8_t sk[64], const uint8_t seed[32])
{
    struct curve_ws *ws = (struct curve_ws *)calloc(1U, sizeof(*ws));

    if (ws == NULL) {
        return false;
    }
    ssh_sha512(seed, 32U, ws->d);
    ws->d[0] &= 248U;
    ws->d[31] &= 127U;
    ws->d[31] |= 64U;

    ed_scalarbase(ws, &ws->p[0], ws->d);
    ed_pack(ws, pk, &ws->p[0]);

    memcpy(sk, seed, 32U);
    memcpy(sk + 32U, pk, 32U);
    ssh_zero_mem(ws, sizeof(*ws));
    free(ws);
    return true;
}

bool ssh_ed25519_sign(
    uint8_t sig[64],
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t sk[64]
)
{
    struct curve_ws *ws = (struct curve_ws *)calloc(1U, sizeof(*ws));

    if (ws == NULL) {
        return false;
    }
    ssh_sha512(sk, 32U, ws->d);
    ws->d[0] &= 248U;
    ws->d[31] &= 127U;
    ws->d[31] |= 64U;

    ssh_sha512_init(&ws->sha);
    ssh_sha512_update(&ws->sha, ws->d + 32U, 32U);
    if (msg_len > 0U) {
        ssh_sha512_update(&ws->sha, msg, msg_len);
    }
    ssh_sha512_final(&ws->sha, ws->r);
    ed_reduce(ws, ws->r);

    ed_scalarbase(ws, &ws->p[0], ws->r);
    ed_pack(ws, sig, &ws->p[0]);

    ssh_sha512_init(&ws->sha);
    ssh_sha512_update(&ws->sha, sig, 32U);
    ssh_sha512_update(&ws->sha, sk + 32U, 32U);
    if (msg_len > 0U) {
        ssh_sha512_update(&ws->sha, msg, msg_len);
    }
    ssh_sha512_final(&ws->sha, ws->h);
    ed_reduce(ws, ws->h);

    for (int i = 0; i < 64; ++i) ws->x64[i] = 0;
    for (int i = 0; i < 32; ++i) ws->x64[i] = (int64_t)ws->r[i];
    for (int i = 0; i < 32; ++i) {
        for (int j = 0; j < 32; ++j) {
            ws->x64[i + j] += (int64_t)ws->h[i] * (int64_t)ws->d[j];
        }
    }
    ed_modL(sig + 32U, ws->x64);

    ssh_zero_mem(ws, sizeof(*ws));
    free(ws);
    return true;
}

bool ssh_ed25519_verify(
    const uint8_t sig[64],
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t pk[32]
)
{
    if (!ed_scalar_lt_L(sig + 32U) || !is_canonical_field_bytes(sig)) {
        return false;
    }
    struct curve_ws *ws = (struct curve_ws *)calloc(1U, sizeof(*ws));

    if (ws == NULL) {
        return false;
    }
    /* ws->p[2] = -A, ws->p[0] = [h](-A), ws->p[1] = [S]B */
    if (!ed_unpackneg(ws, &ws->p[2], pk)) {
        ssh_zero_mem(ws, sizeof(*ws));
        free(ws);
        return false;
    }
    ssh_sha512_init(&ws->sha);
    ssh_sha512_update(&ws->sha, sig, 32U);
    ssh_sha512_update(&ws->sha, pk, 32U);
    if (msg_len > 0U) {
        ssh_sha512_update(&ws->sha, msg, msg_len);
    }
    ssh_sha512_final(&ws->sha, ws->h);
    ed_reduce(ws, ws->h);

    ed_scalarmult(ws, &ws->p[0], &ws->p[2], ws->h);
    ed_scalarbase(ws, &ws->p[1], sig + 32U);
    ed_add(ws, &ws->p[0], &ws->p[1]);

    uint8_t t[32];

    ed_pack(ws, t, &ws->p[0]);
    bool ok = ssh_ct_eq(t, sig, 32U);

    ssh_zero_mem(ws, sizeof(*ws));
    free(ws);
    return ok;
}
