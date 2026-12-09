#include "user/posix_lang_utils/lu_core.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Arbitrary-precision decimal numbers (little-endian base 10) ---- */

struct bc_num {
    int sign;     /* +1 or -1 */
    int scale;    /* fractional digits >= 0 */
    size_t len;   /* number of digits >= 1 */
    uint8_t *d;   /* d[0] = 10^-scale digit */
};

static struct bc_num bc_num_zero(int scale)
{
    struct bc_num n = {.sign = 1, .scale = scale < 0 ? 0 : scale, .len = 0, .d = NULL};

    n.len = (size_t)n.scale + 1U;
    n.d = (uint8_t *)calloc(n.len, 1U);
    if (n.d == NULL) {
        n.len = 0;
        n.scale = 0;
    }
    return n;
}

static void bc_num_free(struct bc_num *n)
{
    free(n->d);
    n->d = NULL;
    n->len = 0;
    n->scale = 0;
    n->sign = 1;
}

static void bc_num_norm(struct bc_num *n)
{
    size_t min_len;
    bool all_zero = true;

    if (n->d == NULL || n->len == 0) {
        *n = bc_num_zero(0);
        return;
    }
    min_len = (size_t)n->scale + 1U;
    while (n->len > min_len && n->d[n->len - 1U] == 0) {
        --n->len;
    }
    for (size_t i = 0; i < n->len; ++i) {
        if (n->d[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) {
        n->sign = 1;
    }
}

static struct bc_num bc_num_clone(const struct bc_num *src)
{
    struct bc_num out = {.sign = src->sign, .scale = src->scale, .len = src->len, .d = NULL};

    if (src->d == NULL || src->len == 0) {
        return bc_num_zero(0);
    }
    out.d = (uint8_t *)malloc(src->len);
    if (out.d != NULL) {
        memcpy(out.d, src->d, src->len);
    } else {
        out.len = 0;
        out.scale = 0;
    }
    return out;
}

static struct bc_num bc_num_from_i64(int64_t v)
{
    uint64_t mag;
    uint8_t tmp[32];
    size_t len = 0;
    struct bc_num out = {.sign = 1, .scale = 0, .len = 0, .d = NULL};

    if (v < 0) {
        out.sign = -1;
        mag = (uint64_t)(-(v + 1)) + 1U;
    } else {
        mag = (uint64_t)v;
    }
    if (mag == 0) {
        return bc_num_zero(0);
    }
    while (mag > 0) {
        tmp[len++] = (uint8_t)(mag % 10U);
        mag /= 10U;
    }
    out.d = (uint8_t *)malloc(len);
    if (out.d == NULL) {
        return bc_num_zero(0);
    }
    memcpy(out.d, tmp, len);
    out.len = len;
    return out;
}

static bool bc_num_is_zero(const struct bc_num *n)
{
    for (size_t i = 0; i < n->len; ++i) {
        if (n->d[i] != 0) {
            return false;
        }
    }
    return true;
}

static int64_t bc_num_to_i64(const struct bc_num *n)
{
    uint64_t acc = 0;

    for (size_t i = n->len; i > (size_t)n->scale; --i) {
        if (acc > UINT64_MAX / 10U) {
            return n->sign < 0 ? INT64_MIN : INT64_MAX;
        }
        acc = acc * 10U + (uint64_t)n->d[i - 1U];
    }
    if (n->sign < 0) {
        if (acc >= (uint64_t)INT64_MAX + 1U) {
            return INT64_MIN;
        }
        return -(int64_t)acc;
    }
    if (acc > (uint64_t)INT64_MAX) {
        return INT64_MAX;
    }
    return (int64_t)acc;
}

static struct bc_num bc_num_rescale(const struct bc_num *a, int new_scale)
{
    struct bc_num out;

    if (new_scale < 0) {
        new_scale = 0;
    }
    if (new_scale == a->scale) {
        return bc_num_clone(a);
    }
    if (new_scale > a->scale) {
        size_t shift = (size_t)(new_scale - a->scale);

        out.sign = a->sign;
        out.scale = new_scale;
        out.len = a->len + shift;
        out.d = (uint8_t *)calloc(out.len, 1U);
        if (out.d == NULL) {
            return bc_num_zero(0);
        }
        memcpy(out.d + shift, a->d, a->len);
        bc_num_norm(&out);
        return out;
    }
    {
        size_t drop = (size_t)(a->scale - new_scale);

        if (drop >= a->len) {
            return bc_num_zero(new_scale);
        }
        out.sign = a->sign;
        out.scale = new_scale;
        out.len = a->len - drop;
        out.d = (uint8_t *)malloc(out.len);
        if (out.d == NULL) {
            return bc_num_zero(0);
        }
        memcpy(out.d, a->d + drop, out.len);
        bc_num_norm(&out);
        return out;
    }
}

static int bc_cmp_mag_aligned(const struct bc_num *a, const struct bc_num *b)
{
    size_t max_len = a->len > b->len ? a->len : b->len;

    for (size_t i = max_len; i > 0; --i) {
        uint8_t da = (i - 1U) < a->len ? a->d[i - 1U] : 0;
        uint8_t db = (i - 1U) < b->len ? b->d[i - 1U] : 0;

        if (da != db) {
            return da < db ? -1 : 1;
        }
    }
    return 0;
}

static int bc_num_cmp(const struct bc_num *a, const struct bc_num *b)
{
    bool az = bc_num_is_zero(a);
    bool bz = bc_num_is_zero(b);

    if (az && bz) return 0;
    if (az) return b->sign > 0 ? -1 : 1;
    if (bz) return a->sign > 0 ? 1 : -1;
    if (a->sign != b->sign) {
        return a->sign > b->sign ? 1 : -1;
    }
    int ms = a->scale > b->scale ? a->scale : b->scale;
    struct bc_num aa = bc_num_rescale(a, ms);
    struct bc_num bb = bc_num_rescale(b, ms);
    int c = bc_cmp_mag_aligned(&aa, &bb);

    bc_num_free(&aa);
    bc_num_free(&bb);
    return a->sign > 0 ? c : -c;
}

static struct bc_num bc_num_add_signed(const struct bc_num *a, const struct bc_num *b, int b_sign_mul)
{
    int ms = a->scale > b->scale ? a->scale : b->scale;
    struct bc_num aa = bc_num_rescale(a, ms);
    struct bc_num bb = bc_num_rescale(b, ms);
    int bs = bb.sign * b_sign_mul;
    size_t max_len = aa.len > bb.len ? aa.len : bb.len;
    struct bc_num out = {.sign = 1, .scale = ms, .len = max_len + 1U, .d = NULL};

    out.d = (uint8_t *)calloc(out.len, 1U);
    if (out.d == NULL) {
        bc_num_free(&aa);
        bc_num_free(&bb);
        return bc_num_zero(0);
    }
    if (aa.sign == bs) {
        unsigned int carry = 0;

        out.sign = aa.sign;
        for (size_t i = 0; i < max_len; ++i) {
            unsigned int s = carry + (i < aa.len ? aa.d[i] : 0U) + (i < bb.len ? bb.d[i] : 0U);

            out.d[i] = (uint8_t)(s % 10U);
            carry = s / 10U;
        }
        out.d[max_len] = (uint8_t)carry;
    } else {
        int c = bc_cmp_mag_aligned(&aa, &bb);
        const struct bc_num *hi = c >= 0 ? &aa : &bb;
        const struct bc_num *lo = c >= 0 ? &bb : &aa;
        int borrow = 0;

        out.sign = c >= 0 ? aa.sign : bs;
        for (size_t i = 0; i < hi->len; ++i) {
            int diff = (int)hi->d[i] - (i < lo->len ? (int)lo->d[i] : 0) - borrow;

            if (diff < 0) {
                diff += 10;
                borrow = 1;
            } else {
                borrow = 0;
            }
            out.d[i] = (uint8_t)diff;
        }
    }
    bc_num_free(&aa);
    bc_num_free(&bb);
    bc_num_norm(&out);
    return out;
}

static struct bc_num bc_num_add(const struct bc_num *a, const struct bc_num *b)
{
    return bc_num_add_signed(a, b, 1);
}

static struct bc_num bc_num_sub(const struct bc_num *a, const struct bc_num *b)
{
    return bc_num_add_signed(a, b, -1);
}

static struct bc_num bc_num_mul(const struct bc_num *a, const struct bc_num *b, int env_scale)
{
    int full_scale = a->scale + b->scale;
    int max_ab = a->scale > b->scale ? a->scale : b->scale;
    int target_scale = env_scale > max_ab ? env_scale : max_ab;
    struct bc_num raw = {.sign = a->sign * b->sign, .scale = full_scale, .len = a->len + b->len, .d = NULL};

    if (target_scale > full_scale) {
        target_scale = full_scale;
    }
    raw.d = (uint8_t *)calloc(raw.len, 1U);
    if (raw.d == NULL) {
        return bc_num_zero(0);
    }
    for (size_t i = 0; i < a->len; ++i) {
        unsigned int carry = 0;

        if (a->d[i] == 0) {
            continue;
        }
        for (size_t j = 0; j < b->len; ++j) {
            unsigned int v = (unsigned int)raw.d[i + j]
                + (unsigned int)a->d[i] * (unsigned int)b->d[j] + carry;

            raw.d[i + j] = (uint8_t)(v % 10U);
            carry = v / 10U;
        }
        raw.d[i + b->len] = (uint8_t)(raw.d[i + b->len] + carry);
    }
    bc_num_norm(&raw);
    if (raw.scale != target_scale) {
        struct bc_num trimmed = bc_num_rescale(&raw, target_scale);

        bc_num_free(&raw);
        return trimmed;
    }
    return raw;
}

static struct bc_num bc_num_div(
    const struct bc_num *a,
    const struct bc_num *b,
    int target_scale,
    bool *div_zero
)
{
    if (bc_num_is_zero(b)) {
        if (div_zero != NULL) *div_zero = true;
        return bc_num_zero(target_scale);
    }
    /* Compute floor((|a| * 10^(target_scale + b->scale - a->scale)) / |b|). */
    int shift = target_scale + b->scale - a->scale;
    struct bc_num num;
    struct bc_num den;

    if (shift >= 0) {
        num.sign = 1;
        num.scale = 0;
        num.len = a->len + (size_t)shift;
        num.d = (uint8_t *)calloc(num.len, 1U);
        if (num.d == NULL) return bc_num_zero(0);
        memcpy(num.d + (size_t)shift, a->d, a->len);
    } else {
        size_t drop = (size_t)(-shift);

        if (drop >= a->len) {
            return bc_num_zero(target_scale);
        }
        num.sign = 1;
        num.scale = 0;
        num.len = a->len - drop;
        num.d = (uint8_t *)malloc(num.len);
        if (num.d == NULL) return bc_num_zero(0);
        memcpy(num.d, a->d + drop, num.len);
    }
    bc_num_norm(&num);
    den = bc_num_clone(b);
    den.sign = 1;
    den.scale = 0;
    bc_num_norm(&den);

    /* Strip trailing zeros shared by num and den? Not needed; digit-by-digit long division! */
    struct bc_num q = {.sign = a->sign * b->sign, .scale = target_scale, .len = num.len + 1U, .d = NULL};
    struct bc_num rem = bc_num_zero(0);

    if (q.len < (size_t)target_scale + 1U) {
        q.len = (size_t)target_scale + 1U;
    }
    q.d = (uint8_t *)calloc(q.len, 1U);
    if (q.d == NULL) {
        bc_num_free(&num);
        bc_num_free(&den);
        bc_num_free(&rem);
        return bc_num_zero(0);
    }
    for (size_t i = num.len; i > 0; --i) {
        /* rem = rem * 10 + num.d[i - 1] */
        uint8_t *nr = (uint8_t *)calloc(rem.len + 1U, 1U);

        if (nr == NULL) {
            bc_num_free(&num);
            bc_num_free(&den);
            bc_num_free(&rem);
            bc_num_free(&q);
            return bc_num_zero(0);
        }
        memcpy(nr + 1U, rem.d, rem.len);
        nr[0] = num.d[i - 1U];
        free(rem.d);
        rem.d = nr;
        ++rem.len;
        bc_num_norm(&rem);

        uint8_t digit = 0;
        while (bc_cmp_mag_aligned(&rem, &den) >= 0) {
            struct bc_num next_rem = bc_num_sub(&rem, &den);

            bc_num_free(&rem);
            rem = next_rem;
            ++digit;
        }
        q.d[i - 1U] = digit;
    }
    bc_num_free(&num);
    bc_num_free(&den);
    bc_num_free(&rem);
    bc_num_norm(&q);
    return q;
}

static struct bc_num bc_num_mod(
    const struct bc_num *a,
    const struct bc_num *b,
    int env_scale,
    bool *div_zero
)
{
    struct bc_num q = bc_num_div(a, b, env_scale, div_zero);

    if (div_zero != NULL && *div_zero) {
        bc_num_free(&q);
        return bc_num_zero(env_scale);
    }
    int prod_scale = env_scale + b->scale;
    struct bc_num qb = bc_num_mul(&q, b, prod_scale);
    struct bc_num r = bc_num_sub(a, &qb);
    int want = prod_scale > a->scale ? prod_scale : a->scale;
    struct bc_num res = bc_num_rescale(&r, want);

    bc_num_free(&q);
    bc_num_free(&qb);
    bc_num_free(&r);
    return res;
}

static struct bc_num bc_num_pow(
    const struct bc_num *a,
    const struct bc_num *b,
    int env_scale,
    bool *div_zero
)
{
    int64_t exp = bc_num_to_i64(b);
    bool neg = exp < 0;
    uint64_t e = neg ? (uint64_t)(-(exp + 1)) + 1U : (uint64_t)exp;
    int work_scale = env_scale;
    int mul_scale = env_scale + 4;

    if (!neg) {
        if (e == 0) {
            work_scale = 0;
        } else {
            int min_s = env_scale > a->scale ? env_scale : a->scale;
            if (a->scale == 0) {
                work_scale = 0;
            } else if (e > (uint64_t)min_s / (uint64_t)a->scale) {
                work_scale = min_s;
            } else {
                work_scale = (int)((uint64_t)a->scale * e);
            }
        }
    }
    if (a->scale > 0 && a->scale <= 1000) {
        mul_scale = a->scale * 16 + env_scale + 4;
        if (mul_scale > 2048) mul_scale = 2048;
    }
    struct bc_num acc = bc_num_from_i64(1);
    struct bc_num base = bc_num_clone(a);

    while (e > 0) {
        if ((e & 1U) != 0) {
            struct bc_num next = bc_num_mul(&acc, &base, mul_scale);
            bc_num_free(&acc);
            acc = next;
        }
        e >>= 1;
        if (e > 0) {
            struct bc_num sq = bc_num_mul(&base, &base, mul_scale);
            bc_num_free(&base);
            base = sq;
        }
    }
    bc_num_free(&base);
    if (neg) {
        struct bc_num one = bc_num_from_i64(1);
        struct bc_num inv = bc_num_div(&one, &acc, env_scale, div_zero);

        bc_num_free(&one);
        bc_num_free(&acc);
        return inv;
    }
    {
        struct bc_num res = bc_num_rescale(&acc, work_scale);

        bc_num_free(&acc);
        return res;
    }
}

static struct bc_num bc_num_sqrt(const struct bc_num *a, int env_scale, bool *err_out)
{
    if (a->sign < 0 && !bc_num_is_zero(a)) {
        if (err_out != NULL) *err_out = true;
        return bc_num_zero(env_scale);
    }
    int rscale = env_scale > a->scale ? env_scale : a->scale;
    if (bc_num_is_zero(a)) {
        return bc_num_zero(rscale);
    }
    int wscale = rscale + 4;
    struct bc_num two = bc_num_from_i64(2);
    struct bc_num x = bc_num_rescale(a, wscale);
    struct bc_num one = bc_num_from_i64(1);

    if (bc_num_cmp(&x, &one) < 0) {
        bc_num_free(&x);
        x = bc_num_rescale(&one, wscale);
    }
    for (int iter = 0; iter < 200; ++iter) {
        bool dz = false;
        struct bc_num q = bc_num_div(a, &x, wscale, &dz);
        struct bc_num sum = bc_num_add(&x, &q);
        struct bc_num next = bc_num_div(&sum, &two, wscale, &dz);
        bool same = (bc_num_cmp(&next, &x) == 0);

        bc_num_free(&q);
        bc_num_free(&sum);
        bc_num_free(&x);
        x = next;
        if (same) {
            break;
        }
    }
    bc_num_free(&two);
    bc_num_free(&one);
    {
        struct bc_num res = bc_num_rescale(&x, rscale);

        bc_num_free(&x);
        return res;
    }
}

/* ---- -l math library in arbitrary precision ---- */

static struct bc_num bc_math_exp(const struct bc_num *x, int scale)
{
    int ws = scale + 8;
    struct bc_num arg = bc_num_rescale(x, ws);
    struct bc_num half = bc_num_from_i64(2);
    struct bc_num lim = bc_num_from_i64(1);
    int halves = 0;
    bool dz = false;

    while (bc_num_cmp(&arg, &lim) > 0 || (arg.sign < 0 && bc_num_to_i64(&arg) <= -1)) {
        struct bc_num next = bc_num_div(&arg, &half, ws, &dz);
        bc_num_free(&arg);
        arg = next;
        ++halves;
        if (halves > 60) break;
    }
    struct bc_num sum = bc_num_from_i64(1);
    struct bc_num term = bc_num_from_i64(1);
    for (int k = 1; k <= 80; ++k) {
        struct bc_num knum = bc_num_from_i64(k);
        struct bc_num t1 = bc_num_mul(&term, &arg, ws);
        struct bc_num t2 = bc_num_div(&t1, &knum, ws, &dz);
        struct bc_num ns = bc_num_add(&sum, &t2);

        bc_num_free(&knum);
        bc_num_free(&t1);
        bc_num_free(&term);
        bc_num_free(&sum);
        term = t2;
        sum = ns;
        if (bc_num_is_zero(&term)) {
            break;
        }
    }
    bc_num_free(&term);
    bc_num_free(&arg);
    bc_num_free(&half);
    bc_num_free(&lim);
    for (int i = 0; i < halves; ++i) {
        struct bc_num sq = bc_num_mul(&sum, &sum, ws);
        bc_num_free(&sum);
        sum = sq;
    }
    {
        struct bc_num res = bc_num_rescale(&sum, scale);
        bc_num_free(&sum);
        return res;
    }
}

static struct bc_num bc_math_atan(const struct bc_num *x, int scale)
{
    int ws = scale + 8;
    struct bc_num arg = bc_num_rescale(x, ws);
    struct bc_num one = bc_num_from_i64(1);
    struct bc_num two = bc_num_from_i64(2);
    struct bc_num quarter = bc_num_div(&one, &two, ws, NULL);
    int halves = 0;
    bool dz = false;

    /* Halve via atan(x) = 2 * atan(x / (1 + sqrt(1 + x^2))) until |arg| < 0.5 */
    for (; halves < 12; ++halves) {
        struct bc_num abs_a = bc_num_clone(&arg);
        abs_a.sign = 1;
        bool small = bc_num_cmp(&abs_a, &quarter) < 0;
        bc_num_free(&abs_a);
        if (small) break;

        struct bc_num sq = bc_num_mul(&arg, &arg, ws);
        struct bc_num op = bc_num_add(&one, &sq);
        struct bc_num rt = bc_num_sqrt(&op, ws, NULL);
        struct bc_num dn = bc_num_add(&one, &rt);
        struct bc_num na = bc_num_div(&arg, &dn, ws, &dz);

        bc_num_free(&sq);
        bc_num_free(&op);
        bc_num_free(&rt);
        bc_num_free(&dn);
        bc_num_free(&arg);
        arg = na;
    }
    struct bc_num x2 = bc_num_mul(&arg, &arg, ws);
    struct bc_num sum = bc_num_clone(&arg);
    struct bc_num pwr = bc_num_clone(&arg);
    for (int k = 1; k <= 80; ++k) {
        struct bc_num np = bc_num_mul(&pwr, &x2, ws);
        struct bc_num denom = bc_num_from_i64(2 * k + 1);
        struct bc_num term = bc_num_div(&np, &denom, ws, &dz);
        struct bc_num ns = (k % 2 == 1) ? bc_num_sub(&sum, &term) : bc_num_add(&sum, &term);

        bc_num_free(&pwr);
        bc_num_free(&denom);
        bc_num_free(&sum);
        pwr = np;
        sum = ns;
        bool zero = bc_num_is_zero(&term);
        bc_num_free(&term);
        if (zero) break;
    }
    for (int i = 0; i < halves; ++i) {
        struct bc_num d = bc_num_mul(&sum, &two, ws);
        bc_num_free(&sum);
        sum = d;
    }
    bc_num_free(&arg);
    bc_num_free(&x2);
    bc_num_free(&pwr);
    bc_num_free(&one);
    bc_num_free(&two);
    bc_num_free(&quarter);
    {
        struct bc_num res = bc_num_rescale(&sum, scale);
        bc_num_free(&sum);
        return res;
    }
}

static struct bc_num bc_math_sin_cos(const struct bc_num *x, int scale, bool is_cos)
{
    int ws = scale + 8;
    struct bc_num one = bc_num_from_i64(1);
    struct bc_num four = bc_num_from_i64(4);
    struct bc_num two = bc_num_from_i64(2);
    struct bc_num a1 = bc_math_atan(&one, ws);
    struct bc_num pi = bc_num_mul(&a1, &four, ws);
    struct bc_num twopi = bc_num_mul(&pi, &two, ws);
    bool dz = false;
    struct bc_num q = bc_num_div(x, &twopi, 0, &dz);
    struct bc_num qt = bc_num_mul(&q, &twopi, ws);
    struct bc_num r = bc_num_sub(x, &qt);
    struct bc_num x2 = bc_num_mul(&r, &r, ws);
    struct bc_num sum = is_cos ? bc_num_from_i64(1) : bc_num_clone(&r);
    struct bc_num term = bc_num_clone(&sum);

    for (int k = 1; k <= 80; ++k) {
        int d1 = is_cos ? (2 * k - 1) : (2 * k);
        int d2 = is_cos ? (2 * k) : (2 * k + 1);
        struct bc_num den = bc_num_from_i64((int64_t)d1 * (int64_t)d2);
        struct bc_num t1 = bc_num_mul(&term, &x2, ws);
        struct bc_num t2 = bc_num_div(&t1, &den, ws, &dz);
        struct bc_num ns = (k % 2 == 1) ? bc_num_sub(&sum, &t2) : bc_num_add(&sum, &t2);

        bc_num_free(&den);
        bc_num_free(&t1);
        bc_num_free(&term);
        bc_num_free(&sum);
        term = t2;
        sum = ns;
        if (bc_num_is_zero(&term)) break;
    }
    bc_num_free(&one);
    bc_num_free(&four);
    bc_num_free(&two);
    bc_num_free(&a1);
    bc_num_free(&pi);
    bc_num_free(&twopi);
    bc_num_free(&q);
    bc_num_free(&qt);
    bc_num_free(&r);
    bc_num_free(&x2);
    bc_num_free(&term);
    {
        struct bc_num res = bc_num_rescale(&sum, scale);
        bc_num_free(&sum);
        return res;
    }
}

static struct bc_num bc_math_ln(const struct bc_num *x, int scale, bool *err_out)
{
    if (x->sign < 0 || bc_num_is_zero(x)) {
        if (err_out != NULL) *err_out = true;
        return bc_num_zero(scale);
    }
    int ws = scale + 8;
    struct bc_num v = bc_num_rescale(x, ws);
    struct bc_num one = bc_num_from_i64(1);
    struct bc_num two = bc_num_from_i64(2);
    int k_roots = 0;

    /* Repeatedly take sqrt until v is close to 1 (0.5 < v < 1.5). */
    while (k_roots < 24) {
        struct bc_num diff = bc_num_sub(&v, &one);
        diff.sign = 1;
        struct bc_num thr = bc_num_div(&one, &two, ws, NULL);
        bool close = bc_num_cmp(&diff, &thr) < 0;
        bc_num_free(&diff);
        bc_num_free(&thr);
        if (close) break;
        struct bc_num rt = bc_num_sqrt(&v, ws, NULL);
        bc_num_free(&v);
        v = rt;
        ++k_roots;
    }
    /* ln(v) = 2 * atanh((v-1)/(v+1)) */
    struct bc_num num = bc_num_sub(&v, &one);
    struct bc_num den = bc_num_add(&v, &one);
    struct bc_num y = bc_num_div(&num, &den, ws, NULL);
    struct bc_num y2 = bc_num_mul(&y, &y, ws);
    struct bc_num sum = bc_num_clone(&y);
    struct bc_num pwr = bc_num_clone(&y);

    for (int k = 1; k <= 80; ++k) {
        struct bc_num np = bc_num_mul(&pwr, &y2, ws);
        struct bc_num kd = bc_num_from_i64(2 * k + 1);
        struct bc_num term = bc_num_div(&np, &kd, ws, NULL);
        struct bc_num ns = bc_num_add(&sum, &term);

        bc_num_free(&pwr);
        bc_num_free(&kd);
        bc_num_free(&sum);
        pwr = np;
        sum = ns;
        bool z = bc_num_is_zero(&term);
        bc_num_free(&term);
        if (z) break;
    }
    {
        struct bc_num mult = bc_num_from_i64((int64_t)1 << (k_roots + 1));
        struct bc_num scaled = bc_num_mul(&sum, &mult, ws);
        struct bc_num res = bc_num_rescale(&scaled, scale);

        bc_num_free(&mult);
        bc_num_free(&scaled);
        bc_num_free(&v);
        bc_num_free(&one);
        bc_num_free(&two);
        bc_num_free(&num);
        bc_num_free(&den);
        bc_num_free(&y);
        bc_num_free(&y2);
        bc_num_free(&sum);
        bc_num_free(&pwr);
        return res;
    }
}

static struct bc_num bc_math_bessel(int64_t n_ord, const struct bc_num *x, int scale)
{
    bool neg_ord = n_ord < 0;
    uint64_t mag = neg_ord ? (uint64_t)(-(n_ord + 1)) + 1U : (uint64_t)n_ord;
    if (mag > 1000U) {
        return bc_num_zero(scale);
    }
    int64_t n = (int64_t)mag;
    int ws = scale + 8;
    struct bc_num two = bc_num_from_i64(2);
    struct bc_num half_x = bc_num_div(x, &two, ws, NULL);
    struct bc_num neg_q2;
    struct bc_num term = bc_num_from_i64(1);
    struct bc_num sum;

    /* term_0 = (x/2)^n / n! */
    for (int64_t i = 1; i <= n; ++i) {
        struct bc_num inum = bc_num_from_i64(i);
        struct bc_num t1 = bc_num_mul(&term, &half_x, ws);
        struct bc_num t2 = bc_num_div(&t1, &inum, ws, NULL);

        bc_num_free(&inum);
        bc_num_free(&t1);
        bc_num_free(&term);
        term = t2;
    }
    sum = bc_num_clone(&term);
    neg_q2 = bc_num_mul(&half_x, &half_x, ws);
    if (!bc_num_is_zero(&neg_q2)) {
        neg_q2.sign = -neg_q2.sign;
    }
    for (int64_t k = 1; k <= 80; ++k) {
        struct bc_num denom = bc_num_from_i64(k * (n + k));
        struct bc_num t1 = bc_num_mul(&term, &neg_q2, ws);
        struct bc_num t2 = bc_num_div(&t1, &denom, ws, NULL);
        struct bc_num ns = bc_num_add(&sum, &t2);

        bc_num_free(&denom);
        bc_num_free(&t1);
        bc_num_free(&term);
        bc_num_free(&sum);
        term = t2;
        sum = ns;
        if (bc_num_is_zero(&term)) {
            break;
        }
    }
    if (neg_ord && (n & 1) != 0 && !bc_num_is_zero(&sum)) {
        sum.sign = -sum.sign;
    }
    bc_num_free(&two);
    bc_num_free(&half_x);
    bc_num_free(&neg_q2);
    bc_num_free(&term);
    {
        struct bc_num res = bc_num_rescale(&sum, scale);
        bc_num_free(&sum);
        return res;
    }
}

static struct bc_num bc_num_parse_base(const char *tok, int ibase)
{
    const char *dot = strchr(tok, '.');
    struct bc_num bnum = bc_num_from_i64(ibase);
    struct bc_num acc = bc_num_zero(0);
    bool single_digit = (dot == NULL && tok[0] != '\0' && tok[1] == '\0');

    for (const char *p = tok; *p != '\0' && p != dot; ++p) {
        int dv = isdigit((unsigned char)*p) ? (*p - '0') : (*p - 'A' + 10);
        if (!single_digit && dv >= ibase) dv = ibase - 1;
        struct bc_num d = bc_num_from_i64(dv);
        struct bc_num prod = bc_num_mul(&acc, &bnum, 0);
        struct bc_num sum = bc_num_add(&prod, &d);

        bc_num_free(&d);
        bc_num_free(&prod);
        bc_num_free(&acc);
        acc = sum;
    }
    if (dot != NULL && dot[1] != '\0') {
        size_t flen = strlen(dot + 1);
        struct bc_num fnum = bc_num_zero(0);
        struct bc_num fden = bc_num_from_i64(1);

        for (size_t i = 0; i < flen; ++i) {
            char c = dot[1 + i];
            int dv = isdigit((unsigned char)c) ? (c - '0') : (c - 'A' + 10);
            if (dv >= ibase) dv = ibase - 1;
            struct bc_num d = bc_num_from_i64(dv);
            struct bc_num p1 = bc_num_mul(&fnum, &bnum, 0);
            struct bc_num s1 = bc_num_add(&p1, &d);
            struct bc_num p2 = bc_num_mul(&fden, &bnum, 0);

            bc_num_free(&d);
            bc_num_free(&p1);
            bc_num_free(&fnum);
            bc_num_free(&fden);
            fnum = s1;
            fden = p2;
        }
        struct bc_num frac = bc_num_div(&fnum, &fden, (int)flen, NULL);
        struct bc_num sum = bc_num_add(&acc, &frac);

        bc_num_free(&fnum);
        bc_num_free(&fden);
        bc_num_free(&frac);
        bc_num_free(&acc);
        acc = sum;
    }
    bc_num_free(&bnum);
    return acc;
}

static void bc_print_wrapped_char(char c, int *col)
{
    if (*col >= 69) {
        (void)fputs("\\\n", stdout);
        *col = 0;
    }
    (void)putchar(c);
    ++(*col);
}

static void bc_num_print(const struct bc_num *n, int obase)
{
    int col = 0;

    if (n->sign < 0 && !bc_num_is_zero(n)) {
        bc_print_wrapped_char('-', &col);
    }
    if (obase == 10) {
        size_t int_digits = n->len > (size_t)n->scale ? n->len - (size_t)n->scale : 0U;

        if (int_digits == 0) {
            if (n->scale == 0) {
                bc_print_wrapped_char('0', &col);
            }
        } else {
            bool started = false;

            for (size_t i = n->len; i > (size_t)n->scale; --i) {
                uint8_t d = n->d[i - 1U];

                if (!started && d == 0 && i > (size_t)n->scale + 1U) {
                    continue;
                }
                if (i == (size_t)n->scale + 1U && !started && d == 0 && n->scale > 0) {
                    continue;
                }
                started = true;
                bc_print_wrapped_char((char)('0' + d), &col);
            }
        }
        if (n->scale > 0) {
            bc_print_wrapped_char('.', &col);
            for (size_t i = (size_t)n->scale; i > 0; --i) {
                uint8_t d = (i - 1U) < n->len ? n->d[i - 1U] : 0;

                bc_print_wrapped_char((char)('0' + d), &col);
            }
        }
        (void)putchar('\n');
        return;
    }
    /* Non-10 obase conversion (2..1000) */
    {
        struct bc_num abs_n = bc_num_clone(n);
        struct bc_num ipart = bc_num_rescale(&abs_n, 0);
        struct bc_num bnum = bc_num_from_i64(obase);
        int *out_d = NULL;
        size_t out_n = 0;
        size_t out_cap = 0;
        int width = obase <= 100 ? 2 : 3;

        abs_n.sign = 1;
        ipart.sign = 1;
        if (bc_num_is_zero(&ipart)) {
            if (n->scale == 0) {
                if (obase <= 16) {
                    bc_print_wrapped_char('0', &col);
                } else {
                    char buf[16];
                    (void)snprintf(buf, sizeof(buf), "%0*d", width, 0);
                    for (const char *p = buf; *p != '\0'; ++p) bc_print_wrapped_char(*p, &col);
                }
            }
        } else {
            struct bc_num cur = bc_num_clone(&ipart);
            while (!bc_num_is_zero(&cur)) {
                struct bc_num q = bc_num_div(&cur, &bnum, 0, NULL);
                struct bc_num qb = bc_num_mul(&q, &bnum, 0);
                struct bc_num r = bc_num_sub(&cur, &qb);
                int rv = (int)bc_num_to_i64(&r);

                bc_num_free(&qb);
                bc_num_free(&r);
                bc_num_free(&cur);
                cur = q;
                if (out_n == out_cap) {
                    size_t nc = out_cap == 0 ? 32U : out_cap * 2U;
                    int *nd = (int *)realloc(out_d, nc * sizeof(*nd));
                    if (nd == NULL) break;
                    out_d = nd;
                    out_cap = nc;
                }
                out_d[out_n++] = rv;
            }
            bc_num_free(&cur);
            for (size_t i = out_n; i > 0; --i) {
                int v = out_d[i - 1U];

                if (obase <= 16) {
                    bc_print_wrapped_char(v < 10 ? (char)('0' + v) : (char)('A' + v - 10), &col);
                } else {
                    char buf[16];

                    (void)snprintf(buf, sizeof(buf), "%s%0*d", i < out_n ? " " : "", width, v);
                    for (const char *p = buf; *p != '\0'; ++p) {
                        bc_print_wrapped_char(*p, &col);
                    }
                }
            }
        }
        if (n->scale > 0) {
            struct bc_num frac = bc_num_sub(&abs_n, &ipart);
            struct bc_num thresh = bc_num_from_i64(1);
            struct bc_num ten = bc_num_from_i64(10);
            struct bc_num lim = bc_num_from_i64(1);

            for (int k = 0; k < n->scale; ++k) {
                struct bc_num nt = bc_num_mul(&lim, &ten, 0);
                bc_num_free(&lim);
                lim = nt;
            }
            bc_print_wrapped_char('.', &col);
            for (int fdigits = 0; fdigits < 256; ++fdigits) {
                struct bc_num prod = bc_num_mul(&frac, &bnum, n->scale);
                struct bc_num dig_n = bc_num_rescale(&prod, 0);
                int dv = (int)bc_num_to_i64(&dig_n);
                struct bc_num next_f = bc_num_sub(&prod, &dig_n);
                struct bc_num next_t = bc_num_mul(&thresh, &bnum, 0);

                if (dv < 0) dv = 0;
                if (dv >= obase) dv = obase - 1;
                if (obase <= 16) {
                    bc_print_wrapped_char(dv < 10 ? (char)('0' + dv) : (char)('A' + dv - 10), &col);
                } else {
                    char buf[16];
                    (void)snprintf(buf, sizeof(buf), "%s%0*d", fdigits > 0 ? " " : "", width, dv);
                    for (const char *p = buf; *p != '\0'; ++p) bc_print_wrapped_char(*p, &col);
                }
                bc_num_free(&prod);
                bc_num_free(&dig_n);
                bc_num_free(&frac);
                bc_num_free(&thresh);
                frac = next_f;
                thresh = next_t;
                if (bc_num_cmp(&thresh, &lim) >= 0) break;
            }
            bc_num_free(&frac);
            bc_num_free(&thresh);
            bc_num_free(&ten);
            bc_num_free(&lim);
        }
        free(out_d);
        bc_num_free(&abs_n);
        bc_num_free(&ipart);
        bc_num_free(&bnum);
        (void)putchar('\n');
    }
}

/* ---- Lexer, AST, and Evaluator for POSIX bc ---- */

enum bc_tok_kind {
    BT_EOF = 0,
    BT_NL,
    BT_SEMI,
    BT_NUM,
    BT_STR,
    BT_IDENT,
    BT_LPAREN,
    BT_RPAREN,
    BT_LBRACE,
    BT_RBRACE,
    BT_LBRACK,
    BT_RBRACK,
    BT_COMMA,
    BT_PLUS,
    BT_MINUS,
    BT_STAR,
    BT_SLASH,
    BT_PCT,
    BT_CARET,
    BT_INC,
    BT_DEC,
    BT_ASSIGN,
    BT_PLUSEQ,
    BT_MINUSEQ,
    BT_STAREQ,
    BT_SLASHEQ,
    BT_PCTEQ,
    BT_CARETEQ,
    BT_EQ,
    BT_NE,
    BT_LT,
    BT_LE,
    BT_GT,
    BT_GE,
    BT_AND,
    BT_OR,
    BT_NOT,
    BT_IF,
    BT_ELSE,
    BT_WHILE,
    BT_FOR,
    BT_BREAK,
    BT_CONTINUE,
    BT_RETURN,
    BT_DEFINE,
    BT_AUTO,
    BT_QUIT,
    BT_SQRT,
    BT_LENGTH,
    BT_SCALE,
    BT_IBASE,
    BT_OBASE,
    BT_PRINT,
    BT_INVALID,
};

struct bc_tok {
    enum bc_tok_kind kind;
    char *text;
};

struct bc_node {
    int kind;
    int op;
    char *text;
    struct bc_node *a;
    struct bc_node *b;
    struct bc_node *c;
    struct bc_node *d;
    struct bc_node *next;
};

enum bc_node_kind {
    BN_NUM = 1,
    BN_STR,
    BN_VAR,
    BN_ARR,
    BN_ARR_REF,
    BN_SCALE_VAR,
    BN_IBASE_VAR,
    BN_OBASE_VAR,
    BN_UNARY,
    BN_BINARY,
    BN_ASSIGN,
    BN_INCDEC,
    BN_CALL,
    BN_SQRT,
    BN_LENGTH,
    BN_SCALE_FN,
    BN_EXPR_STMT,
    BN_PRINT_STMT,
    BN_BLOCK,
    BN_IF,
    BN_WHILE,
    BN_FOR,
    BN_BREAK,
    BN_CONTINUE,
    BN_RETURN,
    BN_QUIT,
    BN_DEF,
};

struct bc_var {
    char *name;
    struct bc_num val;
};

struct bc_arr_elem {
    int64_t idx;
    struct bc_num val;
};

struct bc_array {
    char *name;
    struct bc_arr_elem *elems;
    size_t count;
    size_t cap;
};

struct bc_func {
    char *name;
    char **params;
    bool *param_is_arr;
    size_t param_count;
    char **autos;
    bool *auto_is_arr;
    size_t auto_count;
    struct bc_node *body;
};

struct bc_env {
    int scale;
    int ibase;
    int obase;
    bool math_lib;
    bool quit;
    bool runtime_err;
    int call_depth;

    struct bc_var *vars;
    size_t var_count;
    size_t var_cap;

    struct bc_array *arrays;
    size_t arr_count;
    size_t arr_cap;

    struct bc_func *funcs;
    size_t func_count;
    size_t func_cap;

    struct bc_node **all_nodes;
    size_t node_count;
    size_t node_cap;
};

struct bc_parser {
    struct bc_tok *toks;
    size_t count;
    size_t pos;
    struct bc_env *env;
    bool error;
};

static struct bc_node *bc_new_node(struct bc_env *env, int kind)
{
    struct bc_node *n = (struct bc_node *)calloc(1U, sizeof(*n));

    if (n == NULL) return NULL;
    n->kind = kind;
    if (env->node_count == env->node_cap) {
        size_t nc = env->node_cap == 0 ? 64U : env->node_cap * 2U;
        struct bc_node **na = (struct bc_node **)realloc(env->all_nodes, nc * sizeof(*na));
        if (na == NULL) { free(n); return NULL; }
        env->all_nodes = na;
        env->node_cap = nc;
    }
    env->all_nodes[env->node_count++] = n;
    return n;
}

static char *bc_strdup(const char *s, size_t len)
{
    char *p = (char *)malloc(len + 1U);
    if (p != NULL) {
        if (len > 0) memcpy(p, s, len);
        p[len] = '\0';
    }
    return p;
}

static bool bc_lex(const char *src, struct bc_tok **toks_out, size_t *count_out)
{
    struct bc_tok *toks = NULL;
    size_t n = 0;
    size_t cap = 0;
    const char *p = src;

    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r') ++p;
        if (*p == '\\' && p[1] == '\n') { p += 2; continue; }
        if (*p == '/' && p[1] == '*') {
            p += 2;
            while (*p != '\0' && !(*p == '*' && p[1] == '/')) ++p;
            if (*p != '\0') p += 2;
            continue;
        }
        if (*p == '#') {
            while (*p != '\0' && *p != '\n') ++p;
            continue;
        }
        if (n + 2U > cap) {
            size_t nc = cap == 0 ? 64U : cap * 2U;
            struct bc_tok *nt = (struct bc_tok *)realloc(toks, nc * sizeof(*nt));
            if (nt == NULL) {
                for (size_t i = 0; i < n; ++i) free(toks[i].text);
                free(toks);
                return false;
            }
            toks = nt;
            cap = nc;
        }
        if (*p == '\0') {
            toks[n++] = (struct bc_tok){.kind = BT_EOF, .text = NULL};
            break;
        }
        if (*p == '\n') { toks[n++] = (struct bc_tok){BT_NL, NULL}; ++p; continue; }
        if (*p == ';') { toks[n++] = (struct bc_tok){BT_SEMI, NULL}; ++p; continue; }
        if (*p == '(') { toks[n++] = (struct bc_tok){BT_LPAREN, NULL}; ++p; continue; }
        if (*p == ')') { toks[n++] = (struct bc_tok){BT_RPAREN, NULL}; ++p; continue; }
        if (*p == '{') { toks[n++] = (struct bc_tok){BT_LBRACE, NULL}; ++p; continue; }
        if (*p == '}') { toks[n++] = (struct bc_tok){BT_RBRACE, NULL}; ++p; continue; }
        if (*p == '[') { toks[n++] = (struct bc_tok){BT_LBRACK, NULL}; ++p; continue; }
        if (*p == ']') { toks[n++] = (struct bc_tok){BT_RBRACK, NULL}; ++p; continue; }
        if (*p == ',') { toks[n++] = (struct bc_tok){BT_COMMA, NULL}; ++p; continue; }
        if (*p == '"') {
            const char *s = ++p;
            while (*p != '\0' && *p != '"') ++p;
            toks[n++] = (struct bc_tok){BT_STR, bc_strdup(s, (size_t)(p - s))};
            if (*p == '"') ++p;
            continue;
        }
        if (isdigit((unsigned char)*p) || (*p >= 'A' && *p <= 'F') || (*p == '.' && (isdigit((unsigned char)p[1]) || (p[1] >= 'A' && p[1] <= 'F')))) {
            const char *s = p;
            bool seen_dot = false;
            while (isdigit((unsigned char)*p) || (*p >= 'A' && *p <= 'F') || (*p == '.' && !seen_dot)) {
                if (*p == '.') seen_dot = true;
                ++p;
            }
            toks[n++] = (struct bc_tok){BT_NUM, bc_strdup(s, (size_t)(p - s))};
            continue;
        }
        if (islower((unsigned char)*p) || *p == '_') {
            const char *s = p;
            while (islower((unsigned char)*p) || isdigit((unsigned char)*p) || *p == '_') ++p;
            size_t len = (size_t)(p - s);
            enum bc_tok_kind k = BT_IDENT;
            if (len == 2 && memcmp(s, "if", 2) == 0) k = BT_IF;
            else if (len == 4 && memcmp(s, "else", 4) == 0) k = BT_ELSE;
            else if (len == 5 && memcmp(s, "while", 5) == 0) k = BT_WHILE;
            else if (len == 3 && memcmp(s, "for", 3) == 0) k = BT_FOR;
            else if (len == 5 && memcmp(s, "break", 5) == 0) k = BT_BREAK;
            else if (len == 8 && memcmp(s, "continue", 8) == 0) k = BT_CONTINUE;
            else if (len == 6 && memcmp(s, "return", 6) == 0) k = BT_RETURN;
            else if (len == 6 && memcmp(s, "define", 6) == 0) k = BT_DEFINE;
            else if (len == 4 && memcmp(s, "auto", 4) == 0) k = BT_AUTO;
            else if (len == 4 && memcmp(s, "quit", 4) == 0) k = BT_QUIT;
            else if (len == 4 && memcmp(s, "sqrt", 4) == 0) k = BT_SQRT;
            else if (len == 6 && memcmp(s, "length", 6) == 0) k = BT_LENGTH;
            else if (len == 5 && memcmp(s, "scale", 5) == 0) k = BT_SCALE;
            else if (len == 5 && memcmp(s, "ibase", 5) == 0) k = BT_IBASE;
            else if (len == 5 && memcmp(s, "obase", 5) == 0) k = BT_OBASE;
            else if (len == 5 && memcmp(s, "print", 5) == 0) k = BT_PRINT;
            toks[n++] = (struct bc_tok){k, k == BT_IDENT ? bc_strdup(s, len) : NULL};
            continue;
        }
        if (p[0] == '+' && p[1] == '+') { toks[n++] = (struct bc_tok){BT_INC, NULL}; p += 2; continue; }
        if (p[0] == '-' && p[1] == '-') { toks[n++] = (struct bc_tok){BT_DEC, NULL}; p += 2; continue; }
        if (p[0] == '+' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_PLUSEQ, NULL}; p += 2; continue; }
        if (p[0] == '-' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_MINUSEQ, NULL}; p += 2; continue; }
        if (p[0] == '*' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_STAREQ, NULL}; p += 2; continue; }
        if (p[0] == '/' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_SLASHEQ, NULL}; p += 2; continue; }
        if (p[0] == '%' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_PCTEQ, NULL}; p += 2; continue; }
        if (p[0] == '^' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_CARETEQ, NULL}; p += 2; continue; }
        if (p[0] == '=' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_EQ, NULL}; p += 2; continue; }
        if (p[0] == '!' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_NE, NULL}; p += 2; continue; }
        if (p[0] == '<' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_LE, NULL}; p += 2; continue; }
        if (p[0] == '>' && p[1] == '=') { toks[n++] = (struct bc_tok){BT_GE, NULL}; p += 2; continue; }
        if (p[0] == '&' && p[1] == '&') { toks[n++] = (struct bc_tok){BT_AND, NULL}; p += 2; continue; }
        if (p[0] == '|' && p[1] == '|') { toks[n++] = (struct bc_tok){BT_OR, NULL}; p += 2; continue; }
        if (*p == '+') { toks[n++] = (struct bc_tok){BT_PLUS, NULL}; ++p; continue; }
        if (*p == '-') { toks[n++] = (struct bc_tok){BT_MINUS, NULL}; ++p; continue; }
        if (*p == '*') { toks[n++] = (struct bc_tok){BT_STAR, NULL}; ++p; continue; }
        if (*p == '/') { toks[n++] = (struct bc_tok){BT_SLASH, NULL}; ++p; continue; }
        if (*p == '%') { toks[n++] = (struct bc_tok){BT_PCT, NULL}; ++p; continue; }
        if (*p == '^') { toks[n++] = (struct bc_tok){BT_CARET, NULL}; ++p; continue; }
        if (*p == '=') { toks[n++] = (struct bc_tok){BT_ASSIGN, NULL}; ++p; continue; }
        if (*p == '<') { toks[n++] = (struct bc_tok){BT_LT, NULL}; ++p; continue; }
        if (*p == '>') { toks[n++] = (struct bc_tok){BT_GT, NULL}; ++p; continue; }
        if (*p == '!') { toks[n++] = (struct bc_tok){BT_NOT, NULL}; ++p; continue; }
        toks[n++] = (struct bc_tok){BT_INVALID, NULL};
        ++p;
    }
    *toks_out = toks;
    *count_out = n;
    return true;
}

static enum bc_tok_kind bp_peek(const struct bc_parser *p)
{
    return p->pos < p->count ? p->toks[p->pos].kind : BT_EOF;
}

static struct bc_tok bp_next(struct bc_parser *p)
{
    if (p->pos < p->count) {
        return p->toks[p->pos++];
    }
    return (struct bc_tok){BT_EOF, NULL};
}

static void bp_skip_nl(struct bc_parser *p)
{
    while (bp_peek(p) == BT_NL) {
        ++p->pos;
    }
}

static struct bc_node *bp_parse_expr(struct bc_parser *p);
static struct bc_node *bp_parse_stmt(struct bc_parser *p);

static struct bc_node *bp_parse_primary(struct bc_parser *p)
{
    enum bc_tok_kind k = bp_peek(p);

    if (k == BT_NUM) {
        struct bc_tok t = bp_next(p);
        struct bc_node *n = bc_new_node(p->env, BN_NUM);
        if (n != NULL) n->text = bc_strdup(t.text, strlen(t.text));
        return n;
    }
    if (k == BT_LPAREN) {
        (void)bp_next(p);
        struct bc_node *e = bp_parse_expr(p);
        if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
        else p->error = true;
        return e;
    }
    if (k == BT_SQRT || k == BT_LENGTH) {
        (void)bp_next(p);
        if (bp_peek(p) != BT_LPAREN) { p->error = true; return NULL; }
        (void)bp_next(p);
        struct bc_node *e = bp_parse_expr(p);
        if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
        else p->error = true;
        struct bc_node *n = bc_new_node(p->env, k == BT_SQRT ? BN_SQRT : BN_LENGTH);
        if (n != NULL) n->a = e;
        return n;
    }
    if (k == BT_SCALE) {
        (void)bp_next(p);
        if (bp_peek(p) == BT_LPAREN) {
            (void)bp_next(p);
            struct bc_node *e = bp_parse_expr(p);
            if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
            else p->error = true;
            struct bc_node *n = bc_new_node(p->env, BN_SCALE_FN);
            if (n != NULL) n->a = e;
            return n;
        }
        return bc_new_node(p->env, BN_SCALE_VAR);
    }
    if (k == BT_IBASE) { (void)bp_next(p); return bc_new_node(p->env, BN_IBASE_VAR); }
    if (k == BT_OBASE) { (void)bp_next(p); return bc_new_node(p->env, BN_OBASE_VAR); }
    if (k == BT_IDENT) {
        struct bc_tok t = bp_next(p);

        if (bp_peek(p) == BT_LPAREN) {
            struct bc_node *n = bc_new_node(p->env, BN_CALL);
            struct bc_node **tail = n != NULL ? &n->a : NULL;

            if (n != NULL) n->text = bc_strdup(t.text, strlen(t.text));
            (void)bp_next(p);
            if (bp_peek(p) != BT_RPAREN) {
                for (;;) {
                    struct bc_node *arg = bp_parse_expr(p);
                    if (tail != NULL && arg != NULL) {
                        *tail = arg;
                        tail = &arg->next;
                    }
                    if (bp_peek(p) == BT_COMMA) (void)bp_next(p);
                    else break;
                }
            }
            if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
            else p->error = true;
            return n;
        }
        if (bp_peek(p) == BT_LBRACK) {
            (void)bp_next(p);
            if (bp_peek(p) == BT_RBRACK) {
                struct bc_node *n = bc_new_node(p->env, BN_ARR_REF);
                (void)bp_next(p);
                if (n != NULL && t.text != NULL) n->text = bc_strdup(t.text, strlen(t.text));
                if (n == NULL || n->text == NULL) p->error = true;
                return n;
            }
            struct bc_node *n = bc_new_node(p->env, BN_ARR);

            if (n != NULL && t.text != NULL) n->text = bc_strdup(t.text, strlen(t.text));
            if (n == NULL || n->text == NULL) p->error = true;
            if (n != NULL) n->a = bp_parse_expr(p);
            if (bp_peek(p) == BT_RBRACK) (void)bp_next(p);
            else p->error = true;
            return n;
        }
        {
            struct bc_node *n = bc_new_node(p->env, BN_VAR);
            if (n != NULL && t.text != NULL) n->text = bc_strdup(t.text, strlen(t.text));
            if (n == NULL || n->text == NULL) p->error = true;
            return n;
        }
    }
    p->error = true;
    return NULL;
}

static struct bc_node *bp_parse_unary(struct bc_parser *p)
{
    enum bc_tok_kind k = bp_peek(p);

    if (k == BT_MINUS || k == BT_NOT || k == BT_PLUS) {
        (void)bp_next(p);
        struct bc_node *sub = bp_parse_unary(p);
        if (k == BT_PLUS) return sub;
        struct bc_node *n = bc_new_node(p->env, BN_UNARY);
        if (n != NULL) { n->op = (int)k; n->a = sub; }
        return n;
    }
    if (k == BT_INC || k == BT_DEC) {
        (void)bp_next(p);
        struct bc_node *sub = bp_parse_primary(p);
        struct bc_node *n = bc_new_node(p->env, BN_INCDEC);
        if (n != NULL) { n->op = (k == BT_INC ? 1 : -1); n->a = sub; } /* pre: op in {1,-1} */
        return n;
    }
    {
        struct bc_node *lhs = bp_parse_primary(p);
        if (bp_peek(p) == BT_INC || bp_peek(p) == BT_DEC) {
            enum bc_tok_kind pk = bp_next(p).kind;
            struct bc_node *n = bc_new_node(p->env, BN_INCDEC);
            if (n != NULL) { n->op = (pk == BT_INC ? 2 : -2); n->a = lhs; } /* post: op in {2,-2} */
            return n;
        }
        return lhs;
    }
}

static struct bc_node *bp_parse_pow(struct bc_parser *p)
{
    struct bc_node *lhs = bp_parse_unary(p);

    if (bp_peek(p) == BT_CARET) {
        (void)bp_next(p);
        struct bc_node *rhs = bp_parse_pow(p); /* right-associative */
        struct bc_node *n = bc_new_node(p->env, BN_BINARY);
        if (n != NULL) { n->op = BT_CARET; n->a = lhs; n->b = rhs; }
        return n;
    }
    return lhs;
}

static struct bc_node *bp_parse_mul(struct bc_parser *p)
{
    struct bc_node *lhs = bp_parse_pow(p);

    while (bp_peek(p) == BT_STAR || bp_peek(p) == BT_SLASH || bp_peek(p) == BT_PCT) {
        enum bc_tok_kind op = bp_next(p).kind;
        struct bc_node *rhs = bp_parse_pow(p);
        struct bc_node *n = bc_new_node(p->env, BN_BINARY);
        if (n != NULL) { n->op = (int)op; n->a = lhs; n->b = rhs; }
        lhs = n;
    }
    return lhs;
}

static struct bc_node *bp_parse_add(struct bc_parser *p)
{
    struct bc_node *lhs = bp_parse_mul(p);

    while (bp_peek(p) == BT_PLUS || bp_peek(p) == BT_MINUS) {
        enum bc_tok_kind op = bp_next(p).kind;
        struct bc_node *rhs = bp_parse_mul(p);
        struct bc_node *n = bc_new_node(p->env, BN_BINARY);
        if (n != NULL) { n->op = (int)op; n->a = lhs; n->b = rhs; }
        lhs = n;
    }
    return lhs;
}

static bool bp_is_assign_op(enum bc_tok_kind k)
{
    return k == BT_ASSIGN || k == BT_PLUSEQ || k == BT_MINUSEQ || k == BT_STAREQ
        || k == BT_SLASHEQ || k == BT_PCTEQ || k == BT_CARETEQ;
}

static struct bc_node *bp_parse_assign(struct bc_parser *p)
{
    struct bc_node *lhs = bp_parse_add(p);

    if (bp_is_assign_op(bp_peek(p))) {
        enum bc_tok_kind op = bp_next(p).kind;
        struct bc_node *rhs = bp_parse_assign(p);
        struct bc_node *n = bc_new_node(p->env, BN_ASSIGN);
        if (n != NULL) { n->op = (int)op; n->a = lhs; n->b = rhs; }
        return n;
    }
    return lhs;
}

static struct bc_node *bp_parse_rel(struct bc_parser *p)
{
    struct bc_node *lhs = bp_parse_assign(p);

    while (
        bp_peek(p) == BT_EQ || bp_peek(p) == BT_NE || bp_peek(p) == BT_LT
        || bp_peek(p) == BT_LE || bp_peek(p) == BT_GT || bp_peek(p) == BT_GE
    ) {
        enum bc_tok_kind op = bp_next(p).kind;
        struct bc_node *rhs = bp_parse_assign(p);
        struct bc_node *n = bc_new_node(p->env, BN_BINARY);
        if (n != NULL) { n->op = (int)op; n->a = lhs; n->b = rhs; }
        lhs = n;
    }
    return lhs;
}

static struct bc_node *bp_parse_and(struct bc_parser *p)
{
    struct bc_node *lhs = bp_parse_rel(p);

    while (bp_peek(p) == BT_AND) {
        (void)bp_next(p);
        struct bc_node *rhs = bp_parse_rel(p);
        struct bc_node *n = bc_new_node(p->env, BN_BINARY);
        if (n != NULL) { n->op = BT_AND; n->a = lhs; n->b = rhs; }
        lhs = n;
    }
    return lhs;
}

static struct bc_node *bp_parse_expr(struct bc_parser *p)
{
    struct bc_node *lhs = bp_parse_and(p);

    while (bp_peek(p) == BT_OR) {
        (void)bp_next(p);
        struct bc_node *rhs = bp_parse_and(p);
        struct bc_node *n = bc_new_node(p->env, BN_BINARY);
        if (n != NULL) { n->op = BT_OR; n->a = lhs; n->b = rhs; }
        lhs = n;
    }
    return lhs;
}

static struct bc_node *bp_parse_block(struct bc_parser *p)
{
    struct bc_node *blk = bc_new_node(p->env, BN_BLOCK);
    struct bc_node **tail = blk != NULL ? &blk->a : NULL;

    (void)bp_next(p); /* '{' */
    while (bp_peek(p) != BT_RBRACE && bp_peek(p) != BT_EOF && !p->error) {
        if (bp_peek(p) == BT_NL || bp_peek(p) == BT_SEMI) {
            (void)bp_next(p);
            continue;
        }
        struct bc_node *st = bp_parse_stmt(p);
        if (tail != NULL && st != NULL) {
            *tail = st;
            tail = &st->next;
        }
    }
    if (bp_peek(p) == BT_RBRACE) (void)bp_next(p);
    else p->error = true;
    return blk;
}

static struct bc_func *bc_find_func(struct bc_env *env, const char *name)
{
    for (size_t i = 0; i < env->func_count; ++i) {
        if (strcmp(env->funcs[i].name, name) == 0) {
            return &env->funcs[i];
        }
    }
    return NULL;
}

static struct bc_node *bp_parse_define(struct bc_parser *p)
{
    (void)bp_next(p); /* 'define' */
    if (bp_peek(p) != BT_IDENT) { p->error = true; return NULL; }
    struct bc_tok fname = bp_next(p);
    char **params = NULL;
    bool *param_is_arr = NULL;
    size_t pcount = 0;
    char **autos = NULL;
    bool *auto_is_arr = NULL;
    size_t acount = 0;

    if (fname.text == NULL || bp_peek(p) != BT_LPAREN) { p->error = true; return NULL; }
    (void)bp_next(p);
    if (bp_peek(p) != BT_RPAREN) {
        for (;;) {
            if (bp_peek(p) != BT_IDENT) { p->error = true; break; }
            struct bc_tok pt = bp_next(p);
            bool is_arr = false;
            if (bp_peek(p) == BT_LBRACK) {
                (void)bp_next(p);
                if (bp_peek(p) == BT_RBRACK) (void)bp_next(p);
                else p->error = true;
                is_arr = true;
            }
            char **np = (char **)realloc(params, (pcount + 1U) * sizeof(*np));
            bool *na_f = (bool *)realloc(param_is_arr, (pcount + 1U) * sizeof(*na_f));
            char *pdup = pt.text != NULL ? bc_strdup(pt.text, strlen(pt.text)) : NULL;
            if (np == NULL || na_f == NULL || pdup == NULL) {
                if (np != NULL) params = np;
                if (na_f != NULL) param_is_arr = na_f;
                free(pdup);
                p->error = true;
                break;
            }
            params = np;
            param_is_arr = na_f;
            params[pcount] = pdup;
            param_is_arr[pcount] = is_arr;
            ++pcount;
            if (bp_peek(p) == BT_COMMA) (void)bp_next(p);
            else break;
        }
    }
    if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
    else p->error = true;
    bp_skip_nl(p);
    if (bp_peek(p) != BT_LBRACE) {
        for (size_t i = 0; i < pcount; ++i) free(params[i]);
        free(params);
        free(param_is_arr);
        p->error = true;
        return NULL;
    }
    (void)bp_next(p);
    while (bp_peek(p) == BT_NL || bp_peek(p) == BT_SEMI) (void)bp_next(p);
    while (bp_peek(p) == BT_AUTO) {
        (void)bp_next(p);
        for (;;) {
            if (bp_peek(p) != BT_IDENT) break;
            struct bc_tok at = bp_next(p);
            bool is_arr = false;
            if (bp_peek(p) == BT_LBRACK) {
                (void)bp_next(p);
                if (bp_peek(p) == BT_RBRACK) (void)bp_next(p);
                else p->error = true;
                is_arr = true;
            }
            char **na = (char **)realloc(autos, (acount + 1U) * sizeof(*na));
            bool *na_f = (bool *)realloc(auto_is_arr, (acount + 1U) * sizeof(*na_f));
            char *adup = at.text != NULL ? bc_strdup(at.text, strlen(at.text)) : NULL;
            if (na == NULL || na_f == NULL || adup == NULL) {
                if (na != NULL) autos = na;
                if (na_f != NULL) auto_is_arr = na_f;
                free(adup);
                p->error = true;
                break;
            }
            autos = na;
            auto_is_arr = na_f;
            autos[acount] = adup;
            auto_is_arr[acount] = is_arr;
            ++acount;
            if (bp_peek(p) == BT_COMMA) (void)bp_next(p);
            else break;
        }
        while (bp_peek(p) == BT_NL || bp_peek(p) == BT_SEMI) (void)bp_next(p);
    }
    struct bc_node *body = bc_new_node(p->env, BN_BLOCK);
    struct bc_node **tail = body != NULL ? &body->a : NULL;
    while (bp_peek(p) != BT_RBRACE && bp_peek(p) != BT_EOF && !p->error) {
        if (bp_peek(p) == BT_NL || bp_peek(p) == BT_SEMI) {
            (void)bp_next(p);
            continue;
        }
        struct bc_node *st = bp_parse_stmt(p);
        if (tail != NULL && st != NULL) {
            *tail = st;
            tail = &st->next;
        }
    }
    if (bp_peek(p) == BT_RBRACE) (void)bp_next(p);
    else p->error = true;

    struct bc_func *slot = bc_find_func(p->env, fname.text);
    if (slot != NULL) {
        for (size_t i = 0; i < slot->param_count; ++i) free(slot->params[i]);
        free(slot->params);
        free(slot->param_is_arr);
        for (size_t i = 0; i < slot->auto_count; ++i) free(slot->autos[i]);
        free(slot->autos);
        free(slot->auto_is_arr);
    } else {
        if (p->env->func_count == p->env->func_cap) {
            size_t nc = p->env->func_cap == 0 ? 8U : p->env->func_cap * 2U;
            struct bc_func *nf = (struct bc_func *)realloc(p->env->funcs, nc * sizeof(*nf));
            if (nf == NULL) {
                for (size_t i = 0; i < pcount; ++i) free(params[i]);
                free(params); free(param_is_arr);
                for (size_t i = 0; i < acount; ++i) free(autos[i]);
                free(autos); free(auto_is_arr);
                p->error = true;
                return NULL;
            }
            p->env->funcs = nf;
            p->env->func_cap = nc;
        }
        char *fdup = bc_strdup(fname.text, strlen(fname.text));
        if (fdup == NULL) {
            for (size_t i = 0; i < pcount; ++i) free(params[i]);
            free(params); free(param_is_arr);
            for (size_t i = 0; i < acount; ++i) free(autos[i]);
            free(autos); free(auto_is_arr);
            p->error = true;
            return NULL;
        }
        slot = &p->env->funcs[p->env->func_count++];
        slot->name = fdup;
    }
    slot->params = params;
    slot->param_is_arr = param_is_arr;
    slot->param_count = pcount;
    slot->autos = autos;
    slot->auto_is_arr = auto_is_arr;
    slot->auto_count = acount;
    slot->body = body;
    return bc_new_node(p->env, BN_DEF);
}

static struct bc_node *bp_parse_stmt(struct bc_parser *p)
{
    enum bc_tok_kind k = bp_peek(p);

    if (k == BT_LBRACE) return bp_parse_block(p);
    if (k == BT_DEFINE) return bp_parse_define(p);
    if (k == BT_QUIT) { (void)bp_next(p); return bc_new_node(p->env, BN_QUIT); }
    if (k == BT_BREAK) { (void)bp_next(p); return bc_new_node(p->env, BN_BREAK); }
    if (k == BT_CONTINUE) { (void)bp_next(p); return bc_new_node(p->env, BN_CONTINUE); }
    if (k == BT_STR) {
        struct bc_tok t = bp_next(p);
        struct bc_node *n = bc_new_node(p->env, BN_STR);
        if (n != NULL) n->text = bc_strdup(t.text, strlen(t.text));
        return n;
    }
    if (k == BT_PRINT) {
        struct bc_node *n = bc_new_node(p->env, BN_PRINT_STMT);
        struct bc_node **tail = n != NULL ? &n->a : NULL;
        (void)bp_next(p);
        for (;;) {
            struct bc_node *item;
            if (bp_peek(p) == BT_STR) {
                struct bc_tok t = bp_next(p);
                item = bc_new_node(p->env, BN_STR);
                if (item != NULL) item->text = bc_strdup(t.text, strlen(t.text));
            } else {
                item = bp_parse_expr(p);
            }
            if (tail != NULL && item != NULL) {
                *tail = item;
                tail = &item->next;
            }
            if (bp_peek(p) == BT_COMMA) (void)bp_next(p);
            else break;
        }
        return n;
    }
    if (k == BT_RETURN) {
        struct bc_node *n = bc_new_node(p->env, BN_RETURN);
        (void)bp_next(p);
        if (bp_peek(p) == BT_LPAREN) {
            (void)bp_next(p);
            if (bp_peek(p) != BT_RPAREN && n != NULL) {
                n->a = bp_parse_expr(p);
            }
            if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
            else p->error = true;
        } else if (
            bp_peek(p) != BT_NL && bp_peek(p) != BT_SEMI
            && bp_peek(p) != BT_RBRACE && bp_peek(p) != BT_EOF
        ) {
            if (n != NULL) n->a = bp_parse_expr(p);
        }
        return n;
    }
    if (k == BT_IF) {
        struct bc_node *n = bc_new_node(p->env, BN_IF);
        (void)bp_next(p);
        if (bp_peek(p) == BT_LPAREN) (void)bp_next(p);
        else p->error = true;
        if (n != NULL) n->a = bp_parse_expr(p);
        if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
        else p->error = true;
        bp_skip_nl(p);
        if (n != NULL) n->b = bp_parse_stmt(p);
        size_t save = p->pos;
        while (bp_peek(p) == BT_SEMI || bp_peek(p) == BT_NL) ++p->pos;
        if (bp_peek(p) == BT_ELSE) {
            (void)bp_next(p);
            bp_skip_nl(p);
            if (n != NULL) n->c = bp_parse_stmt(p);
        } else {
            p->pos = save;
        }
        return n;
    }
    if (k == BT_WHILE) {
        struct bc_node *n = bc_new_node(p->env, BN_WHILE);
        (void)bp_next(p);
        if (bp_peek(p) == BT_LPAREN) (void)bp_next(p);
        else p->error = true;
        if (n != NULL) n->a = bp_parse_expr(p);
        if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
        else p->error = true;
        bp_skip_nl(p);
        if (n != NULL) n->b = bp_parse_stmt(p);
        return n;
    }
    if (k == BT_FOR) {
        struct bc_node *n = bc_new_node(p->env, BN_FOR);
        (void)bp_next(p);
        if (bp_peek(p) == BT_LPAREN) (void)bp_next(p);
        else p->error = true;
        if (bp_peek(p) != BT_SEMI && n != NULL) n->a = bp_parse_expr(p);
        if (bp_peek(p) == BT_SEMI) (void)bp_next(p);
        if (bp_peek(p) != BT_SEMI && n != NULL) n->b = bp_parse_expr(p);
        if (bp_peek(p) == BT_SEMI) (void)bp_next(p);
        if (bp_peek(p) != BT_RPAREN && n != NULL) n->c = bp_parse_expr(p);
        if (bp_peek(p) == BT_RPAREN) (void)bp_next(p);
        else p->error = true;
        bp_skip_nl(p);
        if (n != NULL) n->d = bp_parse_stmt(p);
        return n;
    }
    {
        struct bc_node *e = bp_parse_expr(p);
        struct bc_node *st = bc_new_node(p->env, BN_EXPR_STMT);
        if (st != NULL) st->a = e;
        return st;
    }
}

static struct bc_num *bc_get_var_slot(struct bc_env *env, const char *name)
{
    if (name == NULL) return NULL;
    for (size_t i = 0; i < env->var_count; ++i) {
        if (strcmp(env->vars[i].name, name) == 0) {
            return &env->vars[i].val;
        }
    }
    if (env->var_count == env->var_cap) {
        size_t nc = env->var_cap == 0 ? 16U : env->var_cap * 2U;
        struct bc_var *nv = (struct bc_var *)realloc(env->vars, nc * sizeof(*nv));
        if (nv == NULL) return NULL;
        env->vars = nv;
        env->var_cap = nc;
    }
    char *ndup = bc_strdup(name, strlen(name));
    if (ndup == NULL) return NULL;
    env->vars[env->var_count].name = ndup;
    env->vars[env->var_count].val = bc_num_zero(0);
    return &env->vars[env->var_count++].val;
}

static struct bc_array *bc_get_array_obj(struct bc_env *env, const char *name)
{
    if (name == NULL) return NULL;
    for (size_t i = 0; i < env->arr_count; ++i) {
        if (strcmp(env->arrays[i].name, name) == 0) {
            return &env->arrays[i];
        }
    }
    if (env->arr_count == env->arr_cap) {
        size_t nc = env->arr_cap == 0 ? 8U : env->arr_cap * 2U;
        struct bc_array *na = (struct bc_array *)realloc(env->arrays, nc * sizeof(*na));
        if (na == NULL) return NULL;
        env->arrays = na;
        env->arr_cap = nc;
    }
    char *ndup = bc_strdup(name, strlen(name));
    if (ndup == NULL) return NULL;
    struct bc_array *arr = &env->arrays[env->arr_count++];
    *arr = (struct bc_array){.name = ndup};
    return arr;
}

static void bc_arr_clear_elems(struct bc_array *arr)
{
    for (size_t i = 0; i < arr->count; ++i) {
        bc_num_free(&arr->elems[i].val);
    }
    free(arr->elems);
    arr->elems = NULL;
    arr->count = 0;
    arr->cap = 0;
}

static void bc_arr_copy_elems(const struct bc_array *src, struct bc_array *dst)
{
    dst->elems = NULL;
    dst->count = 0;
    dst->cap = 0;
    if (src == NULL || src->count == 0) return;
    dst->elems = (struct bc_arr_elem *)calloc(src->count, sizeof(*dst->elems));
    if (dst->elems == NULL) return;
    dst->cap = src->count;
    for (size_t i = 0; i < src->count; ++i) {
        dst->elems[i].idx = src->elems[i].idx;
        dst->elems[i].val = bc_num_clone(&src->elems[i].val);
    }
    dst->count = src->count;
}

static struct bc_num *bc_get_arr_slot(struct bc_env *env, const char *name, int64_t idx)
{
    struct bc_array *arr = bc_get_array_obj(env, name);
    if (arr == NULL) return NULL;
    for (size_t i = 0; i < arr->count; ++i) {
        if (arr->elems[i].idx == idx) {
            return &arr->elems[i].val;
        }
    }
    if (arr->count == arr->cap) {
        size_t nc = arr->cap == 0 ? 16U : arr->cap * 2U;
        struct bc_arr_elem *ne = (struct bc_arr_elem *)realloc(arr->elems, nc * sizeof(*ne));
        if (ne == NULL) return NULL;
        arr->elems = ne;
        arr->cap = nc;
    }
    arr->elems[arr->count].idx = idx;
    arr->elems[arr->count].val = bc_num_zero(0);
    return &arr->elems[arr->count++].val;
}

enum bc_flow {
    BF_NORMAL = 0,
    BF_BREAK = 1,
    BF_CONTINUE = 2,
    BF_RETURN = 3,
};

static struct bc_num bc_eval_expr(struct bc_env *env, const struct bc_node *n);
static enum bc_flow bc_exec_stmt(struct bc_env *env, const struct bc_node *n, struct bc_num *ret_out);

static struct bc_num bc_read_lval(struct bc_env *env, const struct bc_node *lv)
{
    if (lv == NULL) return bc_num_zero(0);
    if (lv->kind == BN_SCALE_VAR) return bc_num_from_i64(env->scale);
    if (lv->kind == BN_IBASE_VAR) return bc_num_from_i64(env->ibase);
    if (lv->kind == BN_OBASE_VAR) return bc_num_from_i64(env->obase);
    if (lv->kind == BN_VAR) {
        struct bc_num *slot = bc_get_var_slot(env, lv->text);
        return slot != NULL ? bc_num_clone(slot) : bc_num_zero(0);
    }
    if (lv->kind == BN_ARR) {
        struct bc_num idx_n = bc_eval_expr(env, lv->a);
        int64_t idx = bc_num_to_i64(&idx_n);
        struct bc_num *slot = bc_get_arr_slot(env, lv->text, idx);

        bc_num_free(&idx_n);
        return slot != NULL ? bc_num_clone(slot) : bc_num_zero(0);
    }
    return bc_num_zero(0);
}

static void bc_write_lval(struct bc_env *env, const struct bc_node *lv, const struct bc_num *v)
{
    if (lv == NULL) return;
    if (lv->kind == BN_SCALE_VAR) {
        int64_t s = bc_num_to_i64(v);
        if (s >= 0 && s <= 1000) env->scale = (int)s;
        return;
    }
    if (lv->kind == BN_IBASE_VAR) {
        int64_t b = bc_num_to_i64(v);
        if (b >= 2 && b <= 16) env->ibase = (int)b;
        return;
    }
    if (lv->kind == BN_OBASE_VAR) {
        int64_t b = bc_num_to_i64(v);
        if (b >= 2 && b <= 1000) env->obase = (int)b;
        return;
    }
    if (lv->kind == BN_VAR) {
        struct bc_num *slot = bc_get_var_slot(env, lv->text);
        if (slot != NULL) {
            bc_num_free(slot);
            *slot = bc_num_clone(v);
        }
        return;
    }
    if (lv->kind == BN_ARR) {
        struct bc_num idx_n = bc_eval_expr(env, lv->a);
        int64_t idx = bc_num_to_i64(&idx_n);
        struct bc_num *slot = bc_get_arr_slot(env, lv->text, idx);

        bc_num_free(&idx_n);
        if (slot != NULL) {
            bc_num_free(slot);
            *slot = bc_num_clone(v);
        }
    }
}

static __attribute__((noinline)) struct bc_num bc_eval_math_call(
    struct bc_env *env,
    char c,
    const struct bc_node *args
)
{
    if (c == 'j' && args != NULL && args->next != NULL) {
        struct bc_num ord_n = bc_eval_expr(env, args);
        struct bc_num arg = bc_eval_expr(env, args->next);
        struct bc_num res = bc_math_bessel(bc_num_to_i64(&ord_n), &arg, env->scale);

        bc_num_free(&ord_n);
        bc_num_free(&arg);
        return res;
    }
    if (args != NULL) {
        struct bc_num arg = bc_eval_expr(env, args);
        struct bc_num res;

        if (c == 'e') res = bc_math_exp(&arg, env->scale);
        else if (c == 'a') res = bc_math_atan(&arg, env->scale);
        else if (c == 'l') res = bc_math_ln(&arg, env->scale, &env->runtime_err);
        else res = bc_math_sin_cos(&arg, env->scale, c == 'c');
        bc_num_free(&arg);
        return res;
    }
    return bc_num_zero(0);
}

static __attribute__((noinline)) struct bc_num bc_eval_call(struct bc_env *env, const struct bc_node *n)
{
    if (env->math_lib && n->text != NULL && n->text[1] == '\0') {
        char c = n->text[0];

        if (c == 's' || c == 'c' || c == 'e' || c == 'l' || c == 'a' || c == 'j') {
            return bc_eval_math_call(env, c, n->a);
        }
    }
    struct bc_func *fn = bc_find_func(env, n->text);

    if (fn == NULL || env->call_depth >= 128) {
        env->runtime_err = true;
        return bc_num_zero(0);
    }
    size_t total_saved = fn->param_count + fn->auto_count;
    struct bc_num *arg_vals = fn->param_count > 0
        ? (struct bc_num *)calloc(fn->param_count, sizeof(*arg_vals)) : NULL;
    struct bc_array *arg_arrs = fn->param_count > 0
        ? (struct bc_array *)calloc(fn->param_count, sizeof(*arg_arrs)) : NULL;
    struct bc_num *saved_vals = total_saved > 0
        ? (struct bc_num *)calloc(total_saved, sizeof(*saved_vals)) : NULL;
    struct bc_array *saved_arrs = total_saved > 0
        ? (struct bc_array *)calloc(total_saved, sizeof(*saved_arrs)) : NULL;
    if (
        (fn->param_count > 0 && (arg_vals == NULL || arg_arrs == NULL))
        || (total_saved > 0 && (saved_vals == NULL || saved_arrs == NULL))
    ) {
        free(arg_vals); free(arg_arrs); free(saved_vals); free(saved_arrs);
        env->runtime_err = true;
        return bc_num_zero(0);
    }
    const struct bc_node *ap = n->a;

    for (size_t i = 0; i < fn->param_count; ++i) {
        if (fn->param_is_arr != NULL && fn->param_is_arr[i]) {
            if (ap != NULL && ap->kind == BN_ARR_REF && ap->text != NULL) {
                struct bc_array *src = bc_get_array_obj(env, ap->text);
                bc_arr_copy_elems(src, &arg_arrs[i]);
            }
            if (ap != NULL) ap = ap->next;
        } else {
            if (ap != NULL) {
                arg_vals[i] = bc_eval_expr(env, ap);
                ap = ap->next;
            } else {
                arg_vals[i] = bc_num_zero(0);
            }
        }
    }
    for (size_t i = 0; i < fn->param_count; ++i) {
        if (fn->param_is_arr != NULL && fn->param_is_arr[i]) {
            struct bc_array *slot = bc_get_array_obj(env, fn->params[i]);
            if (slot != NULL) {
                saved_arrs[i].elems = slot->elems;
                saved_arrs[i].count = slot->count;
                saved_arrs[i].cap = slot->cap;
                slot->elems = arg_arrs[i].elems;
                slot->count = arg_arrs[i].count;
                slot->cap = arg_arrs[i].cap;
            } else {
                bc_arr_clear_elems(&arg_arrs[i]);
            }
        } else {
            struct bc_num *slot = bc_get_var_slot(env, fn->params[i]);
            saved_vals[i] = slot != NULL ? bc_num_clone(slot) : bc_num_zero(0);
            if (slot != NULL) { bc_num_free(slot); *slot = arg_vals[i]; }
            else bc_num_free(&arg_vals[i]);
        }
    }
    free(arg_vals);
    free(arg_arrs);
    for (size_t i = 0; i < fn->auto_count; ++i) {
        if (fn->auto_is_arr != NULL && fn->auto_is_arr[i]) {
            struct bc_array *slot = bc_get_array_obj(env, fn->autos[i]);
            if (slot != NULL) {
                saved_arrs[fn->param_count + i].elems = slot->elems;
                saved_arrs[fn->param_count + i].count = slot->count;
                saved_arrs[fn->param_count + i].cap = slot->cap;
                slot->elems = NULL;
                slot->count = 0;
                slot->cap = 0;
            }
        } else {
            struct bc_num *slot = bc_get_var_slot(env, fn->autos[i]);
            saved_vals[fn->param_count + i] = slot != NULL ? bc_num_clone(slot) : bc_num_zero(0);
            if (slot != NULL) { bc_num_free(slot); *slot = bc_num_zero(0); }
        }
    }
    ++env->call_depth;
    struct bc_num ret = bc_num_zero(0);
    (void)bc_exec_stmt(env, fn->body, &ret);
    --env->call_depth;

    for (size_t i = fn->auto_count; i > 0; --i) {
        size_t idx = i - 1U;
        if (fn->auto_is_arr != NULL && fn->auto_is_arr[idx]) {
            struct bc_array *slot = bc_get_array_obj(env, fn->autos[idx]);
            if (slot != NULL) {
                bc_arr_clear_elems(slot);
                slot->elems = saved_arrs[fn->param_count + idx].elems;
                slot->count = saved_arrs[fn->param_count + idx].count;
                slot->cap = saved_arrs[fn->param_count + idx].cap;
            } else {
                bc_arr_clear_elems(&saved_arrs[fn->param_count + idx]);
            }
        } else {
            struct bc_num *slot = bc_get_var_slot(env, fn->autos[idx]);
            if (slot != NULL) { bc_num_free(slot); *slot = saved_vals[fn->param_count + idx]; }
            else bc_num_free(&saved_vals[fn->param_count + idx]);
        }
    }
    for (size_t i = fn->param_count; i > 0; --i) {
        size_t idx = i - 1U;
        if (fn->param_is_arr != NULL && fn->param_is_arr[idx]) {
            struct bc_array *slot = bc_get_array_obj(env, fn->params[idx]);
            if (slot != NULL) {
                bc_arr_clear_elems(slot);
                slot->elems = saved_arrs[idx].elems;
                slot->count = saved_arrs[idx].count;
                slot->cap = saved_arrs[idx].cap;
            } else {
                bc_arr_clear_elems(&saved_arrs[idx]);
            }
        } else {
            struct bc_num *slot = bc_get_var_slot(env, fn->params[idx]);
            if (slot != NULL) { bc_num_free(slot); *slot = saved_vals[idx]; }
            else bc_num_free(&saved_vals[idx]);
        }
    }
    free(saved_vals);
    free(saved_arrs);
    return ret;
}

static struct bc_num bc_eval_expr(struct bc_env *env, const struct bc_node *n)
{
    struct bc_num a, b, r;

    if (n == NULL) return bc_num_zero(0);
    switch (n->kind) {
    case BN_NUM:
        return bc_num_parse_base(n->text, env->ibase);
    case BN_VAR:
    case BN_ARR:
    case BN_SCALE_VAR:
    case BN_IBASE_VAR:
    case BN_OBASE_VAR:
        return bc_read_lval(env, n);
    case BN_SQRT:
        a = bc_eval_expr(env, n->a);
        r = bc_num_sqrt(&a, env->scale, &env->runtime_err);
        bc_num_free(&a);
        return r;
    case BN_SCALE_FN: {
        int s;
        a = bc_eval_expr(env, n->a);
        s = a.scale;
        bc_num_free(&a);
        return bc_num_from_i64(s);
    }
    case BN_LENGTH: {
        size_t sig;
        a = bc_eval_expr(env, n->a);
        sig = a.len;
        if (bc_num_is_zero(&a)) {
            sig = a.scale > 0 ? (size_t)a.scale : 1U;
        } else if (a.len == (size_t)a.scale + 1U && a.d[a.len - 1U] == 0 && a.scale > 0) {
            sig = (size_t)a.scale;
        }
        bc_num_free(&a);
        return bc_num_from_i64((int64_t)sig);
    }
    case BN_CALL:
        return bc_eval_call(env, n);
    case BN_UNARY: {
        a = bc_eval_expr(env, n->a);
        if (n->op == BT_MINUS) {
            if (!bc_num_is_zero(&a)) a.sign = -a.sign;
            return a;
        }
        bool z = bc_num_is_zero(&a);
        bc_num_free(&a);
        return bc_num_from_i64(z ? 1 : 0);
    }
    case BN_INCDEC:
        a = bc_read_lval(env, n->a);
        b = bc_num_from_i64(1);
        r = (n->op > 0) ? bc_num_add(&a, &b) : bc_num_sub(&a, &b);
        bc_num_free(&b);
        bc_write_lval(env, n->a, &r);
        if (n->op == 2 || n->op == -2) {
            bc_num_free(&r);
            return a;
        }
        bc_num_free(&a);
        return r;
    case BN_ASSIGN:
        b = bc_eval_expr(env, n->b);
        if (n->op == BT_ASSIGN) {
            r = b;
        } else {
            a = bc_read_lval(env, n->a);
            if (n->op == BT_PLUSEQ) r = bc_num_add(&a, &b);
            else if (n->op == BT_MINUSEQ) r = bc_num_sub(&a, &b);
            else if (n->op == BT_STAREQ) r = bc_num_mul(&a, &b, env->scale);
            else if (n->op == BT_SLASHEQ) r = bc_num_div(&a, &b, env->scale, &env->runtime_err);
            else if (n->op == BT_PCTEQ) r = bc_num_mod(&a, &b, env->scale, &env->runtime_err);
            else r = bc_num_pow(&a, &b, env->scale, &env->runtime_err);
            bc_num_free(&a);
            bc_num_free(&b);
        }
        bc_write_lval(env, n->a, &r);
        return r;
    case BN_BINARY:
        if (n->op == BT_AND || n->op == BT_OR) {
            a = bc_eval_expr(env, n->a);
            bool at = !bc_num_is_zero(&a);
            bc_num_free(&a);
            if (n->op == BT_AND && !at) return bc_num_from_i64(0);
            if (n->op == BT_OR && at) return bc_num_from_i64(1);
            b = bc_eval_expr(env, n->b);
            bool bt = !bc_num_is_zero(&b);
            bc_num_free(&b);
            return bc_num_from_i64(bt ? 1 : 0);
        }
        a = bc_eval_expr(env, n->a);
        b = bc_eval_expr(env, n->b);
        switch (n->op) {
        case BT_PLUS: r = bc_num_add(&a, &b); break;
        case BT_MINUS: r = bc_num_sub(&a, &b); break;
        case BT_STAR: r = bc_num_mul(&a, &b, env->scale); break;
        case BT_SLASH: r = bc_num_div(&a, &b, env->scale, &env->runtime_err); break;
        case BT_PCT: r = bc_num_mod(&a, &b, env->scale, &env->runtime_err); break;
        case BT_CARET: r = bc_num_pow(&a, &b, env->scale, &env->runtime_err); break;
        case BT_EQ: r = bc_num_from_i64(bc_num_cmp(&a, &b) == 0 ? 1 : 0); break;
        case BT_NE: r = bc_num_from_i64(bc_num_cmp(&a, &b) != 0 ? 1 : 0); break;
        case BT_LT: r = bc_num_from_i64(bc_num_cmp(&a, &b) < 0 ? 1 : 0); break;
        case BT_LE: r = bc_num_from_i64(bc_num_cmp(&a, &b) <= 0 ? 1 : 0); break;
        case BT_GT: r = bc_num_from_i64(bc_num_cmp(&a, &b) > 0 ? 1 : 0); break;
        case BT_GE: r = bc_num_from_i64(bc_num_cmp(&a, &b) >= 0 ? 1 : 0); break;
        default: r = bc_num_zero(0); break;
        }
        bc_num_free(&a);
        bc_num_free(&b);
        return r;
    default:
        return bc_num_zero(0);
    }
}

static enum bc_flow bc_exec_stmt(struct bc_env *env, const struct bc_node *n, struct bc_num *ret_out)
{
    struct bc_num v;

    if (n == NULL || env->quit) return BF_NORMAL;
    switch (n->kind) {
    case BN_DEF:
        return BF_NORMAL;
    case BN_QUIT:
        env->quit = true;
        return BF_NORMAL;
    case BN_BREAK:
        return BF_BREAK;
    case BN_CONTINUE:
        return BF_CONTINUE;
    case BN_RETURN:
        if (ret_out != NULL) {
            bc_num_free(ret_out);
            *ret_out = n->a != NULL ? bc_eval_expr(env, n->a) : bc_num_zero(0);
        }
        return BF_RETURN;
    case BN_STR:
        (void)fputs(n->text, stdout);
        return BF_NORMAL;
    case BN_PRINT_STMT:
        for (const struct bc_node *it = n->a; it != NULL; it = it->next) {
            if (it->kind == BN_STR) {
                for (const char *s = it->text; *s != '\0'; ++s) {
                    if (*s == '\\' && s[1] != '\0') {
                        ++s;
                        if (*s == 'n') (void)putchar('\n');
                        else if (*s == 't') (void)putchar('\t');
                        else (void)putchar(*s);
                    } else {
                        (void)putchar(*s);
                    }
                }
            } else {
                v = bc_eval_expr(env, it);
                bc_num_print(&v, env->obase);
                bc_num_free(&v);
            }
        }
        return BF_NORMAL;
    case BN_EXPR_STMT:
        v = bc_eval_expr(env, n->a);
        if (n->a != NULL && n->a->kind != BN_ASSIGN && !env->quit) {
            bc_num_print(&v, env->obase);
        }
        bc_num_free(&v);
        return BF_NORMAL;
    case BN_BLOCK:
        for (const struct bc_node *st = n->a; st != NULL && !env->quit; st = st->next) {
            enum bc_flow fl = bc_exec_stmt(env, st, ret_out);
            if (fl != BF_NORMAL) return fl;
        }
        return BF_NORMAL;
    case BN_IF: {
        v = bc_eval_expr(env, n->a);
        bool truth = !bc_num_is_zero(&v);
        bc_num_free(&v);
        if (truth) return bc_exec_stmt(env, n->b, ret_out);
        if (n->c != NULL) return bc_exec_stmt(env, n->c, ret_out);
        return BF_NORMAL;
    }
    case BN_WHILE:
        while (!env->quit) {
            v = bc_eval_expr(env, n->a);
            bool truth = !bc_num_is_zero(&v);
            bc_num_free(&v);
            if (!truth) break;
            enum bc_flow fl = bc_exec_stmt(env, n->b, ret_out);
            if (fl == BF_BREAK) break;
            if (fl == BF_RETURN) return BF_RETURN;
        }
        return BF_NORMAL;
    case BN_FOR:
        if (n->a != NULL) {
            v = bc_eval_expr(env, n->a);
            bc_num_free(&v);
        }
        while (!env->quit) {
            if (n->b != NULL) {
                v = bc_eval_expr(env, n->b);
                bool truth = !bc_num_is_zero(&v);
                bc_num_free(&v);
                if (!truth) break;
            }
            enum bc_flow fl = bc_exec_stmt(env, n->d, ret_out);
            if (fl == BF_BREAK) break;
            if (fl == BF_RETURN) return BF_RETURN;
            if (n->c != NULL) {
                v = bc_eval_expr(env, n->c);
                bc_num_free(&v);
            }
        }
        return BF_NORMAL;
    default:
        return BF_NORMAL;
    }
}

static char *bc_slurp(FILE *fp)
{
    size_t cap = 512U;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    int ch;

    if (buf == NULL) return NULL;
    while ((ch = fgetc(fp)) != EOF) {
        if (len + 2U > cap) {
            cap *= 2U;
            char *nb = (char *)realloc(buf, cap);
            if (nb == NULL) { free(buf); return NULL; }
            buf = nb;
        }
        buf[len++] = (char)ch;
    }
    buf[len] = '\0';
    return buf;
}

static bool bc_run_source(struct bc_env *env, const char *src)
{
    struct bc_tok *toks = NULL;
    size_t ntoks = 0;

    if (!bc_lex(src, &toks, &ntoks)) {
        return false;
    }
    struct bc_parser parser = {.toks = toks, .count = ntoks, .pos = 0, .env = env, .error = false};

    while (bp_peek(&parser) != BT_EOF && !parser.error && !env->quit) {
        if (bp_peek(&parser) == BT_NL || bp_peek(&parser) == BT_SEMI) {
            (void)bp_next(&parser);
            continue;
        }
        struct bc_node *st = bp_parse_stmt(&parser);
        if (!parser.error && st != NULL) {
            (void)bc_exec_stmt(env, st, NULL);
        }
    }
    for (size_t i = 0; i < ntoks; ++i) {
        free(toks[i].text);
    }
    free(toks);
    return !parser.error && !env->runtime_err;
}

static void bc_env_destroy(struct bc_env *env)
{
    for (size_t i = 0; i < env->var_count; ++i) {
        free(env->vars[i].name);
        bc_num_free(&env->vars[i].val);
    }
    free(env->vars);
    for (size_t i = 0; i < env->arr_count; ++i) {
        free(env->arrays[i].name);
        for (size_t j = 0; j < env->arrays[i].count; ++j) {
            bc_num_free(&env->arrays[i].elems[j].val);
        }
        free(env->arrays[i].elems);
    }
    free(env->arrays);
    for (size_t i = 0; i < env->func_count; ++i) {
        free(env->funcs[i].name);
        for (size_t j = 0; j < env->funcs[i].param_count; ++j) free(env->funcs[i].params[j]);
        free(env->funcs[i].params);
        free(env->funcs[i].param_is_arr);
        for (size_t j = 0; j < env->funcs[i].auto_count; ++j) free(env->funcs[i].autos[j]);
        free(env->funcs[i].autos);
        free(env->funcs[i].auto_is_arr);
    }
    free(env->funcs);
    for (size_t i = 0; i < env->node_count; ++i) {
        free(env->all_nodes[i]->text);
        free(env->all_nodes[i]);
    }
    free(env->all_nodes);
}

int lu_cmd_bc(int argc, char **argv)
{
    struct bc_env *env = (struct bc_env *)calloc(1U, sizeof(*env));
    int i = 1;
    bool ok = true;

    if (env == NULL) return 1;
    env->ibase = 10;
    env->obase = 10;
    env->scale = 0;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-l") == 0) {
            env->math_lib = true;
            env->scale = 20;
            ++i;
        } else {
            (void)fprintf(stderr, "bc: unknown option %s\n", argv[i]);
            bc_env_destroy(env);
            free(env);
            return 1;
        }
    }
    for (; i < argc && !env->quit; ++i) {
        FILE *fp = fopen(argv[i], "r");
        if (fp == NULL) {
            (void)fprintf(stderr, "bc: cannot open %s\n", argv[i]);
            ok = false;
            continue;
        }
        char *src = bc_slurp(fp);
        (void)fclose(fp);
        if (src == NULL || !bc_run_source(env, src)) {
            ok = false;
        }
        free(src);
    }
    if (!env->quit) {
        char *src = bc_slurp(stdin);
        if (src != NULL) {
            if (!bc_run_source(env, src)) {
                ok = false;
            }
            free(src);
        }
    }
    (void)fflush(stdout);
    bc_env_destroy(env);
    free(env);
    return ok ? 0 : 1;
}
