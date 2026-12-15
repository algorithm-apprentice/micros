#include "lib/posix/posix_issue8_core.h"

#include "lib/posix/posix_fpfmt_core.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Byte-order conversions ---- */

static uint16_t i8_bswap16(uint16_t v)
{
    return (uint16_t)(((v & 0x00ffU) << 8) | ((v & 0xff00U) >> 8));
}

static uint32_t i8_bswap32(uint32_t v)
{
    return ((v & UINT32_C(0x000000ff)) << 24)
        | ((v & UINT32_C(0x0000ff00)) << 8)
        | ((v & UINT32_C(0x00ff0000)) >> 8)
        | ((v & UINT32_C(0xff000000)) >> 24);
}

static uint64_t i8_bswap64(uint64_t v)
{
    return ((v & UINT64_C(0x00000000000000ff)) << 56)
        | ((v & UINT64_C(0x000000000000ff00)) << 40)
        | ((v & UINT64_C(0x0000000000ff0000)) << 24)
        | ((v & UINT64_C(0x00000000ff000000)) << 8)
        | ((v & UINT64_C(0x000000ff00000000)) >> 8)
        | ((v & UINT64_C(0x0000ff0000000000)) >> 24)
        | ((v & UINT64_C(0x00ff000000000000)) >> 40)
        | ((v & UINT64_C(0xff00000000000000)) >> 56);
}

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
uint16_t micros_htobe16(uint16_t v) { return v; }
uint16_t micros_be16toh(uint16_t v) { return v; }
uint16_t micros_htole16(uint16_t v) { return i8_bswap16(v); }
uint16_t micros_le16toh(uint16_t v) { return i8_bswap16(v); }
uint32_t micros_htobe32(uint32_t v) { return v; }
uint32_t micros_be32toh(uint32_t v) { return v; }
uint32_t micros_htole32(uint32_t v) { return i8_bswap32(v); }
uint32_t micros_le32toh(uint32_t v) { return i8_bswap32(v); }
uint64_t micros_htobe64(uint64_t v) { return v; }
uint64_t micros_be64toh(uint64_t v) { return v; }
uint64_t micros_htole64(uint64_t v) { return i8_bswap64(v); }
uint64_t micros_le64toh(uint64_t v) { return i8_bswap64(v); }
#else
uint16_t micros_htobe16(uint16_t v) { return i8_bswap16(v); }
uint16_t micros_be16toh(uint16_t v) { return i8_bswap16(v); }
uint16_t micros_htole16(uint16_t v) { return v; }
uint16_t micros_le16toh(uint16_t v) { return v; }
uint32_t micros_htobe32(uint32_t v) { return i8_bswap32(v); }
uint32_t micros_be32toh(uint32_t v) { return i8_bswap32(v); }
uint32_t micros_htole32(uint32_t v) { return v; }
uint32_t micros_le32toh(uint32_t v) { return v; }
uint64_t micros_htobe64(uint64_t v) { return i8_bswap64(v); }
uint64_t micros_be64toh(uint64_t v) { return i8_bswap64(v); }
uint64_t micros_htole64(uint64_t v) { return v; }
uint64_t micros_le64toh(uint64_t v) { return v; }
#endif

/* ---- UTF-16 / UTF-32 conversions ---- */

static void i8_normalize_wc_err(int raw_err, int *err_out)
{
    if (err_out != NULL && raw_err != 0) {
        *err_out = EILSEQ;
    }
}

size_t micros_mbrtoc16_core(
    uint16_t *pc16,
    const char *s,
    size_t n,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    struct micros_mbstate dummy = {0};
    int32_t wc = 0;
    int raw_err = 0;
    size_t rc;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (ps == NULL) {
        ps = &dummy;
    }
    if (s == NULL) {
        pc16 = NULL;
        s = "";
        n = 1U;
    }
    if (ps->reserved == 1U) {
        if (pc16 != NULL) {
            *pc16 = (uint16_t)ps->codepoint;
        }
        *ps = (struct micros_mbstate){0};
        return (size_t)-3;
    }
    rc = micros_mbrtowc_core(&wc, s, n, ps, utf8, &raw_err);
    if (rc == (size_t)-1 || rc == (size_t)-2) {
        i8_normalize_wc_err(raw_err, err_out);
        return rc;
    }
    if ((uint32_t)wc <= 0xFFFFU) {
        if (pc16 != NULL) {
            *pc16 = (uint16_t)wc;
        }
        return rc;
    }
    if ((uint32_t)wc <= 0x10FFFFU) {
        uint32_t u = (uint32_t)wc - 0x10000U;

        if (pc16 != NULL) {
            *pc16 = (uint16_t)(0xD800U | (u >> 10));
        }
        *ps = (struct micros_mbstate){
            .codepoint = 0xDC00U | (u & 0x3FFU),
            .reserved = 1U,
        };
        return rc;
    }
    if (err_out != NULL) {
        *err_out = EILSEQ;
    }
    *ps = (struct micros_mbstate){0};
    return (size_t)-1;
}

size_t micros_c16rtomb_core(
    char *s,
    uint16_t c16,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    struct micros_mbstate dummy = {0};
    int raw_err = 0;
    size_t rc;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (ps == NULL) {
        ps = &dummy;
    }
    if (s == NULL) {
        char scratch[4];

        return micros_c16rtomb_core(scratch, 0U, ps, utf8, err_out);
    }
    if (ps->reserved == 1U) {
        uint32_t hi = ps->codepoint;

        *ps = (struct micros_mbstate){0};
        if (c16 < 0xDC00U || c16 > 0xDFFFU) {
            if (err_out != NULL) {
                *err_out = EILSEQ;
            }
            return (size_t)-1;
        }
        {
            uint32_t cp = 0x10000U + ((hi - 0xD800U) << 10) + ((uint32_t)c16 - 0xDC00U);

            rc = micros_wcrtomb_core(s, (int32_t)cp, ps, utf8, &raw_err);
            i8_normalize_wc_err(raw_err, err_out);
            return rc;
        }
    }
    if (c16 >= 0xD800U && c16 <= 0xDBFFU) {
        ps->codepoint = c16;
        ps->reserved = 1U;
        return 0;
    }
    if (c16 >= 0xDC00U && c16 <= 0xDFFFU) {
        if (err_out != NULL) {
            *err_out = EILSEQ;
        }
        return (size_t)-1;
    }
    rc = micros_wcrtomb_core(s, (int32_t)c16, ps, utf8, &raw_err);
    i8_normalize_wc_err(raw_err, err_out);
    return rc;
}

size_t micros_mbrtoc32_core(
    uint32_t *pc32,
    const char *s,
    size_t n,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    struct micros_mbstate dummy = {0};
    int32_t wc = 0;
    int raw_err = 0;
    size_t rc;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (ps == NULL) {
        ps = &dummy;
    }
    if (s == NULL) {
        pc32 = NULL;
        s = "";
        n = 1U;
    }
    rc = micros_mbrtowc_core(&wc, s, n, ps, utf8, &raw_err);
    if (rc == (size_t)-1 || rc == (size_t)-2) {
        i8_normalize_wc_err(raw_err, err_out);
        return rc;
    }
    if (pc32 != NULL) {
        *pc32 = (uint32_t)wc;
    }
    return rc;
}

size_t micros_c32rtomb_core(
    char *s,
    uint32_t c32,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    struct micros_mbstate dummy = {0};
    int raw_err = 0;
    size_t rc;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (ps == NULL) {
        ps = &dummy;
    }
    if (s == NULL) {
        char scratch[4];

        return micros_c32rtomb_core(scratch, 0U, ps, utf8, err_out);
    }
    if (c32 > 0x10FFFFU || (c32 >= 0xD800U && c32 <= 0xDFFFU)) {
        if (err_out != NULL) {
            *err_out = EILSEQ;
        }
        return (size_t)-1;
    }
    rc = micros_wcrtomb_core(s, (int32_t)c32, ps, utf8, &raw_err);
    i8_normalize_wc_err(raw_err, err_out);
    return rc;
}

/* ---- Monetary formatting (POSIX strfmon / C locale) ---- */

struct fm_buf {
    char *data;
    size_t cap;
    size_t len;
    bool overflow;
};

static void fm_putc(struct fm_buf *b, char c)
{
    if (b->overflow) {
        return;
    }
    if (b->len + 1U >= b->cap) {
        b->overflow = true;
        return;
    }
    b->data[b->len++] = c;
}

static void fm_emit_fp(void *ctx, char c)
{
    struct fm_buf *b = (struct fm_buf *)ctx;

    if (b->len + 1U < b->cap) {
        b->data[b->len++] = c;
    } else {
        b->overflow = true;
    }
}

static size_t fm_parse_size(const char **pp, bool *overflow_out)
{
    size_t v = 0;

    *overflow_out = false;
    while (**pp >= '0' && **pp <= '9') {
        size_t d = (size_t)(**pp - '0');

        if (v > (SIZE_MAX - d) / 10U) {
            *overflow_out = true;
        } else {
            v = v * 10U + d;
        }
        ++(*pp);
    }
    return v;
}

int64_t micros_vstrfmon_core(
    char *s,
    size_t maxsize,
    const char *format,
    va_list ap,
    int *err_out
)
{
    struct fm_buf out = {.data = s, .cap = maxsize, .len = 0, .overflow = false};
    const char *p = format;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (s == NULL || format == NULL || maxsize == 0) {
        if (err_out != NULL) {
            *err_out = (s == NULL || format == NULL) ? EINVAL : E2BIG;
        }
        return -1;
    }

    while (*p != '\0' && !out.overflow) {
        if (*p != '%') {
            fm_putc(&out, *p++);
            continue;
        }
        ++p;
        if (*p == '%') {
            fm_putc(&out, '%');
            ++p;
            continue;
        }
        {
            char fill = ' ';
            bool paren = false;
            bool plus_sign = false;
            bool left_justify = false;
            size_t width = 0;
            bool width_ovf = false;
            bool has_left = false;
            size_t left_prec = 0;
            bool lp_ovf = false;
            size_t right_prec = 2; /* C/POSIX default frac_digits */
            bool rp_ovf = false;
            char conv;

            for (;;) {
                if (*p == '=') {
                    ++p;
                    if (*p == '\0') {
                        if (err_out != NULL) *err_out = EINVAL;
                        return -1;
                    }
                    fill = *p++;
                } else if (*p == '^' || *p == '!') {
                    ++p;
                } else if (*p == '+') {
                    plus_sign = true;
                    ++p;
                } else if (*p == '(') {
                    paren = true;
                    ++p;
                } else if (*p == '-') {
                    left_justify = true;
                    ++p;
                } else {
                    break;
                }
            }
            if (plus_sign && paren) {
                if (err_out != NULL) *err_out = EINVAL;
                return -1;
            }
            if (*p >= '0' && *p <= '9') {
                width = fm_parse_size(&p, &width_ovf);
            }
            if (*p == '#') {
                ++p;
                if (*p < '0' || *p > '9') {
                    if (err_out != NULL) *err_out = EINVAL;
                    return -1;
                }
                has_left = true;
                left_prec = fm_parse_size(&p, &lp_ovf);
            }
            if (*p == '.') {
                ++p;
                if (*p < '0' || *p > '9') {
                    if (err_out != NULL) *err_out = EINVAL;
                    return -1;
                }
                right_prec = fm_parse_size(&p, &rp_ovf);
            }
            conv = *p;
            if (conv != 'i' && conv != 'n') {
                if (err_out != NULL) *err_out = EINVAL;
                return -1;
            }
            ++p;

            {
                double val = va_arg(ap, double);
                uint64_t bits = 0;
                bool neg;
                uint64_t abs_bits;
                char raw[128];
                struct fm_buf num = {.data = raw, .cap = sizeof(raw), .len = 0, .overflow = false};
                char *heap_raw = NULL;
                const char *digits;
                size_t dlen;
                size_t int_digits = 0;
                size_t fill_count = 0;
                char pre[2];
                size_t pre_len = 0;
                char post[2];
                size_t post_len = 0;
                size_t field_len;
                size_t pad = 0;
                bool is_special;
                bool is_nan;

                memcpy(&bits, &val, sizeof(bits));
                neg = (bits >> 63) != 0;
                abs_bits = bits & UINT64_C(0x7fffffffffffffff);
                is_special = ((bits >> 52) & 0x7ffU) == 0x7ffU;
                is_nan = is_special && ((bits & UINT64_C(0x000fffffffffffff)) != 0);

                if (width_ovf || width >= maxsize) {
                    if (err_out != NULL) *err_out = E2BIG;
                    return -1;
                }
                if (!is_special) {
                    if ((has_left && (lp_ovf || left_prec >= maxsize))
                        || rp_ovf || right_prec >= maxsize || right_prec > (size_t)INT_MAX) {
                        if (err_out != NULL) *err_out = E2BIG;
                        return -1;
                    }
                }

                micros_fpfmt_format_f64(
                    abs_bits, 'f', is_special ? 0 : (int)right_prec, 0U, 0, fm_emit_fp, &num
                );
                if (num.overflow) {
                    size_t need = 400U + (is_special ? 0U : right_prec) + 16U;

                    heap_raw = (char *)malloc(need);
                    if (heap_raw == NULL) {
                        if (err_out != NULL) *err_out = ENOMEM;
                        return -1;
                    }
                    num = (struct fm_buf){.data = heap_raw, .cap = need, .len = 0, .overflow = false};
                    micros_fpfmt_format_f64(
                        abs_bits, 'f', is_special ? 0 : (int)right_prec, 0U, 0, fm_emit_fp, &num
                    );
                    if (num.overflow) {
                        free(heap_raw);
                        if (err_out != NULL) *err_out = E2BIG;
                        return -1;
                    }
                }
                num.data[num.len] = '\0';
                digits = num.data;
                dlen = num.len;

                if (is_special) {
                    if (neg && !is_nan) {
                        pre[pre_len++] = '-';
                    }
                } else {
                    while (int_digits < dlen && digits[int_digits] != '.') {
                        ++int_digits;
                    }
                    if (has_left && left_prec > int_digits) {
                        fill_count = left_prec - int_digits;
                    }
                    if (neg) {
                        if (paren) {
                            pre[pre_len++] = '(';
                            post[post_len++] = ')';
                        } else {
                            pre[pre_len++] = '-';
                        }
                    } else if (has_left) {
                        /* Reserve sign column width when #n left precision is specified. */
                        pre[pre_len++] = ' ';
                        if (paren) {
                            post[post_len++] = ' ';
                        }
                    }
                }

                field_len = pre_len + fill_count + dlen + post_len;
                if (width > field_len) {
                    pad = width - field_len;
                }
                if (!left_justify) {
                    for (size_t k = 0; k < pad; ++k) {
                        fm_putc(&out, ' ');
                    }
                }
                for (size_t k = 0; k < pre_len; ++k) {
                    fm_putc(&out, pre[k]);
                }
                for (size_t k = 0; k < fill_count; ++k) {
                    fm_putc(&out, fill);
                }
                for (size_t k = 0; k < dlen; ++k) {
                    fm_putc(&out, digits[k]);
                }
                for (size_t k = 0; k < post_len; ++k) {
                    fm_putc(&out, post[k]);
                }
                if (left_justify) {
                    for (size_t k = 0; k < pad; ++k) {
                        fm_putc(&out, ' ');
                    }
                }
                free(heap_raw);
            }
        }
    }

    if (out.overflow) {
        if (err_out != NULL) {
            *err_out = E2BIG;
        }
        return -1;
    }
    out.data[out.len] = '\0';
    return (int64_t)out.len;
}

/* ---- Message catalogs (<nl_types.h>) ---- */

void micros_cat_free_core(struct micros_cat_db *db)
{
    if (db == NULL) {
        return;
    }
    for (size_t i = 0; i < db->count; ++i) {
        free(db->entries[i].text);
    }
    free(db->entries);
    free(db);
}

static bool cat_put_entry(struct micros_cat_db *db, int set_id, int msg_id, const char *txt, size_t n)
{
    char *copy = (char *)malloc(n + 1U);

    if (copy == NULL) {
        return false;
    }
    if (n > 0) {
        memcpy(copy, txt, n);
    }
    copy[n] = '\0';
    for (size_t i = 0; i < db->count; ++i) {
        if (db->entries[i].set_id == set_id && db->entries[i].msg_id == msg_id) {
            free(db->entries[i].text);
            db->entries[i].text = copy;
            return true;
        }
    }
    if (db->count == db->cap) {
        size_t ncap = db->cap == 0 ? 16U : db->cap * 2U;
        struct micros_cat_entry *grown;

        if (ncap > SIZE_MAX / sizeof(*grown)) {
            free(copy);
            return false;
        }
        grown = (struct micros_cat_entry *)realloc(db->entries, ncap * sizeof(*grown));
        if (grown == NULL) {
            free(copy);
            return false;
        }
        db->entries = grown;
        db->cap = ncap;
    }
    db->entries[db->count++] = (struct micros_cat_entry){
        .set_id = set_id,
        .msg_id = msg_id,
        .text = copy,
    };
    return true;
}

static void cat_del_entry(struct micros_cat_db *db, int set_id, int msg_id)
{
    for (size_t i = 0; i < db->count; ++i) {
        if (db->entries[i].set_id == set_id && db->entries[i].msg_id == msg_id) {
            free(db->entries[i].text);
            db->entries[i] = db->entries[db->count - 1U];
            --db->count;
            return;
        }
    }
}

static void cat_del_set(struct micros_cat_db *db, int set_id)
{
    size_t i = 0;

    while (i < db->count) {
        if (db->entries[i].set_id == set_id) {
            free(db->entries[i].text);
            db->entries[i] = db->entries[db->count - 1U];
            --db->count;
        } else {
            ++i;
        }
    }
}

static char *cat_unescape(const char *s, size_t n, size_t *out_len)
{
    char *buf = (char *)malloc(n + 1U);
    size_t out = 0;

    if (buf == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\\' && i + 1U < n) {
            char c = s[++i];

            if (c == 'n') buf[out++] = '\n';
            else if (c == 't') buf[out++] = '\t';
            else if (c == 'r') buf[out++] = '\r';
            else if (c == 'b') buf[out++] = '\b';
            else if (c == 'f') buf[out++] = '\f';
            else if (c == 'v') buf[out++] = '\v';
            else if (c == '\\') buf[out++] = '\\';
            else if (c >= '0' && c <= '7') {
                unsigned int v = (unsigned int)(c - '0');

                for (int k = 0; k < 2 && i + 1U < n && s[i + 1U] >= '0' && s[i + 1U] <= '7'; ++k) {
                    v = (v << 3) | (unsigned int)(s[++i] - '0');
                }
                buf[out++] = (char)(unsigned char)(v & 0xffU);
            } else {
                buf[out++] = c;
            }
        } else {
            buf[out++] = s[i];
        }
    }
    buf[out] = '\0';
    *out_len = out;
    return buf;
}

struct micros_cat_db *micros_cat_parse_core(const char *data, size_t len, int *err_out)
{
    struct micros_cat_db *db = (struct micros_cat_db *)calloc(1U, sizeof(*db));
    int cur_set = 1;
    char quote_ch = '\0';
    size_t pos = 0;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (db == NULL) {
        if (err_out != NULL) *err_out = ENOMEM;
        return NULL;
    }
    while (pos < len) {
        size_t start = pos;
        size_t end;

        while (pos < len && data[pos] != '\n') {
            ++pos;
        }
        end = pos;
        if (pos < len && data[pos] == '\n') {
            ++pos;
        }
        if (end > start && data[end - 1U] == '\r') {
            --end;
        }
        while (start < end && (data[start] == ' ' || data[start] == '\t')) {
            ++start;
        }
        if (start >= end) {
            continue;
        }
        if (data[start] == '$') {
            size_t kw = start + 1U;

            if (kw + 3U <= end && memcmp(data + kw, "set", 3U) == 0
                && (kw + 3U == end || data[kw + 3U] == ' ' || data[kw + 3U] == '\t')) {
                size_t p = kw + 3U;
                int v = 0;
                bool any = false;

                while (p < end && (data[p] == ' ' || data[p] == '\t')) {
                    ++p;
                }
                while (p < end && data[p] >= '0' && data[p] <= '9') {
                    any = true;
                    if (v < 1000000) {
                        v = v * 10 + (data[p] - '0');
                    }
                    ++p;
                }
                if (any && v > 0) {
                    cur_set = v;
                }
            } else if (kw + 6U <= end && memcmp(data + kw, "delset", 6U) == 0
                       && (kw + 6U == end || data[kw + 6U] == ' ' || data[kw + 6U] == '\t')) {
                size_t p = kw + 6U;
                int v = 0;
                bool any = false;

                while (p < end && (data[p] == ' ' || data[p] == '\t')) {
                    ++p;
                }
                while (p < end && data[p] >= '0' && data[p] <= '9') {
                    any = true;
                    if (v < 1000000) {
                        v = v * 10 + (data[p] - '0');
                    }
                    ++p;
                }
                if (any && v > 0) {
                    cat_del_set(db, v);
                }
            } else if (kw + 5U <= end && memcmp(data + kw, "quote", 5U) == 0
                       && (kw + 5U == end || data[kw + 5U] == ' ' || data[kw + 5U] == '\t')) {
                size_t p = kw + 5U;

                while (p < end && (data[p] == ' ' || data[p] == '\t')) {
                    ++p;
                }
                quote_ch = (p < end) ? data[p] : '\0';
            }
            continue;
        }
        if (isdigit((unsigned char)data[start])) {
            size_t p = start;
            int mid = 0;

            while (p < end && isdigit((unsigned char)data[p])) {
                if (mid < 1000000) {
                    mid = mid * 10 + (data[p] - '0');
                }
                ++p;
            }
            if (mid <= 0 || (p < end && data[p] != ' ' && data[p] != '\t')) {
                continue;
            }
            if (p == end) {
                cat_del_entry(db, cur_set, mid);
                continue;
            }
            ++p;
            if (quote_ch != '\0' && p < end && data[p] == quote_ch) {
                ++p;
                if (end > p && data[end - 1U] == quote_ch) {
                    --end;
                }
            }
            {
                size_t ulen = 0;
                char *unesc = cat_unescape(data + p, end - p, &ulen);
                bool ok = unesc != NULL && cat_put_entry(db, cur_set, mid, unesc, ulen);

                free(unesc);
                if (!ok) {
                    micros_cat_free_core(db);
                    if (err_out != NULL) *err_out = ENOMEM;
                    return NULL;
                }
            }
        }
    }
    return db;
}

const char *micros_cat_lookup_core(const struct micros_cat_db *db, int set_id, int msg_id)
{
    if (db == NULL || set_id <= 0 || msg_id <= 0) {
        return NULL;
    }
    for (size_t i = 0; i < db->count; ++i) {
        if (db->entries[i].set_id == set_id && db->entries[i].msg_id == msg_id) {
            return db->entries[i].text;
        }
    }
    return NULL;
}

bool micros_nlspath_expand_core(
    const char *tmpl,
    size_t tmpl_len,
    const char *name,
    const char *locale,
    char *out,
    size_t out_cap
)
{
    const char *loc = (locale != NULL && locale[0] != '\0') ? locale : "C";
    size_t pos = 0;

    if (out == NULL || out_cap == 0 || name == NULL) {
        return false;
    }
    if (tmpl_len == 0) {
        size_t nlen = strlen(name);

        if (nlen + 1U > out_cap) {
            return false;
        }
        memcpy(out, name, nlen + 1U);
        return true;
    }
    for (size_t i = 0; i < tmpl_len; ++i) {
        if (tmpl[i] != '%' || i + 1U >= tmpl_len) {
            if (pos + 1U >= out_cap) {
                return false;
            }
            out[pos++] = tmpl[i];
            continue;
        }
        ++i;
        {
            const char *rep = NULL;
            size_t rlen = 0;
            const char *us = strchr(loc, '_');
            const char *dot = strchr(loc, '.');

            if (tmpl[i] == '%') {
                rep = "%";
                rlen = 1U;
            } else if (tmpl[i] == 'N') {
                rep = name;
                rlen = strlen(name);
            } else if (tmpl[i] == 'L') {
                rep = loc;
                rlen = strlen(loc);
            } else if (tmpl[i] == 'l') {
                rep = loc;
                if (us != NULL && (dot == NULL || us < dot)) {
                    rlen = (size_t)(us - loc);
                } else if (dot != NULL) {
                    rlen = (size_t)(dot - loc);
                } else {
                    rlen = strlen(loc);
                }
            } else if (tmpl[i] == 't') {
                if (us != NULL && (dot == NULL || us < dot)) {
                    rep = us + 1;
                    rlen = dot != NULL ? (size_t)(dot - rep) : strlen(rep);
                }
            } else if (tmpl[i] == 'c') {
                if (dot != NULL) {
                    rep = dot + 1;
                    rlen = strlen(rep);
                }
            } else {
                continue;
            }
            if (rlen > 0) {
                if (rlen >= out_cap - pos) {
                    return false;
                }
                memcpy(out + pos, rep, rlen);
                pos += rlen;
            }
        }
    }
    out[pos] = '\0';
    return true;
}

/* ---- String & memory utilities ---- */

size_t micros_strlcpy_core(char *dst, const char *src, size_t dstsize)
{
    size_t slen = strlen(src);

    if (dstsize > 0) {
        size_t copy = slen < dstsize - 1U ? slen : dstsize - 1U;

        if (copy > 0) {
            memcpy(dst, src, copy);
        }
        dst[copy] = '\0';
    }
    return slen;
}

size_t micros_strlcat_core(char *dst, const char *src, size_t dstsize)
{
    size_t dlen = 0;
    size_t slen = strlen(src);

    while (dlen < dstsize && dst[dlen] != '\0') {
        ++dlen;
    }
    if (dlen == dstsize) {
        return dstsize + slen;
    }
    {
        size_t avail = dstsize - dlen - 1U;
        size_t copy = slen < avail ? slen : avail;

        if (copy > 0) {
            memcpy(dst + dlen, src, copy);
        }
        dst[dlen + copy] = '\0';
    }
    return dlen + slen;
}

void *micros_memmem_core(
    const void *haystack,
    size_t haystacklen,
    const void *needle,
    size_t needlelen
)
{
    const uint8_t *h = (const uint8_t *)haystack;
    const uint8_t *n = (const uint8_t *)needle;

    if (needlelen == 0) {
        return (void *)haystack;
    }
    if (needlelen > haystacklen || haystack == NULL || needle == NULL) {
        return NULL;
    }
    for (size_t i = 0; i <= haystacklen - needlelen; ++i) {
        if (h[i] == n[0] && memcmp(h + i, n, needlelen) == 0) {
            return (void *)(h + i);
        }
    }
    return NULL;
}

char *micros_stpcpy_core(char *dst, const char *src)
{
    size_t len = strlen(src);

    memcpy(dst, src, len + 1U);
    return dst + len;
}

char *micros_stpncpy_core(char *dst, const char *src, size_t n)
{
    size_t i = 0;

    while (i < n && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    {
        char *ret = dst + i;

        while (i < n) {
            dst[i++] = '\0';
        }
        return ret;
    }
}

void *micros_memccpy_core(void *dst, const void *src, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    uint8_t target = (uint8_t)(unsigned char)c;

    for (size_t i = 0; i < n; ++i) {
        d[i] = s[i];
        if (s[i] == target) {
            return (void *)(d + i + 1U);
        }
    }
    return NULL;
}

/* ---- Signal name conversions ---- */

struct sig_desc {
    int num;
    const char *name;
    const char *desc;
};

static const struct sig_desc sig_table[] = {
    {1, "HUP", "Hangup"},
    {2, "INT", "Interrupt"},
    {3, "QUIT", "Quit"},
    {4, "ILL", "Illegal instruction"},
    {5, "TRAP", "Trace/breakpoint trap"},
    {6, "ABRT", "Aborted"},
    {7, "BUS", "Bus error"},
    {8, "FPE", "Floating point exception"},
    {9, "KILL", "Killed"},
    {10, "USR1", "User defined signal 1"},
    {11, "SEGV", "Segmentation fault"},
    {12, "USR2", "User defined signal 2"},
    {13, "PIPE", "Broken pipe"},
    {14, "ALRM", "Alarm clock"},
    {15, "TERM", "Terminated"},
    {17, "CHLD", "Child exited"},
    {18, "CONT", "Continued"},
    {19, "STOP", "Stopped (signal)"},
    {20, "TSTP", "Stopped"},
    {21, "TTIN", "Stopped (tty input)"},
    {22, "TTOU", "Stopped (tty output)"},
    {23, "URG", "Urgent I/O condition"},
    {24, "XCPU", "CPU time limit exceeded"},
    {25, "XFSZ", "File size limit exceeded"},
    {26, "VTALRM", "Virtual timer expired"},
    {27, "PROF", "Profiling timer expired"},
    {28, "WINCH", "Window changed"},
    {31, "SYS", "Bad system call"},
};

enum {
    I8_SIGRTMIN = 32,
    I8_SIGRTMAX = 63,
};

int micros_sig2str_core(int signum, char *str)
{
    if (str == NULL) {
        return -1;
    }
    for (size_t i = 0; i < sizeof(sig_table) / sizeof(sig_table[0]); ++i) {
        if (sig_table[i].num == signum) {
            strcpy(str, sig_table[i].name);
            return 0;
        }
    }
    if (signum == I8_SIGRTMIN) {
        strcpy(str, "RTMIN");
        return 0;
    }
    if (signum == I8_SIGRTMAX) {
        strcpy(str, "RTMAX");
        return 0;
    }
    if (signum > I8_SIGRTMIN && signum < I8_SIGRTMAX) {
        int mid = (I8_SIGRTMIN + I8_SIGRTMAX) / 2;

        if (signum <= mid) {
            (void)snprintf(str, 32U, "RTMIN+%d", signum - I8_SIGRTMIN);
        } else {
            (void)snprintf(str, 32U, "RTMAX-%d", I8_SIGRTMAX - signum);
        }
        return 0;
    }
    return -1;
}

static bool i8_parse_nonneg_int(const char *s, int *out)
{
    int v = 0;

    if (s == NULL || !isdigit((unsigned char)*s)) {
        return false;
    }
    while (*s != '\0') {
        if (!isdigit((unsigned char)*s)) {
            return false;
        }
        if (v > 100000) {
            return false;
        }
        v = v * 10 + (*s - '0');
        ++s;
    }
    *out = v;
    return true;
}

int micros_str2sig_core(const char *str, int *pnum)
{
    int num = 0;

    if (str == NULL || pnum == NULL || str[0] == '\0') {
        return -1;
    }
    if (isdigit((unsigned char)str[0])) {
        if (!i8_parse_nonneg_int(str, &num) || num < 0 || num > I8_SIGRTMAX) {
            return -1;
        }
        if (num == 0 || (num >= I8_SIGRTMIN && num <= I8_SIGRTMAX)) {
            *pnum = num;
            return 0;
        }
        for (size_t i = 0; i < sizeof(sig_table) / sizeof(sig_table[0]); ++i) {
            if (sig_table[i].num == num) {
                *pnum = num;
                return 0;
            }
        }
        return -1;
    }
    for (size_t i = 0; i < sizeof(sig_table) / sizeof(sig_table[0]); ++i) {
        if (strcmp(str, sig_table[i].name) == 0) {
            *pnum = sig_table[i].num;
            return 0;
        }
    }
    if (strcmp(str, "RTMIN") == 0) {
        *pnum = I8_SIGRTMIN;
        return 0;
    }
    if (strcmp(str, "RTMAX") == 0) {
        *pnum = I8_SIGRTMAX;
        return 0;
    }
    if (strncmp(str, "RTMIN+", 6U) == 0) {
        int off = 0;

        if (!i8_parse_nonneg_int(str + 6, &off) || off < 1 || off > I8_SIGRTMAX - I8_SIGRTMIN - 1) {
            return -1;
        }
        *pnum = I8_SIGRTMIN + off;
        return 0;
    }
    if (strncmp(str, "RTMAX-", 6U) == 0) {
        int off = 0;

        if (!i8_parse_nonneg_int(str + 6, &off) || off < 1 || off > I8_SIGRTMAX - I8_SIGRTMIN - 1) {
            return -1;
        }
        *pnum = I8_SIGRTMAX - off;
        return 0;
    }
    return -1;
}

const char *micros_strsignal_core(int signum, char *rt_buf, size_t rt_cap)
{
    for (size_t i = 0; i < sizeof(sig_table) / sizeof(sig_table[0]); ++i) {
        if (sig_table[i].num == signum) {
            return sig_table[i].desc;
        }
    }
    if (signum >= I8_SIGRTMIN && signum <= I8_SIGRTMAX && rt_buf != NULL && rt_cap >= 32U) {
        (void)snprintf(rt_buf, rt_cap, "Real-time signal %d", signum - I8_SIGRTMIN);
        return rt_buf;
    }
    return "Unknown signal";
}

/* ---- Canonical path resolution (realpath) ---- */

char *micros_realpath_core(
    const char *file_name,
    char *resolved_name,
    size_t path_max,
    const struct micros_realpath_ops *ops,
    int *err_out
)
{
    char *out = NULL;
    char *work = NULL;
    char *link_buf = NULL;
    size_t out_len = 0;
    size_t work_pos = 0;
    size_t work_len = 0;
    unsigned int sym_hops = 0;
    int err = 0;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (file_name == NULL || ops == NULL || ops->getcwd_fn == NULL
        || ops->lstat_fn == NULL || ops->readlink_fn == NULL || path_max < 2U) {
        if (err_out != NULL) *err_out = EINVAL;
        return NULL;
    }
    if (file_name[0] == '\0') {
        if (err_out != NULL) *err_out = ENOENT;
        return NULL;
    }
    work_len = strlen(file_name);
    if (work_len >= path_max) {
        if (err_out != NULL) *err_out = ENAMETOOLONG;
        return NULL;
    }
    out = (char *)malloc(path_max);
    work = (char *)malloc(path_max);
    link_buf = (char *)malloc(path_max + 1U);
    if (out == NULL || work == NULL || link_buf == NULL) {
        free(out);
        free(work);
        free(link_buf);
        if (err_out != NULL) *err_out = ENOMEM;
        return NULL;
    }
    memcpy(work, file_name, work_len + 1U);

    if (work[0] == '/') {
        out[0] = '/';
        out[1] = '\0';
        out_len = 1U;
        while (work[work_pos] == '/') {
            ++work_pos;
        }
    } else {
        if (!ops->getcwd_fn(ops->ctx, out, path_max, &err)) {
            if (err == 0) err = EACCES;
            goto fail;
        }
        out_len = strlen(out);
        if (out_len == 0 || out[0] != '/') {
            err = ENOENT;
            goto fail;
        }
        while (out_len > 1U && out[out_len - 1U] == '/') {
            out[--out_len] = '\0';
        }
    }

    while (work_pos < work_len) {
        size_t cstart = work_pos;
        size_t clen;
        bool trailing_slash = false;
        size_t prev_out_len = out_len;
        enum micros_rp_kind kind = MICROS_RP_MISSING;

        while (work_pos < work_len && work[work_pos] != '/') {
            ++work_pos;
        }
        clen = work_pos - cstart;
        while (work_pos < work_len && work[work_pos] == '/') {
            trailing_slash = true;
            ++work_pos;
        }
        if (clen == 0 || (clen == 1U && work[cstart] == '.')) {
            continue;
        }
        if (clen == 2U && work[cstart] == '.' && work[cstart + 1U] == '.') {
            if (ops->lstat_fn(ops->ctx, out, &kind, &err) != 0) {
                goto fail;
            }
            if (kind != MICROS_RP_DIR) {
                err = ENOTDIR;
                goto fail;
            }
            if (out_len > 1U) {
                while (out_len > 1U && out[out_len - 1U] != '/') {
                    --out_len;
                }
                if (out_len > 1U) {
                    --out_len;
                }
                out[out_len] = '\0';
            }
            continue;
        }

        /* Append component to out. */
        if (out_len > 1U) {
            if (out_len + 1U + clen >= path_max) {
                err = ENAMETOOLONG;
                goto fail;
            }
            out[out_len++] = '/';
        } else if (out_len + clen >= path_max) {
            err = ENAMETOOLONG;
            goto fail;
        }
        memcpy(out + out_len, work + cstart, clen);
        out_len += clen;
        out[out_len] = '\0';

        if (ops->lstat_fn(ops->ctx, out, &kind, &err) != 0) {
            if (err == 0) err = ENOENT;
            goto fail;
        }
        if (kind == MICROS_RP_SYMLINK) {
            int64_t llen;
            size_t rem_len = work_len - work_pos;
            bool need_slash = trailing_slash || rem_len > 0;
            size_t new_work_len;

            if (++sym_hops > 16U) {
                err = ELOOP;
                goto fail;
            }
            llen = ops->readlink_fn(ops->ctx, out, link_buf, path_max, &err);
            if (llen < 0) {
                if (err == 0) err = EIO;
                goto fail;
            }
            if (llen == 0) {
                err = ENOENT;
                goto fail;
            }
            if ((size_t)llen >= path_max) {
                err = ENAMETOOLONG;
                goto fail;
            }
            link_buf[(size_t)llen] = '\0';
            new_work_len = (size_t)llen + (need_slash ? 1U : 0U) + rem_len;
            if (new_work_len >= path_max) {
                err = ENAMETOOLONG;
                goto fail;
            }
            if (rem_len > 0) {
                memmove(work + (size_t)llen + (need_slash ? 1U : 0U), work + work_pos, rem_len);
            }
            memcpy(work, link_buf, (size_t)llen);
            if (need_slash) {
                work[(size_t)llen] = '/';
            }
            work[new_work_len] = '\0';
            work_len = new_work_len;
            work_pos = 0;

            if (work[0] == '/') {
                out[0] = '/';
                out[1] = '\0';
                out_len = 1U;
                while (work[work_pos] == '/') {
                    ++work_pos;
                }
            } else {
                out_len = prev_out_len;
                out[out_len] = '\0';
            }
            continue;
        }
        if ((trailing_slash || work_pos < work_len) && kind != MICROS_RP_DIR) {
            err = ENOTDIR;
            goto fail;
        }
    }

    /* Verify final resolved path exists (e.g., "." or "/"). */
    {
        enum micros_rp_kind final_kind = MICROS_RP_MISSING;

        if (ops->lstat_fn(ops->ctx, out, &final_kind, &err) != 0) {
            if (err == 0) err = ENOENT;
            goto fail;
        }
    }

    free(work);
    free(link_buf);
    if (resolved_name != NULL) {
        memcpy(resolved_name, out, out_len + 1U);
        free(out);
        return resolved_name;
    }
    return out;

fail:
    free(out);
    free(work);
    free(link_buf);
    if (err_out != NULL) {
        *err_out = err;
    }
    return NULL;
}

size_t micros_parse_proc_net_dev_ifaces_core(
    const char *text,
    size_t len,
    char names_out[][MICROS_NET_DEV_NAME_CAP],
    size_t max_names
)
{
    if (text == NULL || names_out == NULL || max_names == 0U || len == 0U) {
        return 0U;
    }
    size_t count = 0U;
    size_t pos = 0U;
    bool skipped_header = false;

    while (pos < len && count < max_names) {
        size_t line_start = pos;

        while (pos < len && text[pos] != '\n') {
            ++pos;
        }
        size_t line_end = pos;

        if (pos < len && text[pos] == '\n') {
            ++pos;
        }
        while (line_start < line_end
               && (text[line_start] == ' ' || text[line_start] == '\t' || text[line_start] == '\r')) {
            ++line_start;
        }
        if (line_start >= line_end) {
            continue;
        }
        size_t tok_end = line_start;

        while (tok_end < line_end && text[tok_end] != ' ' && text[tok_end] != '\t'
               && text[tok_end] != '\r' && text[tok_end] != ':') {
            ++tok_end;
        }
        size_t tlen = tok_end - line_start;

        if (!skipped_header) {
            skipped_header = true;
            if (tlen == 5U && memcmp(text + line_start, "iface", 5U) == 0) {
                continue;
            }
        }
        if (tlen == 0U || tlen >= MICROS_NET_DEV_NAME_CAP) {
            continue;
        }
        memcpy(names_out[count], text + line_start, tlen);
        names_out[count][tlen] = '\0';
        ++count;
    }
    return count;
}
