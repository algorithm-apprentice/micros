#include "lib/posix/posix_libintl_core.h"

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MO_MAGIC_LE UINT32_C(0x950412de)
#define MO_MAGIC_BE UINT32_C(0xde120495)

enum {
    MO_HEADER_SIZE = 28U,
    MO_PLURAL_DEPTH_MAX = 32U,
};

static uint32_t mo_read_u32(const uint8_t *p, bool swapped)
{
    uint32_t v = (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);

    if (swapped) {
        v = ((v & 0x000000ffU) << 24)
            | ((v & 0x0000ff00U) << 8)
            | ((v & 0x00ff0000U) >> 8)
            | ((v & 0xff000000U) >> 24);
    }
    return v;
}

static int mo_cmp_bytes(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    size_t n = alen < blen ? alen : blen;
    int c = n > 0 ? memcmp(a, b, n) : 0;

    if (c != 0) {
        return c;
    }
    if (alen < blen) return -1;
    if (alen > blen) return 1;
    return 0;
}

static void mo_extract_plural_header(struct micros_mo_db *db)
{
    size_t hlen = 0;
    const char *hdr;
    const char *p;

    db->nplurals = 2U;
    db->plural_expr = NULL;
    hdr = micros_mo_lookup(db, "", 0, &hlen);
    if (hdr == NULL || hlen == 0) {
        return;
    }
    p = hdr;
    while (*p != '\0') {
        const char *line_end = strchr(p, '\n');
        size_t llen = line_end != NULL ? (size_t)(line_end - p) : strlen(p);

        if (llen >= 13U && strncmp(p, "Plural-Forms:", 13U) == 0) {
            const char *q = p + 13U;
            const char *end = p + llen;
            const char *np = NULL;
            const char *pl = NULL;

            while (q < end) {
                while (q < end && (*q == ' ' || *q == '\t' || *q == ';')) {
                    ++q;
                }
                if ((size_t)(end - q) >= 9U && strncmp(q, "nplurals=", 9U) == 0) {
                    np = q + 9U;
                } else if ((size_t)(end - q) >= 7U && strncmp(q, "plural=", 7U) == 0) {
                    pl = q + 7U;
                }
                while (q < end && *q != ';') {
                    ++q;
                }
            }
            if (np != NULL && isdigit((unsigned char)*np)) {
                uint64_t val = 0;

                while (np < end && isdigit((unsigned char)*np)) {
                    if (val < 1000U) {
                        val = val * 10U + (uint64_t)(*np - '0');
                    }
                    ++np;
                }
                if (val > 0) {
                    db->nplurals = val;
                }
            }
            if (pl != NULL) {
                const char *pe = pl;

                while (pe < end && *pe != ';' && *pe != '\r' && *pe != '\n') {
                    ++pe;
                }
                if (pe > pl) {
                    size_t elen = (size_t)(pe - pl);
                    char *copy = (char *)malloc(elen + 1U);

                    if (copy != NULL) {
                        memcpy(copy, pl, elen);
                        copy[elen] = '\0';
                        db->plural_expr = copy;
                    }
                }
            }
            break;
        }
        if (line_end == NULL) {
            break;
        }
        p = line_end + 1;
    }
}

struct micros_mo_db *micros_mo_parse(const uint8_t *bytes, size_t size)
{
    uint32_t magic;
    bool swapped;
    uint32_t rev;
    uint32_t nstrings;
    uint32_t orig_off;
    uint32_t trans_off;
    struct micros_mo_db *db;
    bool sorted = true;
    const uint8_t *prev_ptr = NULL;
    size_t prev_len = 0;

    if (bytes == NULL || size < MO_HEADER_SIZE) {
        return NULL;
    }
    magic = mo_read_u32(bytes, false);
    if (magic == MO_MAGIC_LE) {
        swapped = false;
    } else if (magic == MO_MAGIC_BE) {
        swapped = true;
    } else {
        return NULL;
    }
    rev = mo_read_u32(bytes + 4, swapped);
    if ((rev >> 16) != 0U) {
        return NULL;
    }
    nstrings = mo_read_u32(bytes + 8, swapped);
    orig_off = mo_read_u32(bytes + 12, swapped);
    trans_off = mo_read_u32(bytes + 16, swapped);
    if (nstrings > (size - MO_HEADER_SIZE) / 16U) {
        return NULL;
    }
    if ((size_t)orig_off > size || (size_t)nstrings * 8U > size - (size_t)orig_off
        || (size_t)trans_off > size || (size_t)nstrings * 8U > size - (size_t)trans_off) {
        return NULL;
    }

    for (uint32_t i = 0; i < nstrings; ++i) {
        uint32_t olen = mo_read_u32(bytes + (size_t)orig_off + (size_t)i * 8U, swapped);
        uint32_t ooff = mo_read_u32(bytes + (size_t)orig_off + (size_t)i * 8U + 4U, swapped);
        uint32_t tlen = mo_read_u32(bytes + (size_t)trans_off + (size_t)i * 8U, swapped);
        uint32_t toff = mo_read_u32(bytes + (size_t)trans_off + (size_t)i * 8U + 4U, swapped);

        if ((size_t)ooff >= size || (size_t)olen >= size - (size_t)ooff
            || bytes[(size_t)ooff + (size_t)olen] != 0U
            || (size_t)toff >= size || (size_t)tlen >= size - (size_t)toff
            || bytes[(size_t)toff + (size_t)tlen] != 0U) {
            return NULL;
        }
        if (i > 0 && sorted
            && mo_cmp_bytes(prev_ptr, prev_len, bytes + ooff, olen) > 0) {
            sorted = false;
        }
        prev_ptr = bytes + ooff;
        prev_len = olen;
    }

    db = (struct micros_mo_db *)calloc(1U, sizeof(*db));
    if (db == NULL) {
        return NULL;
    }
    db->data = (uint8_t *)malloc(size);
    if (db->data == NULL) {
        free(db);
        return NULL;
    }
    memcpy(db->data, bytes, size);
    db->size = size;
    db->swapped = swapped;
    db->sorted = sorted;
    db->nstrings = nstrings;
    db->orig_tab_off = orig_off;
    db->trans_tab_off = trans_off;
    mo_extract_plural_header(db);
    return db;
}

void micros_mo_free(struct micros_mo_db *db)
{
    if (db != NULL) {
        free(db->plural_expr);
        free(db->data);
        free(db);
    }
}

const char *micros_mo_lookup(
    const struct micros_mo_db *db,
    const char *key,
    size_t key_len,
    size_t *trans_len_out
)
{
    if (db == NULL || key == NULL || db->nstrings == 0U) {
        return NULL;
    }
    if (db->sorted) {
        uint32_t lo = 0;
        uint32_t hi = db->nstrings;

        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2U;
            uint32_t olen = mo_read_u32(db->data + (size_t)db->orig_tab_off + (size_t)mid * 8U, db->swapped);
            uint32_t ooff = mo_read_u32(db->data + (size_t)db->orig_tab_off + (size_t)mid * 8U + 4U, db->swapped);
            int cmp = mo_cmp_bytes(db->data + ooff, olen, (const uint8_t *)key, key_len);

            if (cmp == 0) {
                uint32_t tlen = mo_read_u32(db->data + (size_t)db->trans_tab_off + (size_t)mid * 8U, db->swapped);
                uint32_t toff = mo_read_u32(db->data + (size_t)db->trans_tab_off + (size_t)mid * 8U + 4U, db->swapped);

                if (trans_len_out != NULL) {
                    *trans_len_out = tlen;
                }
                return (const char *)(db->data + toff);
            }
            if (cmp < 0) {
                lo = mid + 1U;
            } else {
                hi = mid;
            }
        }
        return NULL;
    }
    for (uint32_t i = 0; i < db->nstrings; ++i) {
        uint32_t olen = mo_read_u32(db->data + (size_t)db->orig_tab_off + (size_t)i * 8U, db->swapped);
        uint32_t ooff = mo_read_u32(db->data + (size_t)db->orig_tab_off + (size_t)i * 8U + 4U, db->swapped);

        if (olen == key_len && (olen == 0U || memcmp(db->data + ooff, key, olen) == 0)) {
            uint32_t tlen = mo_read_u32(db->data + (size_t)db->trans_tab_off + (size_t)i * 8U, db->swapped);
            uint32_t toff = mo_read_u32(db->data + (size_t)db->trans_tab_off + (size_t)i * 8U + 4U, db->swapped);

            if (trans_len_out != NULL) {
                *trans_len_out = tlen;
            }
            return (const char *)(db->data + toff);
        }
    }
    return NULL;
}

/* ---- Recursive-descent C plural expression evaluator ---- */

struct pl_parser {
    const char *p;
    uint64_t n;
    unsigned int depth;
    bool err;
};

static void pl_ws(struct pl_parser *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t') {
        ++ps->p;
    }
}

static uint64_t pl_cond(struct pl_parser *ps);

static uint64_t pl_primary(struct pl_parser *ps)
{
    pl_ws(ps);
    if (ps->err) {
        return 0;
    }
    if (*ps->p == '(') {
        uint64_t v;

        if (ps->depth >= MO_PLURAL_DEPTH_MAX) {
            ps->err = true;
            return 0;
        }
        ++ps->p;
        ++ps->depth;
        v = pl_cond(ps);
        --ps->depth;
        pl_ws(ps);
        if (*ps->p != ')') {
            ps->err = true;
            return 0;
        }
        ++ps->p;
        return v;
    }
    if (*ps->p == 'n' && !isalnum((unsigned char)ps->p[1]) && ps->p[1] != '_') {
        ++ps->p;
        return ps->n;
    }
    if (isdigit((unsigned char)*ps->p)) {
        uint64_t v = 0;

        while (isdigit((unsigned char)*ps->p)) {
            uint64_t d = (uint64_t)(*ps->p - '0');

            if (v <= (UINT64_MAX - d) / 10U) {
                v = v * 10U + d;
            }
            ++ps->p;
        }
        return v;
    }
    ps->err = true;
    return 0;
}

static uint64_t pl_unary(struct pl_parser *ps)
{
    pl_ws(ps);
    if (ps->err) {
        return 0;
    }
    if (*ps->p == '!' || *ps->p == '+' || *ps->p == '-') {
        char op = *ps->p++;
        uint64_t v;

        if (ps->depth >= MO_PLURAL_DEPTH_MAX) {
            ps->err = true;
            return 0;
        }
        ++ps->depth;
        v = pl_unary(ps);
        --ps->depth;
        if (op == '!') return v == 0 ? 1U : 0U;
        if (op == '-') return UINT64_C(0) - v;
        return v;
    }
    return pl_primary(ps);
}

static uint64_t pl_mul(struct pl_parser *ps)
{
    uint64_t lhs = pl_unary(ps);

    while (!ps->err) {
        char op;
        uint64_t rhs;

        pl_ws(ps);
        if (*ps->p != '*' && *ps->p != '/' && *ps->p != '%') {
            break;
        }
        op = *ps->p++;
        rhs = pl_unary(ps);
        if (op == '*') lhs *= rhs;
        else if (op == '/') lhs = (rhs == 0U) ? 0U : (lhs / rhs);
        else lhs = (rhs == 0U) ? 0U : (lhs % rhs);
    }
    return lhs;
}

static uint64_t pl_add(struct pl_parser *ps)
{
    uint64_t lhs = pl_mul(ps);

    while (!ps->err) {
        char op;
        uint64_t rhs;

        pl_ws(ps);
        if (*ps->p != '+' && *ps->p != '-') {
            break;
        }
        op = *ps->p++;
        rhs = pl_mul(ps);
        if (op == '+') lhs += rhs;
        else lhs -= rhs;
    }
    return lhs;
}

static uint64_t pl_rel(struct pl_parser *ps)
{
    uint64_t lhs = pl_add(ps);

    while (!ps->err) {
        pl_ws(ps);
        if (ps->p[0] == '<' && ps->p[1] == '=') {
            ps->p += 2;
            lhs = (lhs <= pl_add(ps)) ? 1U : 0U;
        } else if (ps->p[0] == '>' && ps->p[1] == '=') {
            ps->p += 2;
            lhs = (lhs >= pl_add(ps)) ? 1U : 0U;
        } else if (ps->p[0] == '<') {
            ++ps->p;
            lhs = (lhs < pl_add(ps)) ? 1U : 0U;
        } else if (ps->p[0] == '>') {
            ++ps->p;
            lhs = (lhs > pl_add(ps)) ? 1U : 0U;
        } else {
            break;
        }
    }
    return lhs;
}

static uint64_t pl_eq(struct pl_parser *ps)
{
    uint64_t lhs = pl_rel(ps);

    while (!ps->err) {
        pl_ws(ps);
        if (ps->p[0] == '=' && ps->p[1] == '=') {
            ps->p += 2;
            lhs = (lhs == pl_rel(ps)) ? 1U : 0U;
        } else if (ps->p[0] == '!' && ps->p[1] == '=') {
            ps->p += 2;
            lhs = (lhs != pl_rel(ps)) ? 1U : 0U;
        } else {
            break;
        }
    }
    return lhs;
}

static uint64_t pl_and(struct pl_parser *ps)
{
    uint64_t lhs = pl_eq(ps);

    while (!ps->err) {
        uint64_t rhs;

        pl_ws(ps);
        if (!(ps->p[0] == '&' && ps->p[1] == '&')) {
            break;
        }
        ps->p += 2;
        rhs = pl_eq(ps);
        lhs = (lhs != 0U && rhs != 0U) ? 1U : 0U;
    }
    return lhs;
}

static uint64_t pl_or(struct pl_parser *ps)
{
    uint64_t lhs = pl_and(ps);

    while (!ps->err) {
        uint64_t rhs;

        pl_ws(ps);
        if (!(ps->p[0] == '|' && ps->p[1] == '|')) {
            break;
        }
        ps->p += 2;
        rhs = pl_and(ps);
        lhs = (lhs != 0U || rhs != 0U) ? 1U : 0U;
    }
    return lhs;
}

static uint64_t pl_cond(struct pl_parser *ps)
{
    uint64_t cond = pl_or(ps);

    pl_ws(ps);
    if (!ps->err && *ps->p == '?') {
        uint64_t tval;
        uint64_t fval;

        if (ps->depth >= MO_PLURAL_DEPTH_MAX) {
            ps->err = true;
            return 0;
        }
        ++ps->p;
        ++ps->depth;
        tval = pl_cond(ps);
        pl_ws(ps);
        if (*ps->p != ':') {
            --ps->depth;
            ps->err = true;
            return 0;
        }
        ++ps->p;
        fval = pl_cond(ps);
        --ps->depth;
        return cond != 0U ? tval : fval;
    }
    return cond;
}

uint64_t micros_mo_plural_eval(const char *expr, uint64_t n, bool *ok_out)
{
    struct pl_parser ps = {.p = expr, .n = n, .depth = 0, .err = false};
    uint64_t val;

    if (expr == NULL || expr[0] == '\0') {
        if (ok_out != NULL) *ok_out = true;
        return n != 1U ? 1U : 0U;
    }
    val = pl_cond(&ps);
    pl_ws(&ps);
    if (ps.err || (*ps.p != '\0' && *ps.p != ';')) {
        if (ok_out != NULL) *ok_out = false;
        return n != 1U ? 1U : 0U;
    }
    if (ok_out != NULL) *ok_out = true;
    return val;
}

const char *micros_mo_lookup_plural(
    const struct micros_mo_db *db,
    const char *msgid1,
    const char *msgid2,
    unsigned long n
)
{
    char sbuf[160];
    char *heap = NULL;
    char *key = sbuf;
    size_t l1;
    size_t l2;
    size_t klen;
    size_t tlen = 0;
    const char *trans;
    uint64_t idx;
    const char *cur;
    const char *end;

    if (db == NULL || msgid1 == NULL || msgid2 == NULL) {
        return NULL;
    }
    l1 = strlen(msgid1);
    l2 = strlen(msgid2);
    if (l1 > SIZE_MAX - l2 - 2U) {
        return NULL;
    }
    klen = l1 + 1U + l2;
    if (klen + 1U > sizeof(sbuf)) {
        heap = (char *)malloc(klen + 1U);
        if (heap == NULL) {
            return NULL;
        }
        key = heap;
    }
    memcpy(key, msgid1, l1);
    key[l1] = '\0';
    memcpy(key + l1 + 1U, msgid2, l2 + 1U);
    trans = micros_mo_lookup(db, key, klen, &tlen);
    free(heap);
    if (trans == NULL) {
        return NULL;
    }
    idx = micros_mo_plural_eval(db->plural_expr, (uint64_t)n, NULL);
    if (idx >= db->nplurals) {
        idx = 0U;
    }
    cur = trans;
    end = trans + tlen;
    for (uint64_t i = 0; i < idx; ++i) {
        const char *nul = (const char *)memchr(cur, '\0', (size_t)(end - cur));

        if (nul == NULL || nul + 1 > end) {
            return trans;
        }
        cur = nul + 1;
    }
    return cur;
}

/* ---- POSIX.1-2024 getsubopt() ---- */

int micros_getsubopt_core(
    char **optionp,
    char *const *keylistp,
    char **valuep
)
{
    char *start;
    char *comma;
    char *eq;
    size_t name_len;

    if (valuep != NULL) {
        *valuep = NULL;
    }
    if (optionp == NULL || *optionp == NULL || **optionp == '\0') {
        return -1;
    }
    start = *optionp;
    comma = strchr(start, ',');
    if (comma != NULL) {
        *comma = '\0';
        *optionp = comma + 1;
    } else {
        *optionp = start + strlen(start);
    }
    eq = strchr(start, '=');
    name_len = eq != NULL ? (size_t)(eq - start) : strlen(start);
    if (keylistp != NULL) {
        for (int i = 0; keylistp[i] != NULL; ++i) {
            if (strlen(keylistp[i]) == name_len && memcmp(keylistp[i], start, name_len) == 0) {
                if (valuep != NULL) {
                    *valuep = eq != NULL ? (eq + 1) : NULL;
                }
                return i;
            }
        }
    }
    if (valuep != NULL) {
        *valuep = start;
    }
    return -1;
}
