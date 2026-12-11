#include "lib/posix/posix_xsi_ext_core.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * 1. 48-bit Linear Congruential Generator (*rand48)
 * ========================================================================= */

void micros_rand48_init(struct micros_rand48_state *st)
{
    st->x[0] = 0x330eU;
    st->x[1] = 0xabcdU;
    st->x[2] = 0x1234U;
    st->a[0] = 0xe66dU;
    st->a[1] = 0xdeecU;
    st->a[2] = 0x0005U;
    st->c = 0x000bU;
    st->prev[0] = st->prev[1] = st->prev[2] = 0U;
}

static uint64_t rand48_step(const struct micros_rand48_state *st, unsigned short xsubi[3])
{
    uint64_t x = (uint64_t)xsubi[0]
        | ((uint64_t)xsubi[1] << 16)
        | ((uint64_t)xsubi[2] << 32);
    uint64_t a = (uint64_t)st->a[0]
        | ((uint64_t)st->a[1] << 16)
        | ((uint64_t)st->a[2] << 32);
    x = (x * a + (uint64_t)st->c) & UINT64_C(0xffffffffffff);
    xsubi[0] = (unsigned short)(x & 0xffffU);
    xsubi[1] = (unsigned short)((x >> 16) & 0xffffU);
    xsubi[2] = (unsigned short)((x >> 32) & 0xffffU);
    return x;
}

double micros_erand48_core(struct micros_rand48_state *st, unsigned short xsubi[3])
{
    uint64_t x = rand48_step(st, xsubi);
    return (double)x * (1.0 / 281474976710656.0);
}

long micros_nrand48_core(struct micros_rand48_state *st, unsigned short xsubi[3])
{
    uint64_t x = rand48_step(st, xsubi);
    return (long)(x >> 17);
}

long micros_jrand48_core(struct micros_rand48_state *st, unsigned short xsubi[3])
{
    uint64_t x = rand48_step(st, xsubi);
    int32_t s = (int32_t)(uint32_t)(x >> 16);
    return (long)s;
}

void micros_srand48_core(struct micros_rand48_state *st, long seedval)
{
    uint32_t s = (uint32_t)seedval;
    st->x[0] = 0x330eU;
    st->x[1] = (uint16_t)(s & 0xffffU);
    st->x[2] = (uint16_t)((s >> 16) & 0xffffU);
    st->a[0] = 0xe66dU;
    st->a[1] = 0xdeecU;
    st->a[2] = 0x0005U;
    st->c = 0x000bU;
}

unsigned short *micros_seed48_core(struct micros_rand48_state *st, unsigned short seed16v[3])
{
    st->prev[0] = st->x[0];
    st->prev[1] = st->x[1];
    st->prev[2] = st->x[2];
    st->x[0] = (uint16_t)seed16v[0];
    st->x[1] = (uint16_t)seed16v[1];
    st->x[2] = (uint16_t)seed16v[2];
    st->a[0] = 0xe66dU;
    st->a[1] = 0xdeecU;
    st->a[2] = 0x0005U;
    st->c = 0x000bU;
    return st->prev;
}

void micros_lcong48_core(struct micros_rand48_state *st, unsigned short param[7])
{
    st->x[0] = (uint16_t)param[0];
    st->x[1] = (uint16_t)param[1];
    st->x[2] = (uint16_t)param[2];
    st->a[0] = (uint16_t)param[3];
    st->a[1] = (uint16_t)param[4];
    st->a[2] = (uint16_t)param[5];
    st->c = (uint16_t)param[6];
}

/* =========================================================================
 * 2. Nonlinear Additive-Feedback PRNG (random/srandom/initstate/setstate)
 * ========================================================================= */

static uint32_t rnd_rd32(const uint8_t *buf, size_t idx)
{
    uint32_t v = 0U;
    memcpy(&v, buf + idx * 4U, 4U);
    return v;
}

static void rnd_wr32(uint8_t *buf, size_t idx, uint32_t v)
{
    memcpy(buf + idx * 4U, &v, 4U);
}

static void rnd_save_hdr(struct micros_random_state *rs)
{
    if (rs->buf == NULL) return;
    uint32_t hdr = ((uint32_t)(rs->deg & 0xff) << 24)
        | ((uint32_t)(rs->sep & 0xff) << 16)
        | ((uint32_t)(rs->fptr & 0xff) << 8)
        | (uint32_t)(rs->rptr & 0xff);
    rnd_wr32(rs->buf, 0U, hdr);
}

static bool rnd_load_hdr(struct micros_random_state *rs, uint8_t *buf)
{
    uint32_t hdr = rnd_rd32(buf, 0U);
    int deg = (int)((hdr >> 24) & 0xffU);
    int sep = (int)((hdr >> 16) & 0xffU);
    int fptr = (int)((hdr >> 8) & 0xffU);
    int rptr = (int)(hdr & 0xffU);
    bool valid = (deg == 0 && sep == 0 && fptr == 0 && rptr == 0)
        || (deg == 7 && sep == 3)
        || (deg == 15 && sep == 1)
        || (deg == 31 && sep == 3)
        || (deg == 63 && sep == 1);
    if (!valid || (deg > 0 && (fptr < 0 || fptr >= deg || rptr < 0 || rptr >= deg
                               || ((fptr - rptr + deg) % deg) != sep))) {
        return false;
    }
    rs->buf = buf;
    rs->deg = deg;
    rs->sep = sep;
    rs->fptr = fptr;
    rs->rptr = rptr;
    rs->initialized = true;
    return true;
}

static void rnd_init_buf(struct micros_random_state *rs, unsigned int seed, char *state, size_t size)
{
    if (size < 32U) {
        rs->deg = 0; rs->sep = 0;
    } else if (size < 64U) {
        rs->deg = 7; rs->sep = 3;
    } else if (size < 128U) {
        rs->deg = 15; rs->sep = 1;
    } else if (size < 256U) {
        rs->deg = 31; rs->sep = 3;
    } else {
        rs->deg = 63; rs->sep = 1;
    }
    rs->buf = (uint8_t *)state;
    rs->size = size;
    rs->fptr = rs->sep;
    rs->rptr = 0;
    rs->initialized = true;
    micros_srandom_core(rs, seed);
}

static void rnd_ensure_init(struct micros_random_state *rs)
{
    if (!rs->initialized) {
        rnd_init_buf(rs, 1U, (char *)rs->default_buf, sizeof(rs->default_buf));
    }
}

void micros_srandom_core(struct micros_random_state *rs, unsigned int seed)
{
    rnd_ensure_init(rs);
    uint32_t s = seed == 0U ? 1U : (uint32_t)seed;
    if (rs->deg == 0) {
        rnd_wr32(rs->buf, 1U, s);
        rnd_save_hdr(rs);
        return;
    }
    rnd_wr32(rs->buf, 1U, s);
    for (int i = 1; i < rs->deg; ++i) {
        /* Park-Miller Lehmer generator to seed state words without 64-bit overflow. */
        int32_t hi = (int32_t)(s / 127773U);
        int32_t lo = (int32_t)(s % 127773U);
        int32_t test = 16807 * lo - 2836 * hi;
        s = (uint32_t)(test > 0 ? test : (test + 2147483647));
        rnd_wr32(rs->buf, (size_t)(i + 1), s);
    }
    rs->fptr = rs->sep;
    rs->rptr = 0;
    rnd_save_hdr(rs);
    for (int i = 0; i < 10 * rs->deg; ++i) {
        (void)micros_random_core(rs);
    }
}

long micros_random_core(struct micros_random_state *rs)
{
    rnd_ensure_init(rs);
    if (rs->deg == 0) {
        uint32_t v = rnd_rd32(rs->buf, 1U);
        v = v * 1103515245U + 12345U;
        rnd_wr32(rs->buf, 1U, v);
        return (long)(v & 0x7fffffffU);
    }
    uint32_t f = rnd_rd32(rs->buf, (size_t)(rs->fptr + 1));
    uint32_t r = rnd_rd32(rs->buf, (size_t)(rs->rptr + 1));
    uint32_t nv = f + r;
    rnd_wr32(rs->buf, (size_t)(rs->fptr + 1), nv);
    if (++rs->fptr >= rs->deg) rs->fptr = 0;
    if (++rs->rptr >= rs->deg) rs->rptr = 0;
    rnd_save_hdr(rs);
    return (long)(nv >> 1);
}

char *micros_initstate_core(struct micros_random_state *rs, unsigned int seed, char *state, size_t size)
{
    if (state == NULL || size < 8U) {
        return NULL;
    }
    rnd_ensure_init(rs);
    char *old = (char *)rs->buf;
    rnd_save_hdr(rs);
    rnd_init_buf(rs, seed, state, size);
    return old;
}

char *micros_setstate_core(struct micros_random_state *rs, char *state)
{
    if (state == NULL) {
        return NULL;
    }
    rnd_ensure_init(rs);
    char *old = (char *)rs->buf;
    rnd_save_hdr(rs);
    if (!rnd_load_hdr(rs, (uint8_t *)state)) {
        return NULL;
    }
    return old;
}

/* =========================================================================
 * 3. Radix-64 (a64l / l64a)
 * ========================================================================= */

static const char RADIX64_CHARS[64] =
    "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

long micros_a64l_core(const char *s)
{
    if (s == NULL) {
        return 0L;
    }
    uint32_t acc = 0U;
    for (int i = 0; i < 6 && s[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)s[i];
        uint32_t d = 0U;
        if (c == '.') d = 0U;
        else if (c == '/') d = 1U;
        else if (c >= '0' && c <= '9') d = (uint32_t)(c - '0' + 2);
        else if (c >= 'A' && c <= 'Z') d = (uint32_t)(c - 'A' + 12);
        else if (c >= 'a' && c <= 'z') d = (uint32_t)(c - 'a' + 38);
        else break;
        acc |= (d << (i * 6));
    }
    return (long)(int32_t)acc;
}

char *micros_l64a_core(long value, char out[8])
{
    uint32_t v = (uint32_t)value;
    int i = 0;
    while (v != 0U && i < 6) {
        out[i++] = RADIX64_CHARS[v & 63U];
        v >>= 6;
    }
    out[i] = '\0';
    return out;
}

/* =========================================================================
 * 4. Self-Contained FIPS 180-4 SHA-256 & POSIX Salted crypt()
 * ========================================================================= */

struct sha256_ctx {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t buf[64];
    size_t buflen;
};

static const uint32_t SHA256_K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static uint32_t rotr32(uint32_t x, unsigned int n)
{
    return (x >> n) | (x << (32U - n));
}

static void sha256_transform(struct sha256_ctx *c, const uint8_t block[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[i * 4] << 24)
            | ((uint32_t)block[i * 4 + 1] << 16)
            | ((uint32_t)block[i * 4 + 2] << 8)
            | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7U) ^ rotr32(w[i - 15], 18U) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17U) ^ rotr32(w[i - 2], 19U) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->state[0], b = c->state[1], cc = c->state[2], d = c->state[3];
    uint32_t e = c->state[4], f = c->state[5], g = c->state[6], h = c->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + SHA256_K[i] + w[i];
        uint32_t S0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->state[0] += a; c->state[1] += b; c->state[2] += cc; c->state[3] += d;
    c->state[4] += e; c->state[5] += f; c->state[6] += g; c->state[7] += h;
}

static void sha256_init(struct sha256_ctx *c)
{
    c->state[0] = 0x6a09e667U; c->state[1] = 0xbb67ae85U;
    c->state[2] = 0x3c6ef372U; c->state[3] = 0xa54ff53aU;
    c->state[4] = 0x510e527fU; c->state[5] = 0x9b05688cU;
    c->state[6] = 0x1f83d9abU; c->state[7] = 0x5be0cd19U;
    c->bitcount = 0U;
    c->buflen = 0U;
}

static void sha256_update(struct sha256_ctx *c, const uint8_t *data, size_t len)
{
    c->bitcount += (uint64_t)len * 8U;
    while (len > 0U) {
        size_t take = 64U - c->buflen;
        if (take > len) take = len;
        memcpy(c->buf + c->buflen, data, take);
        c->buflen += take;
        data += take;
        len -= take;
        if (c->buflen == 64U) {
            sha256_transform(c, c->buf);
            c->buflen = 0U;
        }
    }
}

static void sha256_final(struct sha256_ctx *c, uint8_t digest[32])
{
    uint64_t bits = c->bitcount;
    uint8_t pad = 0x80U;
    sha256_update(c, &pad, 1U);
    uint8_t zero = 0U;
    while (c->buflen != 56U) {
        sha256_update(c, &zero, 1U);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i) {
        len_be[i] = (uint8_t)((bits >> (56 - i * 8)) & 0xffU);
    }
    sha256_update(c, len_be, 8U);
    for (int i = 0; i < 8; ++i) {
        digest[i * 4] = (uint8_t)((c->state[i] >> 24) & 0xffU);
        digest[i * 4 + 1] = (uint8_t)((c->state[i] >> 16) & 0xffU);
        digest[i * 4 + 2] = (uint8_t)((c->state[i] >> 8) & 0xffU);
        digest[i * 4 + 3] = (uint8_t)(c->state[i] & 0xffU);
    }
}

static bool is_crypt_salt_char(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
        || (ch >= '0' && ch <= '9') || ch == '.' || ch == '/';
}

int micros_crypt_core(const char *key, const char *salt, char *out, size_t out_cap)
{
    if (key == NULL || salt == NULL || out == NULL || out_cap < 16U) {
        return -1;
    }
    size_t klen = strlen(key);
    struct sha256_ctx ctx;
    uint8_t digest[32];

    if (strncmp(salt, "$5$", 3U) == 0) {
        const char *sp = salt + 3;
        size_t slen = 0U;
        while (sp[slen] != '\0' && sp[slen] != '$' && slen < 16U) {
            if (!is_crypt_salt_char(sp[slen])) return -1;
            ++slen;
        }
        if (slen == 0U || out_cap < 3U + slen + 1U + 43U + 1U) {
            return -1;
        }
        sha256_init(&ctx);
        sha256_update(&ctx, (const uint8_t *)sp, slen);
        sha256_update(&ctx, (const uint8_t *)key, klen);
        sha256_final(&ctx, digest);
        for (int r = 0; r < 1000; ++r) {
            sha256_init(&ctx);
            sha256_update(&ctx, digest, 32U);
            sha256_update(&ctx, (const uint8_t *)((r & 1) ? key : sp), (r & 1) ? klen : slen);
            sha256_final(&ctx, digest);
        }
        size_t pos = 0U;
        memcpy(out, "$5$", 3U);
        pos = 3U;
        memcpy(out + pos, sp, slen);
        pos += slen;
        out[pos++] = '$';
        for (size_t i = 0U; i < 43U; ++i) {
            size_t bit = i * 6U;
            size_t bi = bit / 8U;
            size_t bo = bit % 8U;
            uint32_t v = (uint32_t)digest[bi] >> bo;
            if (bi + 1U < 32U) v |= ((uint32_t)digest[bi + 1U] << (8U - bo));
            out[pos++] = RADIX64_CHARS[v & 63U];
        }
        out[pos] = '\0';
        return 0;
    }

    if (!is_crypt_salt_char(salt[0]) || !is_crypt_salt_char(salt[1])) {
        return -1;
    }
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)salt, 2U);
    sha256_update(&ctx, (const uint8_t *)key, klen);
    sha256_final(&ctx, digest);
    for (int r = 0; r < 256; ++r) {
        sha256_init(&ctx);
        sha256_update(&ctx, digest, 32U);
        sha256_update(&ctx, (const uint8_t *)salt, 2U);
        sha256_update(&ctx, (const uint8_t *)key, klen);
        sha256_final(&ctx, digest);
    }
    out[0] = salt[0];
    out[1] = salt[1];
    for (size_t i = 0U; i < 11U; ++i) {
        size_t bit = i * 6U;
        size_t bi = bit / 8U;
        size_t bo = bit % 8U;
        uint32_t v = ((uint32_t)digest[bi] >> bo) | ((uint32_t)digest[bi + 1U] << (8U - bo));
        out[2U + i] = RADIX64_CHARS[v & 63U];
    }
    out[13] = '\0';
    return 0;
}

/* =========================================================================
 * 5. <libgen.h> basename / dirname
 * ========================================================================= */

char *micros_basename_core(char *path)
{
    static char dot[2] = ".";
    static char slash[2] = "/";
    if (path == NULL || path[0] == '\0') {
        return dot;
    }
    size_t len = strlen(path);
    while (len > 1U && path[len - 1U] == '/') {
        path[--len] = '\0';
    }
    if (len == 1U && path[0] == '/') {
        return slash;
    }
    char *last = strrchr(path, '/');
    return last != NULL ? (last + 1) : path;
}

char *micros_dirname_core(char *path)
{
    static char dot[2] = ".";
    static char slash[2] = "/";
    if (path == NULL || path[0] == '\0') {
        return dot;
    }
    size_t len = strlen(path);
    while (len > 1U && path[len - 1U] == '/') {
        path[--len] = '\0';
    }
    if (len == 1U && path[0] == '/') {
        return slash;
    }
    while (len > 0U && path[len - 1U] != '/') {
        --len;
    }
    if (len == 0U) {
        return dot;
    }
    while (len > 1U && path[len - 1U] == '/') {
        --len;
    }
    path[len] = '\0';
    return path;
}

/* =========================================================================
 * 6. <search.h>: hsearch, tsearch, lsearch, insque/remque
 * ========================================================================= */

static uint64_t hs_fnv1a(const char *s)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        h ^= (uint64_t)*p;
        h *= UINT64_C(1099511628211);
    }
    return h;
}

int micros_hcreate_core(struct micros_hsearch_table *ht, size_t nel)
{
    if (ht == NULL) {
        return 0;
    }
    micros_hdestroy_core(ht);
    size_t want = nel < 8U ? 16U : nel;
    if (want > SIZE_MAX / 4U) {
        return 0;
    }
    size_t cap = 16U;
    while (cap < want + want / 2U + 4U) {
        if (cap > SIZE_MAX / 2U) return 0;
        cap *= 2U;
    }
    ht->slots = (struct micros_hsearch_entry *)calloc(cap, sizeof(*ht->slots));
    if (ht->slots == NULL) {
        return 0;
    }
    ht->cap = cap;
    ht->used = 0U;
    return 1;
}

void micros_hdestroy_core(struct micros_hsearch_table *ht)
{
    if (ht == NULL) return;
    free(ht->slots);
    ht->slots = NULL;
    ht->cap = 0U;
    ht->used = 0U;
}

struct micros_hsearch_entry *micros_hsearch_core(
    struct micros_hsearch_table *ht,
    struct micros_hsearch_entry item,
    bool enter
)
{
    if (ht == NULL || ht->slots == NULL || ht->cap == 0U || item.key == NULL) {
        return NULL;
    }
    size_t mask = ht->cap - 1U;
    size_t idx = (size_t)(hs_fnv1a(item.key) & (uint64_t)mask);
    for (size_t probe = 0U; probe < ht->cap; ++probe) {
        struct micros_hsearch_entry *slot = &ht->slots[(idx + probe) & mask];
        if (slot->key == NULL) {
            if (!enter || ht->used + 1U >= ht->cap) {
                return NULL;
            }
            slot->key = item.key;
            slot->data = item.data;
            ++ht->used;
            return slot;
        }
        if (strcmp(slot->key, item.key) == 0) {
            return slot;
        }
    }
    return NULL;
}

struct xsi_qelem {
    struct xsi_qelem *q_forw;
    struct xsi_qelem *q_back;
};

void micros_insque_core(void *element, void *pred)
{
    struct xsi_qelem *e = (struct xsi_qelem *)element;
    struct xsi_qelem *p = (struct xsi_qelem *)pred;
    if (e == NULL) return;
    if (p == NULL) {
        e->q_forw = NULL;
        e->q_back = NULL;
        return;
    }
    e->q_forw = p->q_forw;
    e->q_back = p;
    if (p->q_forw != NULL) {
        p->q_forw->q_back = e;
    }
    p->q_forw = e;
}

void micros_remque_core(void *element)
{
    struct xsi_qelem *e = (struct xsi_qelem *)element;
    if (e == NULL) return;
    if (e->q_back != NULL) {
        e->q_back->q_forw = e->q_forw;
    }
    if (e->q_forw != NULL) {
        e->q_forw->q_back = e->q_back;
    }
    e->q_forw = NULL;
    e->q_back = NULL;
}

void *micros_lfind_core(
    const void *key,
    const void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
)
{
    if (key == NULL || base == NULL || nelp == NULL || compar == NULL || width == 0U) {
        return NULL;
    }
    const uint8_t *p = (const uint8_t *)base;
    for (size_t i = 0U; i < *nelp; ++i) {
        if (compar(key, p + i * width) == 0) {
            return (void *)(p + i * width);
        }
    }
    return NULL;
}

void *micros_lsearch_core(
    const void *key,
    void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
)
{
    void *found = micros_lfind_core(key, base, nelp, width, compar);
    if (found != NULL) {
        return found;
    }
    if (key == NULL || base == NULL || nelp == NULL || compar == NULL || width == 0U) {
        return NULL;
    }
    uint8_t *dst = (uint8_t *)base + (*nelp) * width;
    memcpy(dst, key, width);
    ++(*nelp);
    return dst;
}

struct xsi_tnode {
    const void *key; /* POSIX requires *(void **)node == key */
    struct xsi_tnode *left;
    struct xsi_tnode *right;
};

void *micros_tsearch_core(
    const void *key,
    void **rootp,
    int (*compar)(const void *, const void *)
)
{
    if (rootp == NULL || compar == NULL) {
        return NULL;
    }
    struct xsi_tnode **cur = (struct xsi_tnode **)rootp;
    while (*cur != NULL) {
        int cmp = compar(key, (*cur)->key);
        if (cmp == 0) {
            return *cur;
        }
        cur = cmp < 0 ? &(*cur)->left : &(*cur)->right;
    }
    struct xsi_tnode *n = (struct xsi_tnode *)calloc(1U, sizeof(*n));
    if (n == NULL) {
        return NULL;
    }
    n->key = key;
    *cur = n;
    return n;
}

void *micros_tfind_core(
    const void *key,
    void *const *rootp,
    int (*compar)(const void *, const void *)
)
{
    if (rootp == NULL || compar == NULL) {
        return NULL;
    }
    const struct xsi_tnode *cur = (const struct xsi_tnode *)*rootp;
    while (cur != NULL) {
        int cmp = compar(key, cur->key);
        if (cmp == 0) {
            return (void *)cur;
        }
        cur = cmp < 0 ? cur->left : cur->right;
    }
    return NULL;
}

void *micros_tdelete_core(
    const void *key,
    void **rootp,
    int (*compar)(const void *, const void *)
)
{
    if (rootp == NULL || *rootp == NULL || compar == NULL) {
        return NULL;
    }
    struct xsi_tnode **link = (struct xsi_tnode **)rootp;
    struct xsi_tnode *parent = NULL;
    while (*link != NULL) {
        int cmp = compar(key, (*link)->key);
        if (cmp == 0) break;
        parent = *link;
        link = cmp < 0 ? &(*link)->left : &(*link)->right;
    }
    struct xsi_tnode *target = *link;
    if (target == NULL) {
        return NULL;
    }
    if (target->left == NULL) {
        *link = target->right;
    } else if (target->right == NULL) {
        *link = target->left;
    } else {
        struct xsi_tnode **slink = &target->right;
        while ((*slink)->left != NULL) {
            slink = &(*slink)->left;
        }
        struct xsi_tnode *succ = *slink;
        *slink = succ->right;
        succ->left = target->left;
        succ->right = target->right;
        *link = succ;
    }
    free(target);
    /* POSIX: return pointer to parent of deleted node, or non-NULL if root was deleted. */
    return parent != NULL ? (void *)parent : (void *)rootp;
}

static void twalk_rec(
    const struct xsi_tnode *n,
    void (*action)(const void *, int, int, void *),
    void *ctx,
    int depth
)
{
    if (n == NULL) return;
    if (n->left == NULL && n->right == NULL) {
        action(n, 3 /* leaf */, depth, ctx);
        return;
    }
    action(n, 0 /* preorder */, depth, ctx);
    twalk_rec(n->left, action, ctx, depth + 1);
    action(n, 1 /* postorder */, depth, ctx);
    twalk_rec(n->right, action, ctx, depth + 1);
    action(n, 2 /* endorder */, depth, ctx);
}

void micros_twalk_core(
    const void *root,
    void (*action)(const void *, int, int, void *),
    void *ctx
)
{
    if (root == NULL || action == NULL) return;
    twalk_rec((const struct xsi_tnode *)root, action, ctx, 0);
}

/* =========================================================================
 * 7. <fmtmsg.h> Message Formatter
 * ========================================================================= */

static void fmt_append(char *out, size_t cap, size_t *len, const char *s)
{
    if (s == NULL) return;
    while (*s != '\0' && *len + 1U < cap) {
        out[(*len)++] = *s++;
    }
    if (cap > 0U) out[*len] = '\0';
}

static const char *lookup_severity_str(int severity, const char *sev_env, char custom[32])
{
    switch (severity) {
    case 0: return NULL;
    case 1: return "HALT";
    case 2: return "ERROR";
    case 3: return "WARNING";
    case 4: return "INFO";
    default: break;
    }
    if (sev_env == NULL || sev_env[0] == '\0' || severity < 5) {
        return NULL;
    }
    const char *p = sev_env;
    while (*p != '\0') {
        const char *end = strchr(p, ':');
        size_t tlen = end != NULL ? (size_t)(end - p) : strlen(p);
        const char *c1 = (const char *)memchr(p, ',', tlen);
        if (c1 != NULL) {
            size_t rem1 = tlen - (size_t)(c1 - p) - 1U;
            const char *c2 = (const char *)memchr(c1 + 1, ',', rem1);
            if (c2 != NULL) {
                char *ep = NULL;
                long lv = strtol(c1 + 1, &ep, 10);
                if (ep == c2 && lv == (long)severity) {
                    size_t plen = tlen - (size_t)(c2 - p) - 1U;
                    if (plen >= 32U) plen = 31U;
                    memcpy(custom, c2 + 1, plen);
                    custom[plen] = '\0';
                    return custom;
                }
            }
        }
        if (end == NULL) break;
        p = end + 1;
    }
    return NULL;
}

int micros_fmtmsg_format(
    const char *label,
    int severity,
    const char *text,
    const char *action,
    const char *tag,
    const char *msgverb_env,
    const char *sev_level_env,
    char *out,
    size_t out_cap
)
{
    if (out == NULL || out_cap == 0U) {
        return -1;
    }
    out[0] = '\0';
    bool show_lbl = true, show_sev = true, show_txt = true, show_act = true, show_tag = true;

    if (msgverb_env != NULL && msgverb_env[0] != '\0') {
        bool v_lbl = false, v_sev = false, v_txt = false, v_act = false, v_tag = false;
        bool valid = true;
        const char *p = msgverb_env;
        while (*p != '\0') {
            const char *colon = strchr(p, ':');
            size_t n = colon != NULL ? (size_t)(colon - p) : strlen(p);
            if (n == 5U && memcmp(p, "label", 5U) == 0) v_lbl = true;
            else if (n == 8U && memcmp(p, "severity", 8U) == 0) v_sev = true;
            else if (n == 4U && memcmp(p, "text", 4U) == 0) v_txt = true;
            else if (n == 6U && memcmp(p, "action", 6U) == 0) v_act = true;
            else if (n == 3U && memcmp(p, "tag", 3U) == 0) v_tag = true;
            else { valid = false; break; }
            if (colon == NULL) break;
            if (colon[1] == '\0') { valid = false; break; }
            p = colon + 1;
        }
        if (valid && (v_lbl || v_sev || v_txt || v_act || v_tag)) {
            show_lbl = v_lbl; show_sev = v_sev; show_txt = v_txt;
            show_act = v_act; show_tag = v_tag;
        }
    }

    char custom_sev[32];
    const char *sev_str = lookup_severity_str(severity, sev_level_env, custom_sev);
    if (severity != 0 && sev_str == NULL) {
        return -1;
    }
    size_t len = 0U;
    bool need_sep = false;

    if (show_lbl && label != NULL && label[0] != '\0') {
        fmt_append(out, out_cap, &len, label);
        need_sep = true;
    }
    if (show_sev && sev_str != NULL && sev_str[0] != '\0') {
        if (need_sep) fmt_append(out, out_cap, &len, ": ");
        fmt_append(out, out_cap, &len, sev_str);
        need_sep = true;
    }
    if (show_txt && text != NULL && text[0] != '\0') {
        if (need_sep) fmt_append(out, out_cap, &len, ": ");
        fmt_append(out, out_cap, &len, text);
        need_sep = true;
    }
    if (need_sep) {
        fmt_append(out, out_cap, &len, "\n");
    }
    bool line2 = false;
    if (show_act && action != NULL && action[0] != '\0') {
        fmt_append(out, out_cap, &len, "TO FIX: ");
        fmt_append(out, out_cap, &len, action);
        line2 = true;
    }
    if (show_tag && tag != NULL && tag[0] != '\0') {
        if (line2) fmt_append(out, out_cap, &len, "  ");
        fmt_append(out, out_cap, &len, tag);
        line2 = true;
    }
    if (line2) {
        fmt_append(out, out_cap, &len, "\n");
    }
    return 0;
}

/* =========================================================================
 * 8. <time.h> strptime()
 * ========================================================================= */

static bool match_ci_prefix(const char *buf, const char *word, size_t *matched_out)
{
    size_t wl = strlen(word);
    for (size_t i = 0U; i < wl; ++i) {
        if (buf[i] == '\0' || tolower((unsigned char)buf[i]) != tolower((unsigned char)word[i])) {
            return false;
        }
    }
    *matched_out = wl;
    return true;
}

static bool parse_uint_range(const char **p_io, int max_digits, int min_v, int max_v, int *out)
{
    const char *p = *p_io;
    while (*p == ' ' || *p == '\t') ++p;
    int v = 0;
    int cnt = 0;
    while (cnt < max_digits && isdigit((unsigned char)*p)) {
        v = v * 10 + (*p - '0');
        ++p;
        ++cnt;
    }
    if (cnt == 0 || v < min_v || v > max_v) {
        return false;
    }
    *out = v;
    *p_io = p;
    return true;
}

struct strptime_state {
    int century;
    int y_val;
    bool have_y;
    bool have_Y;
    bool have_I;
    int ampm;
};

static char *strptime_rec(const char *buf, const char *fmt, struct tm *tm, struct strptime_state *st)
{
    static const char *const wdays_full[7] = {
        "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
    };
    static const char *const wdays_abbr[7] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };
    static const char *const mons_full[12] = {
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December"
    };
    static const char *const mons_abbr[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    const char *b = buf;
    for (const char *f = fmt; *f != '\0'; ++f) {
        if (isspace((unsigned char)*f)) {
            while (isspace((unsigned char)*b)) ++b;
            continue;
        }
        if (*f != '%') {
            if (*b != *f) return NULL;
            ++b;
            continue;
        }
        ++f;
        if (*f == 'E' || *f == 'O') {
            ++f;
        }
        if (*f == '\0') return NULL;

        int v = 0;
        size_t ml = 0U;
        switch (*f) {
        case '%':
            if (*b != '%') return NULL;
            ++b;
            break;
        case 'n':
        case 't':
            while (isspace((unsigned char)*b)) ++b;
            break;
        case 'a':
        case 'A': {
            bool ok = false;
            for (int i = 0; i < 7; ++i) {
                if (match_ci_prefix(b, wdays_full[i], &ml) || match_ci_prefix(b, wdays_abbr[i], &ml)) {
                    tm->tm_wday = i;
                    b += ml;
                    ok = true;
                    break;
                }
            }
            if (!ok) return NULL;
            break;
        }
        case 'b':
        case 'B':
        case 'h': {
            bool ok = false;
            for (int i = 0; i < 12; ++i) {
                if (match_ci_prefix(b, mons_full[i], &ml) || match_ci_prefix(b, mons_abbr[i], &ml)) {
                    tm->tm_mon = i;
                    b += ml;
                    ok = true;
                    break;
                }
            }
            if (!ok) return NULL;
            break;
        }
        case 'C':
            if (!parse_uint_range(&b, 2, 0, 99, &v)) return NULL;
            st->century = v;
            break;
        case 'd':
        case 'e':
            if (!parse_uint_range(&b, 2, 1, 31, &v)) return NULL;
            tm->tm_mday = v;
            break;
        case 'H':
            if (!parse_uint_range(&b, 2, 0, 23, &v)) return NULL;
            tm->tm_hour = v;
            st->have_I = false;
            break;
        case 'I':
            if (!parse_uint_range(&b, 2, 1, 12, &v)) return NULL;
            tm->tm_hour = (v == 12) ? 0 : v;
            st->have_I = true;
            break;
        case 'j':
            if (!parse_uint_range(&b, 3, 1, 366, &v)) return NULL;
            tm->tm_yday = v - 1;
            break;
        case 'm':
            if (!parse_uint_range(&b, 2, 1, 12, &v)) return NULL;
            tm->tm_mon = v - 1;
            break;
        case 'M':
            if (!parse_uint_range(&b, 2, 0, 59, &v)) return NULL;
            tm->tm_min = v;
            break;
        case 'S':
            if (!parse_uint_range(&b, 2, 0, 60, &v)) return NULL;
            tm->tm_sec = v;
            break;
        case 'w':
            if (!parse_uint_range(&b, 1, 0, 6, &v)) return NULL;
            tm->tm_wday = v;
            break;
        case 'U':
        case 'W':
            if (!parse_uint_range(&b, 2, 0, 53, &v)) return NULL;
            break;
        case 'y':
            if (!parse_uint_range(&b, 2, 0, 99, &v)) return NULL;
            st->y_val = v;
            st->have_y = true;
            st->have_Y = false;
            break;
        case 'Y':
            if (!parse_uint_range(&b, 4, 0, 9999, &v)) return NULL;
            tm->tm_year = v - 1900;
            st->have_Y = true;
            break;
        case 'p':
            if (match_ci_prefix(b, "AM", &ml)) {
                st->ampm = 1;
                b += ml;
            } else if (match_ci_prefix(b, "PM", &ml)) {
                st->ampm = 2;
                b += ml;
            } else {
                return NULL;
            }
            break;
        case 'D':
            b = strptime_rec(b, "%m/%d/%y", tm, st);
            if (b == NULL) return NULL;
            break;
        case 'F':
            b = strptime_rec(b, "%Y-%m-%d", tm, st);
            if (b == NULL) return NULL;
            break;
        case 'R':
            b = strptime_rec(b, "%H:%M", tm, st);
            if (b == NULL) return NULL;
            break;
        case 'T':
        case 'X':
            b = strptime_rec(b, "%H:%M:%S", tm, st);
            if (b == NULL) return NULL;
            break;
        case 'r':
            b = strptime_rec(b, "%I:%M:%S %p", tm, st);
            if (b == NULL) return NULL;
            break;
        case 'x':
            b = strptime_rec(b, "%m/%d/%y", tm, st);
            if (b == NULL) return NULL;
            break;
        case 'c':
            b = strptime_rec(b, "%a %b %e %H:%M:%S %Y", tm, st);
            if (b == NULL) return NULL;
            break;
        default:
            return NULL;
        }
    }
    return (char *)b;
}

char *micros_strptime_core(const char *buf, const char *format, struct tm *tm)
{
    if (buf == NULL || format == NULL || tm == NULL) {
        return NULL;
    }
    struct strptime_state st = {
        .century = -1, .y_val = 0, .have_y = false, .have_Y = false, .have_I = false, .ampm = 0
    };
    char *res = strptime_rec(buf, format, tm, &st);
    if (res != NULL) {
        if (!st.have_Y && (st.century >= 0 || st.have_y)) {
            if (st.century >= 0 && st.have_y) {
                tm->tm_year = st.century * 100 + st.y_val - 1900;
            } else if (st.century >= 0) {
                tm->tm_year = st.century * 100 - 1900;
            } else {
                tm->tm_year = (st.y_val >= 69) ? st.y_val : (st.y_val + 100);
            }
        }
        if (st.have_I) {
            if (st.ampm == 2 && tm->tm_hour >= 0 && tm->tm_hour < 12) {
                tm->tm_hour += 12;
            } else if (st.ampm == 1 && tm->tm_hour == 12) {
                tm->tm_hour = 0;
            }
        }
    }
    return res;
}

/* =========================================================================
 * 9. <math.h> XSI Bessel Functions (j0, j1, jn, y0, y1, yn)
 * ========================================================================= */

static const double BESSEL_PI = 3.1415926535897932384626433832795;
static const double BESSEL_EULER = 0.5772156649015328606065120900824;

static void hankel_pq(double nu, double x, double *p_out, double *q_out)
{
    double mu = 4.0 * nu * nu;
    double inv8x = 1.0 / (8.0 * x);
    double p = 1.0;
    double q = 0.0;
    double term = 1.0;
    for (int k = 1; k <= 12; ++k) {
        double m = (double)(2 * k - 1);
        term *= (mu - m * m) * inv8x / (double)k;
        if ((k & 1) != 0) {
            q += ((k & 2) != 0 ? -term : term);
        } else {
            p += ((k & 2) != 0 ? -term : term);
        }
        if (fabs(term) < 1e-16) break;
    }
    *p_out = p;
    *q_out = q;
}

double micros_j0_core(double x)
{
    if (isnan(x)) return x;
    double ax = fabs(x);
    if (isinf(ax)) return 0.0;
    if (ax <= 12.0) {
        double z = -0.25 * ax * ax;
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k <= 45; ++k) {
            term *= z / ((double)k * (double)k);
            sum += term;
            if (fabs(term) <= 1e-16 * fabs(sum)) break;
        }
        return sum;
    }
    double p = 0.0, q = 0.0;
    hankel_pq(0.0, ax, &p, &q);
    double chi = ax - 0.25 * BESSEL_PI;
    return sqrt(2.0 / (BESSEL_PI * ax)) * (p * cos(chi) - q * sin(chi));
}

double micros_j1_core(double x)
{
    if (isnan(x)) return x;
    double ax = fabs(x);
    if (isinf(ax)) return 0.0;
    double res;
    if (ax <= 12.0) {
        double z = -0.25 * ax * ax;
        double sum = 0.5 * ax;
        double term = sum;
        for (int k = 1; k <= 45; ++k) {
            term *= z / ((double)k * (double)(k + 1));
            sum += term;
            if (fabs(term) <= 1e-16 * fabs(sum)) break;
        }
        res = sum;
    } else {
        double p = 0.0, q = 0.0;
        hankel_pq(1.0, ax, &p, &q);
        double chi = ax - 0.75 * BESSEL_PI;
        res = sqrt(2.0 / (BESSEL_PI * ax)) * (p * cos(chi) - q * sin(chi));
    }
    return x < 0.0 ? -res : res;
}

double micros_jn_core(int n, double x)
{
    if (isnan(x)) return x;
    int sign = 1;
    uint32_t un = (n < 0) ? (0U - (uint32_t)n) : (uint32_t)n;
    if (n < 0 && (un & 1U) != 0U) {
        sign = -sign;
    }
    if (un == 0U) return micros_j0_core(x);
    if (un == 1U) return sign * micros_j1_core(x);
    if (x == 0.0 || isinf(x)) return 0.0;

    if (x < 0.0) {
        x = -x;
        if ((un & 1U) != 0U) sign = -sign;
    }
    if ((double)un < x) {
        /* Upward recurrence is stable when un < x. */
        double bjm = micros_j0_core(x);
        double bj = micros_j1_core(x);
        for (uint32_t k = 1U; k < un; ++k) {
            double bjp = (2.0 * (double)k / x) * bj - bjm;
            bjm = bj;
            bj = bjp;
        }
        return sign * bj;
    }
    /* For un >= x, bound via leading term (x/2)^un / un! to handle tiny x and huge un in O(1). */
    double dn = (double)un;
    double lterm = dn * log(0.5 * x) - lgamma(dn + 1.0);
    if (lterm < -750.0) {
        return 0.0;
    }
    if (x * x <= 1e-15 * dn) {
        return sign * exp(lterm);
    }
    /* Miller's downward recurrence with dynamic rescaling so bj never overflows. */
    uint64_t m = (uint64_t)un + 40U + (uint64_t)(2.0 * sqrt(dn));
    if ((m & 1U) != 0U) ++m;
    double bjp = 0.0;
    double bj = 1.0;
    double sum = 0.0;
    double ans = 0.0;
    for (uint64_t k = m; k >= 1U; --k) {
        double bjm = (2.0 * (double)k / x) * bj - bjp;
        bjp = bj;
        bj = bjm;
        double abj = fabs(bj);
        if (abj > 1e100) {
            double scale = 1.0 / abj;
            bj *= scale;
            bjp *= scale;
            ans *= scale;
            sum *= scale;
        }
        if ((k & 1U) == 1U) {
            /* k-1 is even */
            sum += bj;
        }
        if (k - 1U == (uint64_t)un) {
            ans = bj;
        }
    }
    /* Normalize via J0(x) + 2*J2(x) + 2*J4(x) + ... = 1: sum currently has J0 + J2 + J4 + ... */
    double norm = 2.0 * sum - bj;
    if (norm == 0.0) return 0.0;
    return sign * (ans / norm);
}

double micros_y0_core(double x)
{
    if (isnan(x)) return x;
    if (x < 0.0) return (double)NAN;
    if (x == 0.0) return -(double)INFINITY;
    if (isinf(x)) return 0.0;

    if (x <= 12.0) {
        double z = -0.25 * x * x;
        double j0v = 1.0;
        double term = 1.0;
        double hsum = 0.0;
        double harm = 0.0;
        for (int k = 1; k <= 45; ++k) {
            term *= z / ((double)k * (double)k);
            j0v += term;
            harm += 1.0 / (double)k;
            hsum += term * harm;
            if (fabs(term) * harm <= 1e-16 * (fabs(hsum) + 1.0)) break;
        }
        return (2.0 / BESSEL_PI) * ((log(0.5 * x) + BESSEL_EULER) * j0v - hsum);
    }
    double p = 0.0, q = 0.0;
    hankel_pq(0.0, x, &p, &q);
    double chi = x - 0.25 * BESSEL_PI;
    return sqrt(2.0 / (BESSEL_PI * x)) * (p * sin(chi) + q * cos(chi));
}

double micros_y1_core(double x)
{
    if (isnan(x)) return x;
    if (x < 0.0) return (double)NAN;
    if (x == 0.0) return -(double)INFINITY;
    if (isinf(x)) return 0.0;

    if (x <= 12.0) {
        double z = -0.25 * x * x;
        double j1v = 0.5 * x;
        double term = 1.0; /* (-x^2/4)^k / (k! (k+1)!) */
        double harm = 0.0;
        double s = 1.0;    /* k=0: H_0 + H_1 = 1.0 */
        for (int k = 1; k <= 45; ++k) {
            term *= z / ((double)k * (double)(k + 1));
            j1v += 0.5 * x * term;
            harm += 1.0 / (double)k;
            double hpair = 2.0 * harm + 1.0 / (double)(k + 1);
            s += term * hpair;
            if (fabs(term) * hpair <= 1e-16 * (fabs(s) + 1.0)) break;
        }
        return (2.0 / BESSEL_PI) * ((log(0.5 * x) + BESSEL_EULER) * j1v - (1.0 / x) - 0.25 * x * s);
    }
    double p = 0.0, q = 0.0;
    hankel_pq(1.0, x, &p, &q);
    double chi = x - 0.75 * BESSEL_PI;
    return sqrt(2.0 / (BESSEL_PI * x)) * (p * sin(chi) + q * cos(chi));
}

double micros_yn_core(int n, double x)
{
    if (isnan(x)) return x;
    if (x < 0.0) return (double)NAN;
    if (x == 0.0) return -(double)INFINITY;
    if (isinf(x)) return 0.0;

    int sign = 1;
    uint32_t un = (n < 0) ? (0U - (uint32_t)n) : (uint32_t)n;
    if (n < 0 && (un & 1U) != 0U) {
        sign = -sign;
    }
    if (un == 0U) return micros_y0_core(x);
    if (un == 1U) return sign * micros_y1_core(x);

    double bym = micros_y0_core(x);
    double by = micros_y1_core(x);
    for (uint32_t k = 1U; k < un; ++k) {
        double byp = (2.0 * (double)k / x) * by - bym;
        bym = by;
        by = byp;
        if (isinf(by)) break;
    }
    return sign * by;
}

/* =========================================================================
 * 10. Misc XSI: swab, ffsl, ffsll
 * ========================================================================= */

void micros_swab_core(const void *src, void *dest, ptrdiff_t nbytes)
{
    if (src == NULL || dest == NULL || nbytes <= 1) {
        return;
    }
    const uint8_t *s = (const uint8_t *)src;
    uint8_t *d = (uint8_t *)dest;
    size_t pairs = (size_t)nbytes / 2U;
    for (size_t i = 0U; i < pairs; ++i) {
        uint8_t b0 = s[2U * i];
        uint8_t b1 = s[2U * i + 1U];
        d[2U * i] = b1;
        d[2U * i + 1U] = b0;
    }
}

int micros_ffsl_core(long value)
{
    unsigned long u = (unsigned long)value;
    if (u == 0UL) return 0;
    int bit = 1;
    while ((u & 1UL) == 0UL) {
        u >>= 1;
        ++bit;
    }
    return bit;
}

int micros_ffsll_core(long long value)
{
    unsigned long long u = (unsigned long long)value;
    if (u == 0ULL) return 0;
    int bit = 1;
    while ((u & 1ULL) == 0ULL) {
        u >>= 1;
        ++bit;
    }
    return bit;
}
