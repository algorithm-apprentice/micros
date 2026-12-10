#include "user/posix_lang_utils/lu_core.h"

#include <ctype.h>
#include <errno.h>
#include <libintl.h>
#include <limits.h>
#include <locale.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==================== Shared Dynamic Buffer & Helpers ==================== */

struct lm_buf {
    char *data;
    size_t len;
    size_t cap;
};

static void lm_buf_free(struct lm_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static bool lm_buf_reserve(struct lm_buf *b, size_t need)
{
    size_t ncap;
    char *nb;

    if (need + 1U <= b->cap) {
        return true;
    }
    ncap = b->cap == 0 ? 64U : b->cap * 2U;
    while (ncap < need + 1U) {
        if (ncap > SIZE_MAX / 2U) {
            return false;
        }
        ncap *= 2U;
    }
    nb = (char *)realloc(b->data, ncap);
    if (nb == NULL) {
        return false;
    }
    b->data = nb;
    b->cap = ncap;
    return true;
}

static bool lm_buf_push(struct lm_buf *b, char ch)
{
    if (!lm_buf_reserve(b, b->len + 1U)) {
        return false;
    }
    b->data[b->len++] = ch;
    b->data[b->len] = '\0';
    return true;
}

static bool lm_buf_append(struct lm_buf *b, const char *s, size_t n)
{
    if (!lm_buf_reserve(b, b->len + n)) {
        return false;
    }
    if (n > 0) {
        memcpy(b->data + b->len, s, n);
        b->len += n;
    }
    b->data[b->len] = '\0';
    return true;
}

static char *lm_dup_n(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1U);

    if (p != NULL) {
        if (n > 0) {
            memcpy(p, s, n);
        }
        p[n] = '\0';
    }
    return p;
}

static char *lm_dup(const char *s)
{
    return lm_dup_n(s, strlen(s));
}

static int lm_hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void lm_put_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static bool lm_write_escaped_str(FILE *fp, const char *s, size_t len)
{
    if (fputc('"', fp) == EOF) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        int rc = 0;

        if (c == '\\') rc = fputs("\\\\", fp);
        else if (c == '"') rc = fputs("\\\"", fp);
        else if (c == '\n') rc = fputs("\\n", fp);
        else if (c == '\t') rc = fputs("\\t", fp);
        else if (c == '\r') rc = fputs("\\r", fp);
        else if (c == '\b') rc = fputs("\\b", fp);
        else if (c == '\f') rc = fputs("\\f", fp);
        else if (c == '\v') rc = fputs("\\v", fp);
        else if (c < 0x20U || c == 0x7fU) rc = fprintf(fp, "\\%03o", (unsigned int)c);
        else rc = fputc((int)c, fp);
        if (rc == EOF || rc < 0) return false;
    }
    return fputc('"', fp) != EOF;
}

/* Parse a C string literal starting at *pp (pointing to '"') and append to out. */
static bool lm_parse_c_string(const char **pp, struct lm_buf *out)
{
    const char *p = *pp;

    if (*p != '"') {
        return false;
    }
    ++p;
    while (*p != '\0' && *p != '"') {
        if (*p == '\\' && p[1] != '\0') {
            char c = *++p;
            char out_ch = c;

            if (c == 'n') out_ch = '\n';
            else if (c == 't') out_ch = '\t';
            else if (c == 'r') out_ch = '\r';
            else if (c == 'b') out_ch = '\b';
            else if (c == 'f') out_ch = '\f';
            else if (c == 'v') out_ch = '\v';
            else if (c == 'a') out_ch = '\a';
            else if (c == '\\') out_ch = '\\';
            else if (c == '"') out_ch = '"';
            else if (c == '\'') out_ch = '\'';
            else if (c == '?') out_ch = '?';
            else if (c == 'x') {
                int h1 = lm_hex_val(p[1]);

                if (h1 >= 0) {
                    unsigned int v = (unsigned int)h1;
                    ++p;
                    int h2 = lm_hex_val(p[1]);

                    if (h2 >= 0) {
                        v = (v << 4) | (unsigned int)h2;
                        ++p;
                    }
                    out_ch = (char)(unsigned char)v;
                }
            } else if (c >= '0' && c <= '7') {
                unsigned int v = (unsigned int)(c - '0');

                for (int k = 0; k < 2 && p[1] >= '0' && p[1] <= '7'; ++k) {
                    v = (v << 3) | (unsigned int)(*++p - '0');
                }
                out_ch = (char)(unsigned char)(v & 0xffU);
            }
            if (!lm_buf_push(out, out_ch)) {
                return false;
            }
            ++p;
        } else {
            if (!lm_buf_push(out, *p++)) {
                return false;
            }
        }
    }
    if (*p != '"') {
        return false;
    }
    *pp = p + 1;
    return true;
}

/* ==================== gencat ==================== */

struct gc_entry {
    int set_id;
    int msg_id;
    char *text;
    size_t text_len;
};

struct gc_db {
    struct gc_entry *items;
    size_t count;
    size_t cap;
};

static void gc_db_free(struct gc_db *db)
{
    for (size_t i = 0; i < db->count; ++i) {
        free(db->items[i].text);
    }
    free(db->items);
    db->items = NULL;
    db->count = 0;
    db->cap = 0;
}

static bool gc_db_put(struct gc_db *db, int set_id, int msg_id, const char *s, size_t len)
{
    char *copy = lm_dup_n(s, len);

    if (copy == NULL) {
        return false;
    }
    for (size_t i = 0; i < db->count; ++i) {
        if (db->items[i].set_id == set_id && db->items[i].msg_id == msg_id) {
            free(db->items[i].text);
            db->items[i].text = copy;
            db->items[i].text_len = len;
            return true;
        }
    }
    if (db->count == db->cap) {
        size_t ncap = db->cap == 0 ? 16U : db->cap * 2U;
        struct gc_entry *ni = (struct gc_entry *)realloc(db->items, ncap * sizeof(*ni));

        if (ni == NULL) {
            free(copy);
            return false;
        }
        db->items = ni;
        db->cap = ncap;
    }
    db->items[db->count].set_id = set_id;
    db->items[db->count].msg_id = msg_id;
    db->items[db->count].text = copy;
    db->items[db->count].text_len = len;
    ++db->count;
    return true;
}

static void gc_db_del_msg(struct gc_db *db, int set_id, int msg_id)
{
    for (size_t i = 0; i < db->count; ++i) {
        if (db->items[i].set_id == set_id && db->items[i].msg_id == msg_id) {
            free(db->items[i].text);
            db->items[i] = db->items[db->count - 1U];
            --db->count;
            return;
        }
    }
}

static void gc_db_del_set(struct gc_db *db, int set_id)
{
    size_t i = 0;

    while (i < db->count) {
        if (db->items[i].set_id == set_id) {
            free(db->items[i].text);
            db->items[i] = db->items[db->count - 1U];
            --db->count;
        } else {
            ++i;
        }
    }
}

static int gc_cmp_entry(const void *a, const void *b)
{
    const struct gc_entry *ea = (const struct gc_entry *)a;
    const struct gc_entry *eb = (const struct gc_entry *)b;

    if (ea->set_id != eb->set_id) return ea->set_id < eb->set_id ? -1 : 1;
    if (ea->msg_id != eb->msg_id) return ea->msg_id < eb->msg_id ? -1 : 1;
    return 0;
}

static bool gc_unescape(const char *s, size_t n, struct lm_buf *out)
{
    out->len = 0;
    if (!lm_buf_reserve(out, n)) {
        return false;
    }
    out->data[0] = '\0';
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\\' && i + 1U < n) {
            char c = s[++i];
            char ch = c;

            if (c == 'n') ch = '\n';
            else if (c == 't') ch = '\t';
            else if (c == 'r') ch = '\r';
            else if (c == 'b') ch = '\b';
            else if (c == 'f') ch = '\f';
            else if (c == 'v') ch = '\v';
            else if (c == '\\') ch = '\\';
            else if (c >= '0' && c <= '7') {
                unsigned int v = (unsigned int)(c - '0');

                for (int k = 0; k < 2 && i + 1U < n && s[i + 1U] >= '0' && s[i + 1U] <= '7'; ++k) {
                    v = (v << 3) | (unsigned int)(s[++i] - '0');
                }
                ch = (char)(unsigned char)(v & 0xffU);
            }
            if (!lm_buf_push(out, ch)) return false;
        } else {
            if (!lm_buf_push(out, s[i])) return false;
        }
    }
    return true;
}

static bool gc_parse_stream(struct gc_db *db, FILE *fp)
{
    char *raw = NULL;
    size_t raw_cap = 0;
    size_t raw_len = 0;
    struct lm_buf line = {0};
    struct lm_buf unesc = {0};
    int cur_set = 1;
    char quote_ch = '\0';
    int r;

    while ((r = lu_read_line(fp, &raw, &raw_cap, &raw_len)) > 0) {
        line.len = 0;
        for (;;) {
            size_t len = raw_len;

            if (len > 0 && raw[len - 1U] == '\n') --len;
            if (len > 0 && raw[len - 1U] == '\r') --len;
            /* Check trailing unescaped backslash for line continuation */
            size_t bs = 0;
            while (bs < len && raw[len - 1U - bs] == '\\') {
                ++bs;
            }
            if ((bs & 1U) == 1U) {
                if (!lm_buf_append(&line, raw, len - 1U)) goto oom;
                r = lu_read_line(fp, &raw, &raw_cap, &raw_len);
                if (r < 0) goto oom;
                if (r == 0) break;
                continue;
            }
            if (!lm_buf_append(&line, raw, len)) goto oom;
            break;
        }
        const char *s = line.data != NULL ? line.data : "";
        size_t len = line.len;
        size_t pos = 0;

        while (pos < len && (s[pos] == ' ' || s[pos] == '\t')) {
            ++pos;
        }
        if (pos == len) {
            continue;
        }
        if (s[pos] == '$') {
            size_t kw = pos + 1U;

            if (kw == len || s[kw] == ' ' || s[kw] == '\t') {
                continue; /* comment */
            }
            if (kw + 3U <= len && memcmp(s + kw, "set", 3U) == 0
                && (kw + 3U == len || s[kw + 3U] == ' ' || s[kw + 3U] == '\t')) {
                size_t p = kw + 3U;
                int v = 0;
                bool any = false;

                while (p < len && (s[p] == ' ' || s[p] == '\t')) ++p;
                while (p < len && s[p] >= '0' && s[p] <= '9') {
                    any = true;
                    if (v < 1000000) v = v * 10 + (s[p] - '0');
                    ++p;
                }
                if (any && v > 0) cur_set = v;
            } else if (kw + 6U <= len && memcmp(s + kw, "delset", 6U) == 0
                       && (kw + 6U == len || s[kw + 6U] == ' ' || s[kw + 6U] == '\t')) {
                size_t p = kw + 6U;
                int v = 0;
                bool any = false;

                while (p < len && (s[p] == ' ' || s[p] == '\t')) ++p;
                while (p < len && s[p] >= '0' && s[p] <= '9') {
                    any = true;
                    if (v < 1000000) v = v * 10 + (s[p] - '0');
                    ++p;
                }
                if (any && v > 0) gc_db_del_set(db, v);
            } else if (kw + 5U <= len && memcmp(s + kw, "quote", 5U) == 0
                       && (kw + 5U == len || s[kw + 5U] == ' ' || s[kw + 5U] == '\t')) {
                size_t p = kw + 5U;

                while (p < len && (s[p] == ' ' || s[p] == '\t')) ++p;
                quote_ch = (p < len) ? s[p] : '\0';
            }
            continue;
        }
        if (isdigit((unsigned char)s[pos])) {
            size_t p = pos;
            int mid = 0;

            while (p < len && isdigit((unsigned char)s[p])) {
                if (mid < 1000000) mid = mid * 10 + (s[p] - '0');
                ++p;
            }
            if (mid <= 0) {
                continue;
            }
            if (p == len) {
                gc_db_del_msg(db, cur_set, mid);
                continue;
            }
            if (s[p] != ' ' && s[p] != '\t') {
                continue;
            }
            ++p;
            size_t end = len;
            if (quote_ch != '\0' && p < end && s[p] == quote_ch) {
                ++p;
                if (end > p && s[end - 1U] == quote_ch) {
                    --end;
                }
            }
            if (!gc_unescape(s + p, end - p, &unesc)) goto oom;
            if (!gc_db_put(db, cur_set, mid, unesc.data != NULL ? unesc.data : "", unesc.len)) {
                goto oom;
            }
        }
    }
    free(raw);
    lm_buf_free(&line);
    lm_buf_free(&unesc);
    return r >= 0;

oom:
    free(raw);
    lm_buf_free(&line);
    lm_buf_free(&unesc);
    return false;
}

int lu_cmd_gencat(int argc, char **argv)
{
    int i = 1;
    const char *catfile;
    struct gc_db db = {0};
    FILE *fp;
    int rc = 0;

    if (i < argc && strcmp(argv[i], "--") == 0) {
        ++i;
    }
    if (i + 1 >= argc) {
        (void)fprintf(stderr, "gencat: usage: gencat catfile msgfile...\n");
        return 1;
    }
    catfile = argv[i++];

    /* Merge existing catalog if present */
    if (strcmp(catfile, "-") != 0) {
        fp = fopen(catfile, "rb");
        if (fp != NULL) {
            bool ok = gc_parse_stream(&db, fp);
            (void)fclose(fp);
            if (!ok) {
                gc_db_free(&db);
                return 1;
            }
        }
    }

    for (; i < argc; ++i) {
        bool is_stdin = strcmp(argv[i], "-") == 0;
        fp = is_stdin ? stdin : fopen(argv[i], "rb");
        if (fp == NULL) {
            (void)fprintf(stderr, "gencat: cannot open %s\n", argv[i]);
            gc_db_free(&db);
            return 1;
        }
        bool ok = gc_parse_stream(&db, fp);
        if (!is_stdin) (void)fclose(fp);
        if (!ok) {
            gc_db_free(&db);
            return 1;
        }
    }

    if (db.count > 1U) {
        qsort(db.items, db.count, sizeof(db.items[0]), gc_cmp_entry);
    }

    {
        bool to_stdout = strcmp(catfile, "-") == 0;
        FILE *out = to_stdout ? stdout : fopen(catfile, "wb");
        int last_set = -1;

        if (out == NULL) {
            (void)fprintf(stderr, "gencat: cannot write %s\n", catfile);
            gc_db_free(&db);
            return 1;
        }
        if (fputs("$quote \"\n", out) == EOF) rc = 1;
        for (size_t k = 0; k < db.count && rc == 0; ++k) {
            if (db.items[k].set_id != last_set) {
                last_set = db.items[k].set_id;
                if (fprintf(out, "$set %d\n", last_set) < 0) {
                    rc = 1;
                    break;
                }
            }
            if (fprintf(out, "%d ", db.items[k].msg_id) < 0
                || !lm_write_escaped_str(out, db.items[k].text, db.items[k].text_len)
                || fputc('\n', out) == EOF) {
                rc = 1;
                break;
            }
        }
        if (fflush(out) != 0) rc = 1;
        if (!to_stdout && fclose(out) != 0) rc = 1;
    }
    gc_db_free(&db);
    return rc;
}

/* ==================== Shared .po Parser & msgfmt ==================== */

struct po_entry {
    char *orig;
    size_t orig_len;
    char *trans;
    size_t trans_len;
};

struct po_table {
    struct po_entry *items;
    size_t count;
    size_t cap;
};

static void po_table_free(struct po_table *t)
{
    for (size_t i = 0; i < t->count; ++i) {
        free(t->items[i].orig);
        free(t->items[i].trans);
    }
    free(t->items);
    t->items = NULL;
    t->count = 0;
    t->cap = 0;
}

static size_t po_primary_len(const char *s, size_t len)
{
    const char *nul = len > 0U ? (const char *)memchr(s, '\0', len) : NULL;

    return nul != NULL ? (size_t)(nul - s) : len;
}

static bool po_table_has(const struct po_table *t, const char *orig, size_t orig_len)
{
    size_t plen = po_primary_len(orig, orig_len);

    for (size_t i = 0; i < t->count; ++i) {
        size_t iplen = po_primary_len(t->items[i].orig, t->items[i].orig_len);

        if (iplen == plen && (plen == 0U || memcmp(t->items[i].orig, orig, plen) == 0)) {
            return true;
        }
    }
    return false;
}

static bool po_table_add(
    struct po_table *t,
    const char *orig,
    size_t orig_len,
    const char *trans,
    size_t trans_len
)
{
    char *oc = lm_dup_n(orig, orig_len);
    char *tc = lm_dup_n(trans, trans_len);

    if (oc == NULL || tc == NULL) {
        free(oc);
        free(tc);
        return false;
    }
    if (t->count == t->cap) {
        size_t ncap = t->cap == 0 ? 16U : t->cap * 2U;
        struct po_entry *ni = (struct po_entry *)realloc(t->items, ncap * sizeof(*ni));

        if (ni == NULL) {
            free(oc);
            free(tc);
            return false;
        }
        t->items = ni;
        t->cap = ncap;
    }
    t->items[t->count].orig = oc;
    t->items[t->count].orig_len = orig_len;
    t->items[t->count].trans = tc;
    t->items[t->count].trans_len = trans_len;
    ++t->count;
    return true;
}

static int po_cmp_entry(const void *a, const void *b)
{
    const struct po_entry *ea = (const struct po_entry *)a;
    const struct po_entry *eb = (const struct po_entry *)b;
    size_t la = po_primary_len(ea->orig, ea->orig_len);
    size_t lb = po_primary_len(eb->orig, eb->orig_len);
    size_t m = la < lb ? la : lb;
    int cmp = m > 0 ? memcmp(ea->orig, eb->orig, m) : 0;

    if (cmp != 0) return cmp;
    if (la < lb) return -1;
    if (la > lb) return 1;
    return 0;
}

enum {
    PO_MAX_PLURALS = 16,
    PO_FIELD_NONE = 0,
    PO_FIELD_CTX = 1,
    PO_FIELD_ID = 2,
    PO_FIELD_ID_PLURAL = 3,
    PO_FIELD_STR = 4,
    PO_FIELD_STR_N = 5,
};

struct po_block {
    bool active;
    bool has_ctx;
    bool has_id;
    bool has_plural;
    bool has_str;
    bool fuzzy;
    struct lm_buf ctx;
    struct lm_buf id;
    struct lm_buf id_plural;
    struct lm_buf str_forms[PO_MAX_PLURALS];
    size_t max_form;
    int cur_field;
    size_t cur_form;
};

static void po_block_reset(struct po_block *b)
{
    b->active = false;
    b->has_ctx = false;
    b->has_id = false;
    b->has_plural = false;
    b->has_str = false;
    b->fuzzy = false;
    b->ctx.len = 0;
    b->id.len = 0;
    b->id_plural.len = 0;
    for (size_t i = 0; i < PO_MAX_PLURALS; ++i) {
        b->str_forms[i].len = 0;
    }
    b->max_form = 0;
    b->cur_field = PO_FIELD_NONE;
    b->cur_form = 0;
}

static void po_block_free(struct po_block *b)
{
    lm_buf_free(&b->ctx);
    lm_buf_free(&b->id);
    lm_buf_free(&b->id_plural);
    for (size_t i = 0; i < PO_MAX_PLURALS; ++i) {
        lm_buf_free(&b->str_forms[i]);
    }
}

static bool po_block_flush(
    struct po_block *b,
    struct po_table *tab,
    bool use_fuzzy,
    bool keep_untranslated,
    bool error_on_dup
)
{
    struct lm_buf key = {0};
    struct lm_buf val = {0};
    bool ok = true;

    if (!b->has_id) {
        po_block_reset(b);
        return true;
    }
    bool is_header = (!b->has_ctx && !b->has_plural && b->id.len == 0);
    if (b->fuzzy && !use_fuzzy && !is_header) {
        po_block_reset(b);
        return true;
    }
    if (!keep_untranslated && !is_header) {
        bool any_nonempty = false;

        if (b->has_plural) {
            for (size_t i = 0; i <= b->max_form && i < PO_MAX_PLURALS; ++i) {
                if (b->str_forms[i].len > 0) {
                    any_nonempty = true;
                    break;
                }
            }
        } else {
            any_nonempty = b->has_str && b->str_forms[0].len > 0;
        }
        if (!any_nonempty) {
            po_block_reset(b);
            return true;
        }
    }
    if (b->has_ctx) {
        if (!lm_buf_append(&key, b->ctx.data != NULL ? b->ctx.data : "", b->ctx.len)
            || !lm_buf_push(&key, '\x04')) {
            ok = false;
            goto done;
        }
    }
    if (!lm_buf_append(&key, b->id.data != NULL ? b->id.data : "", b->id.len)) {
        ok = false;
        goto done;
    }
    if (b->has_plural) {
        if (!lm_buf_push(&key, '\0')
            || !lm_buf_append(
                &key,
                b->id_plural.data != NULL ? b->id_plural.data : "",
                b->id_plural.len
            )) {
            ok = false;
            goto done;
        }
    }
    if (b->has_plural) {
        for (size_t i = 0; i <= b->max_form && i < PO_MAX_PLURALS; ++i) {
            if (i > 0 && !lm_buf_push(&val, '\0')) {
                ok = false;
                goto done;
            }
            if (!lm_buf_append(
                    &val,
                    b->str_forms[i].data != NULL ? b->str_forms[i].data : "",
                    b->str_forms[i].len
                )) {
                ok = false;
                goto done;
            }
        }
    } else if (!lm_buf_append(
                   &val,
                   b->str_forms[0].data != NULL ? b->str_forms[0].data : "",
                   b->str_forms[0].len
               )) {
        ok = false;
        goto done;
    }

    if (po_table_has(tab, key.data != NULL ? key.data : "", key.len)) {
        if (error_on_dup) {
            (void)fprintf(stderr, "msgfmt: duplicate message definition\n");
            ok = false;
            goto done;
        }
    } else if (!po_table_add(
                   tab,
                   key.data != NULL ? key.data : "",
                   key.len,
                   val.data != NULL ? val.data : "",
                   val.len
               )) {
        ok = false;
        goto done;
    }

done:
    lm_buf_free(&key);
    lm_buf_free(&val);
    po_block_reset(b);
    return ok;
}

static bool po_parse_stream(
    FILE *fp,
    struct po_table *tab,
    bool use_fuzzy,
    bool keep_untranslated,
    bool error_on_dup,
    char **domain_out
)
{
    char *line = NULL;
    size_t cap = 0;
    size_t len = 0;
    struct po_block *blk = (struct po_block *)calloc(1U, sizeof(*blk));
    bool ok = true;
    int r;

    if (blk == NULL) {
        return false;
    }
    while ((r = lu_read_line(fp, &line, &cap, &len)) > 0) {
        const char *p = line;

        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0' || *p == '\n' || *p == '\r') {
            if (blk->has_id) {
                if (!po_block_flush(blk, tab, use_fuzzy, keep_untranslated, error_on_dup)) {
                    ok = false;
                    break;
                }
            } else {
                po_block_reset(blk);
            }
            continue;
        }
        if (*p == '#') {
            if (blk->has_id) {
                if (!po_block_flush(blk, tab, use_fuzzy, keep_untranslated, error_on_dup)) {
                    ok = false;
                    break;
                }
            }
            if (p[1] == ',' && strstr(p + 2, "fuzzy") != NULL) {
                blk->fuzzy = true;
            }
            continue;
        }
        if (strncmp(p, "domain", 6) == 0 && (p[6] == ' ' || p[6] == '\t')) {
            struct lm_buf dom = {0};
            const char *q = p + 6;

            if (blk->has_id) {
                if (!po_block_flush(blk, tab, use_fuzzy, keep_untranslated, error_on_dup)) {
                    ok = false;
                    break;
                }
            }
            while (*q == ' ' || *q == '\t') ++q;
            if (!lm_parse_c_string(&q, &dom)) {
                lm_buf_free(&dom);
                ok = false;
                break;
            }
            if (domain_out != NULL && dom.len > 0) {
                free(*domain_out);
                *domain_out = lm_dup_n(dom.data, dom.len);
                if (*domain_out == NULL) {
                    lm_buf_free(&dom);
                    ok = false;
                    break;
                }
            }
            lm_buf_free(&dom);
            continue;
        }
        if (strncmp(p, "msgctxt", 7) == 0 && (p[7] == ' ' || p[7] == '\t' || p[7] == '"')) {
            if (blk->has_id) {
                if (!po_block_flush(blk, tab, use_fuzzy, keep_untranslated, error_on_dup)) {
                    ok = false;
                    break;
                }
            }
            p += 7;
            while (*p == ' ' || *p == '\t') ++p;
            blk->has_ctx = true;
            blk->ctx.len = 0;
            blk->cur_field = PO_FIELD_CTX;
            if (!lm_parse_c_string(&p, &blk->ctx)) {
                ok = false;
                break;
            }
            continue;
        }
        if (strncmp(p, "msgid_plural", 12) == 0 && (p[12] == ' ' || p[12] == '\t' || p[12] == '"')) {
            p += 12;
            while (*p == ' ' || *p == '\t') ++p;
            blk->has_plural = true;
            blk->id_plural.len = 0;
            blk->cur_field = PO_FIELD_ID_PLURAL;
            if (!lm_parse_c_string(&p, &blk->id_plural)) {
                ok = false;
                break;
            }
            continue;
        }
        if (strncmp(p, "msgid", 5) == 0 && (p[5] == ' ' || p[5] == '\t' || p[5] == '"')) {
            if (blk->has_id) {
                if (!po_block_flush(blk, tab, use_fuzzy, keep_untranslated, error_on_dup)) {
                    ok = false;
                    break;
                }
            }
            p += 5;
            while (*p == ' ' || *p == '\t') ++p;
            blk->has_id = true;
            blk->id.len = 0;
            blk->cur_field = PO_FIELD_ID;
            if (!lm_parse_c_string(&p, &blk->id)) {
                ok = false;
                break;
            }
            continue;
        }
        if (strncmp(p, "msgstr", 6) == 0) {
            p += 6;
            if (*p == '[') {
                char *end = NULL;
                unsigned long idx = strtoul(p + 1, &end, 10);

                if (end == p + 1 || *end != ']' || idx >= PO_MAX_PLURALS) {
                    ok = false;
                    break;
                }
                p = end + 1;
                while (*p == ' ' || *p == '\t') ++p;
                blk->has_str = true;
                blk->cur_field = PO_FIELD_STR_N;
                blk->cur_form = (size_t)idx;
                if (blk->cur_form > blk->max_form) {
                    blk->max_form = blk->cur_form;
                }
                blk->str_forms[blk->cur_form].len = 0;
                if (!lm_parse_c_string(&p, &blk->str_forms[blk->cur_form])) {
                    ok = false;
                    break;
                }
                continue;
            }
            if (*p == ' ' || *p == '\t' || *p == '"') {
                while (*p == ' ' || *p == '\t') ++p;
                blk->has_str = true;
                blk->cur_field = PO_FIELD_STR;
                blk->cur_form = 0;
                blk->str_forms[0].len = 0;
                if (!lm_parse_c_string(&p, &blk->str_forms[0])) {
                    ok = false;
                    break;
                }
                continue;
            }
        }
        if (*p == '"') {
            struct lm_buf *dst = NULL;

            if (blk->cur_field == PO_FIELD_CTX) dst = &blk->ctx;
            else if (blk->cur_field == PO_FIELD_ID) dst = &blk->id;
            else if (blk->cur_field == PO_FIELD_ID_PLURAL) dst = &blk->id_plural;
            else if (blk->cur_field == PO_FIELD_STR) dst = &blk->str_forms[0];
            else if (blk->cur_field == PO_FIELD_STR_N) dst = &blk->str_forms[blk->cur_form];
            if (dst == NULL || !lm_parse_c_string(&p, dst)) {
                ok = false;
                break;
            }
            continue;
        }
        ok = false;
        break;
    }
    if (ok && r < 0) ok = false;
    if (ok && blk->has_id) {
        if (!po_block_flush(blk, tab, use_fuzzy, keep_untranslated, error_on_dup)) {
            ok = false;
        }
    }
    po_block_free(blk);
    free(blk);
    free(line);
    return ok;
}

static FILE *mf_open_input(const char *path, const char *const *dirs, size_t ndirs)
{
    FILE *fp = fopen(path, "rb");

    if (fp != NULL || path[0] == '/') {
        return fp;
    }
    for (size_t i = 0; i < ndirs; ++i) {
        size_t need = strlen(dirs[i]) + strlen(path) + 2U;
        char *full = (char *)malloc(need);

        if (full == NULL) return NULL;
        (void)snprintf(full, need, "%s/%s", dirs[i], path);
        fp = fopen(full, "rb");
        free(full);
        if (fp != NULL) return fp;
    }
    return NULL;
}

static bool mf_write_mo(FILE *fp, const struct po_table *tab)
{
    uint8_t hdr[28];
    uint32_t n = (uint32_t)tab->count;
    uint32_t orig_tab_off = 28U;
    uint32_t trans_tab_off = orig_tab_off + n * 8U;
    uint32_t data_off = trans_tab_off + n * 8U;
    uint32_t cur_off = data_off;

    lm_put_u32_le(hdr + 0, UINT32_C(0x950412de));
    lm_put_u32_le(hdr + 4, 0U);
    lm_put_u32_le(hdr + 8, n);
    lm_put_u32_le(hdr + 12, orig_tab_off);
    lm_put_u32_le(hdr + 16, trans_tab_off);
    lm_put_u32_le(hdr + 20, 0U);
    lm_put_u32_le(hdr + 24, 0U);
    if (fwrite(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) return false;

    for (size_t i = 0; i < tab->count; ++i) {
        uint8_t desc[8];

        lm_put_u32_le(desc + 0, (uint32_t)tab->items[i].orig_len);
        lm_put_u32_le(desc + 4, cur_off);
        if (fwrite(desc, 1, 8, fp) != 8) return false;
        cur_off += (uint32_t)tab->items[i].orig_len + 1U;
    }
    for (size_t i = 0; i < tab->count; ++i) {
        uint8_t desc[8];

        lm_put_u32_le(desc + 0, (uint32_t)tab->items[i].trans_len);
        lm_put_u32_le(desc + 4, cur_off);
        if (fwrite(desc, 1, 8, fp) != 8) return false;
        cur_off += (uint32_t)tab->items[i].trans_len + 1U;
    }
    for (size_t i = 0; i < tab->count; ++i) {
        if (tab->items[i].orig_len > 0
            && fwrite(tab->items[i].orig, 1, tab->items[i].orig_len, fp) != tab->items[i].orig_len) {
            return false;
        }
        if (fputc('\0', fp) == EOF) return false;
    }
    for (size_t i = 0; i < tab->count; ++i) {
        if (tab->items[i].trans_len > 0
            && fwrite(tab->items[i].trans, 1, tab->items[i].trans_len, fp) != tab->items[i].trans_len) {
            return false;
        }
        if (fputc('\0', fp) == EOF) return false;
    }
    return fflush(fp) == 0;
}

int lu_cmd_msgfmt(int argc, char **argv)
{
    const char *out_path = NULL;
    const char *dirs[16];
    size_t ndirs = 0;
    bool verbose = false;
    bool use_fuzzy = false;
    int i = 1;
    struct po_table tab = {0};
    char *po_domain = NULL;
    char *default_out = NULL;
    int rc = 0;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (argv[i][1] == '-') {
            if (strncmp(argv[i], "--output-file=", 14) == 0) {
                out_path = argv[i++] + 14;
            } else if (strcmp(argv[i], "--verbose") == 0) {
                verbose = true;
                ++i;
            } else if (strcmp(argv[i], "--use-fuzzy") == 0) {
                use_fuzzy = true;
                ++i;
            } else if (strcmp(argv[i], "--check") == 0 || strcmp(argv[i], "--strict") == 0) {
                ++i;
            } else {
                (void)fprintf(stderr, "msgfmt: unknown option %s\n", argv[i]);
                return 1;
            }
            continue;
        }
        const char *p = argv[i] + 1;

        while (*p != '\0') {
            char opt = *p++;

            if (opt == 'v') {
                verbose = true;
            } else if (opt == 'f') {
                use_fuzzy = true;
            } else if (opt == 'c') {
                /* accepted */
            } else if (opt == 'o') {
                if (*p != '\0') {
                    out_path = p;
                } else {
                    if (++i >= argc) return 1;
                    out_path = argv[i];
                }
                break;
            } else if (opt == 'D') {
                const char *d;

                if (*p != '\0') {
                    d = p;
                } else {
                    if (++i >= argc) return 1;
                    d = argv[i];
                }
                if (ndirs < 16U) dirs[ndirs++] = d;
                break;
            } else {
                (void)fprintf(stderr, "msgfmt: unknown option -%c\n", opt);
                return 1;
            }
        }
        ++i;
    }
    if (i >= argc) {
        (void)fprintf(stderr, "msgfmt: no input file\n");
        return 1;
    }

    for (; i < argc; ++i) {
        bool is_stdin = strcmp(argv[i], "-") == 0;
        FILE *fp = is_stdin ? stdin : mf_open_input(argv[i], dirs, ndirs);

        if (fp == NULL) {
            (void)fprintf(stderr, "msgfmt: cannot open %s\n", argv[i]);
            rc = 1;
            break;
        }
        bool ok = po_parse_stream(fp, &tab, use_fuzzy, false, true, &po_domain);
        if (!is_stdin) (void)fclose(fp);
        if (!ok) {
            rc = 1;
            break;
        }
    }

    if (rc == 0) {
        if (tab.count > 1U) {
            qsort(tab.items, tab.count, sizeof(tab.items[0]), po_cmp_entry);
        }
        if (out_path == NULL) {
            const char *dom = po_domain != NULL ? po_domain : "messages";
            size_t need = strlen(dom) + 4U;

            default_out = (char *)malloc(need);
            if (default_out == NULL) {
                rc = 1;
            } else {
                (void)snprintf(default_out, need, "%s.mo", dom);
                out_path = default_out;
            }
        }
        if (rc == 0 && strcmp(out_path, "/dev/null") != 0) {
            bool to_stdout = strcmp(out_path, "-") == 0;
            FILE *out = to_stdout ? stdout : fopen(out_path, "wb");

            if (out == NULL) {
                (void)fprintf(stderr, "msgfmt: cannot write %s\n", out_path);
                rc = 1;
            } else {
                if (!mf_write_mo(out, &tab)) rc = 1;
                if (!to_stdout && fclose(out) != 0) rc = 1;
            }
        }
        if (rc == 0 && verbose) {
            size_t nmsg = tab.count;

            if (nmsg > 0 && tab.items[0].orig_len == 0) --nmsg;
            (void)fprintf(stderr, "%zu translated messages.\n", nmsg);
        }
    }

    free(default_out);
    free(po_domain);
    po_table_free(&tab);
    return rc;
}

/* ==================== xgettext ==================== */

struct xg_kw {
    char *name;
    int ctx_arg;
    int sing_arg;
    int plur_arg;
};

struct xg_item {
    char *ctx;
    char *id;
    char *id_plural;
    char *locs;
    char *comment;
    char *msgstr;
};

struct xg_state {
    struct xg_kw *kws;
    size_t kw_count;
    size_t kw_cap;
    struct xg_item *items;
    size_t item_count;
    size_t item_cap;
    struct po_table exclude;
    bool extract_all;
    bool add_locs;
    bool copy_comments;
    const char *comment_tag;
    const char *prefix;
    const char *suffix;
};

static void xg_state_free(struct xg_state *st)
{
    for (size_t i = 0; i < st->kw_count; ++i) {
        free(st->kws[i].name);
    }
    free(st->kws);
    for (size_t i = 0; i < st->item_count; ++i) {
        free(st->items[i].ctx);
        free(st->items[i].id);
        free(st->items[i].id_plural);
        free(st->items[i].locs);
        free(st->items[i].comment);
        free(st->items[i].msgstr);
    }
    free(st->items);
    po_table_free(&st->exclude);
}

static bool xg_add_kw(struct xg_state *st, const char *spec)
{
    const char *colon = strchr(spec, ':');
    size_t nlen = colon != NULL ? (size_t)(colon - spec) : strlen(spec);
    int ctx_arg = 0;
    int sing_arg = 1;
    int plur_arg = 0;

    if (nlen == 0) {
        return false;
    }
    if (colon != NULL) {
        const char *p = colon + 1;
        int pos_args[3] = {0, 0, 0};
        int npos = 0;

        sing_arg = 0;
        while (*p != '\0') {
            char *end = NULL;
            long v = strtol(p, &end, 10);

            if (end == p || v <= 0 || v > 32) return false;
            if (*end == 'c') {
                ctx_arg = (int)v;
                ++end;
            } else if (npos < 3) {
                pos_args[npos++] = (int)v;
            }
            if (*end == ',') {
                p = end + 1;
            } else if (*end == '\0') {
                break;
            } else {
                return false;
            }
        }
        if (npos >= 1) sing_arg = pos_args[0];
        if (npos >= 2) plur_arg = pos_args[1];
        if (sing_arg == 0) return false;
    }

    if (st->kw_count == st->kw_cap) {
        size_t ncap = st->kw_cap == 0 ? 16U : st->kw_cap * 2U;
        struct xg_kw *nk = (struct xg_kw *)realloc(st->kws, ncap * sizeof(*nk));

        if (nk == NULL) return false;
        st->kws = nk;
        st->kw_cap = ncap;
    }
    st->kws[st->kw_count].name = lm_dup_n(spec, nlen);
    if (st->kws[st->kw_count].name == NULL) return false;
    st->kws[st->kw_count].ctx_arg = ctx_arg;
    st->kws[st->kw_count].sing_arg = sing_arg;
    st->kws[st->kw_count].plur_arg = plur_arg;
    ++st->kw_count;
    return true;
}

static bool xg_add_defaults(struct xg_state *st)
{
    static const char *const defs[] = {
        "gettext:1", "dgettext:2", "dcgettext:2",
        "ngettext:1,2", "dngettext:2,3", "dcngettext:2,3",
        "gettext_l:1", "dgettext_l:2", "dcgettext_l:2",
        "ngettext_l:1,2", "dngettext_l:2,3", "dcngettext_l:2,3",
    };

    for (size_t i = 0; i < sizeof(defs) / sizeof(defs[0]); ++i) {
        if (!xg_add_kw(st, defs[i])) return false;
    }
    return true;
}

static const struct xg_kw *xg_find_kw(const struct xg_state *st, const char *name, size_t nlen)
{
    for (size_t i = 0; i < st->kw_count; ++i) {
        if (strlen(st->kws[i].name) == nlen && memcmp(st->kws[i].name, name, nlen) == 0) {
            return &st->kws[i];
        }
    }
    return NULL;
}

static bool xg_is_excluded(const struct xg_state *st, const char *ctx, const char *id)
{
    struct lm_buf key = {0};
    bool res = false;

    if (st->exclude.count == 0) return false;
    if (ctx != NULL) {
        if (!lm_buf_append(&key, ctx, strlen(ctx)) || !lm_buf_push(&key, '\x04')) {
            lm_buf_free(&key);
            return false;
        }
    }
    if (lm_buf_append(&key, id, strlen(id))) {
        res = po_table_has(&st->exclude, key.data != NULL ? key.data : "", key.len);
    }
    lm_buf_free(&key);
    return res;
}

static bool xg_record(
    struct xg_state *st,
    const char *ctx,
    const char *id,
    const char *id_plural,
    const char *file,
    size_t line,
    const char *comment,
    const char *existing_msgstr
)
{
    if (id == NULL || xg_is_excluded(st, ctx, id)) {
        return true;
    }
    char loc_buf[128];
    loc_buf[0] = '\0';
    if (st->add_locs && file != NULL && line > 0) {
        (void)snprintf(loc_buf, sizeof(loc_buf), "%s:%zu", file, line);
    }

    for (size_t i = 0; i < st->item_count; ++i) {
        bool ctx_eq = (ctx == NULL && st->items[i].ctx == NULL)
            || (ctx != NULL && st->items[i].ctx != NULL && strcmp(ctx, st->items[i].ctx) == 0);

        if (ctx_eq && strcmp(st->items[i].id, id) == 0) {
            if (id_plural != NULL && st->items[i].id_plural == NULL) {
                st->items[i].id_plural = lm_dup(id_plural);
                if (st->items[i].id_plural == NULL) return false;
            }
            if (loc_buf[0] != '\0') {
                size_t old_len = st->items[i].locs != NULL ? strlen(st->items[i].locs) : 0;
                size_t add_len = strlen(loc_buf);
                char *nl = (char *)realloc(st->items[i].locs, old_len + add_len + 2U);

                if (nl == NULL) return false;
                if (old_len > 0) nl[old_len++] = ' ';
                memcpy(nl + old_len, loc_buf, add_len + 1U);
                st->items[i].locs = nl;
            }
            if (comment != NULL && st->items[i].comment == NULL) {
                st->items[i].comment = lm_dup(comment);
                if (st->items[i].comment == NULL) return false;
            }
            return true;
        }
    }

    if (st->item_count == st->item_cap) {
        size_t ncap = st->item_cap == 0 ? 16U : st->item_cap * 2U;
        struct xg_item *ni = (struct xg_item *)realloc(st->items, ncap * sizeof(*ni));

        if (ni == NULL) return false;
        st->items = ni;
        st->item_cap = ncap;
    }
    {
        struct xg_item *it = &st->items[st->item_count];

        memset(it, 0, sizeof(*it));
        it->id = lm_dup(id);
        if (it->id == NULL) return false;
        if (ctx != NULL) {
            it->ctx = lm_dup(ctx);
            if (it->ctx == NULL) { free(it->id); return false; }
        }
        if (id_plural != NULL) {
            it->id_plural = lm_dup(id_plural);
            if (it->id_plural == NULL) { free(it->ctx); free(it->id); return false; }
        }
        if (loc_buf[0] != '\0') {
            it->locs = lm_dup(loc_buf);
            if (it->locs == NULL) {
                free(it->id_plural); free(it->ctx); free(it->id);
                return false;
            }
        }
        if (comment != NULL) {
            it->comment = lm_dup(comment);
            if (it->comment == NULL) {
                free(it->locs); free(it->id_plural); free(it->ctx); free(it->id);
                return false;
            }
        }
        if (existing_msgstr != NULL) {
            it->msgstr = lm_dup(existing_msgstr);
            if (it->msgstr == NULL) {
                free(it->comment); free(it->locs); free(it->id_plural); free(it->ctx); free(it->id);
                return false;
            }
        }
        ++st->item_count;
    }
    return true;
}

static bool xg_read_file(FILE *fp, struct lm_buf *out)
{
    char chunk[256];
    size_t n;

    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (!lm_buf_append(out, chunk, n)) return false;
    }
    return !ferror(fp);
}

static void xg_skip_ws_and_comments(
    const char *src,
    size_t len,
    size_t *pos,
    size_t *line,
    struct lm_buf *last_comment,
    size_t *comment_line
)
{
    while (*pos < len) {
        char c = src[*pos];

        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            ++(*pos);
        } else if (c == '\n') {
            ++(*pos);
            ++(*line);
        } else if (c == '/' && *pos + 1U < len && src[*pos + 1U] == '/') {
            size_t start = *pos + 2U;
            size_t end;

            *pos += 2U;
            while (*pos < len && src[*pos] != '\n') ++(*pos);
            end = *pos;
            while (start < end && (src[start] == ' ' || src[start] == '\t')) ++start;
            while (end > start && (src[end - 1U] == ' ' || src[end - 1U] == '\t' || src[end - 1U] == '\r')) --end;
            if (last_comment != NULL) {
                last_comment->len = 0;
                (void)lm_buf_append(last_comment, src + start, end - start);
                if (comment_line != NULL) *comment_line = *line;
            }
        } else if (c == '/' && *pos + 1U < len && src[*pos + 1U] == '*') {
            size_t start = *pos + 2U;
            size_t end;

            *pos += 2U;
            while (*pos + 1U < len && !(src[*pos] == '*' && src[*pos + 1U] == '/')) {
                if (src[*pos] == '\n') ++(*line);
                ++(*pos);
            }
            end = *pos;
            if (*pos + 1U < len) *pos += 2U;
            while (start < end && (src[start] == ' ' || src[start] == '\t' || src[start] == '\n')) ++start;
            while (end > start && (src[end - 1U] == ' ' || src[end - 1U] == '\t' || src[end - 1U] == '\n' || src[end - 1U] == '\r')) --end;
            if (last_comment != NULL) {
                last_comment->len = 0;
                (void)lm_buf_append(last_comment, src + start, end - start);
                if (comment_line != NULL) *comment_line = *line;
            }
        } else {
            break;
        }
    }
}

/* Parse one or more adjacent C string literals at *pos */
static bool xg_parse_str_concat(
    const char *src,
    size_t len,
    size_t *pos,
    size_t *line,
    struct lm_buf *out
)
{
    bool any = false;

    out->len = 0;
    if (!lm_buf_reserve(out, 16U)) return false;
    out->data[0] = '\0';
    for (;;) {
        size_t save_p = *pos;
        size_t save_l = *line;

        if (any) {
            xg_skip_ws_and_comments(src, len, pos, line, NULL, NULL);
        }
        if (*pos >= len || src[*pos] != '"') {
            if (any) {
                *pos = save_p;
                *line = save_l;
            }
            return any;
        }
        const char *p = src + *pos;
        const char *start = p;

        if (!lm_parse_c_string(&p, out)) {
            return false;
        }
        for (const char *q = start; q < p; ++q) {
            if (*q == '\n') ++(*line);
        }
        *pos = (size_t)(p - src);
        any = true;
    }
}

static bool xg_scan_c(struct xg_state *st, const char *file, const char *src, size_t len)
{
    size_t pos = 0;
    size_t line = 1;
    struct lm_buf last_cmt = {0};
    size_t cmt_line = 0;
    bool ok = true;

    while (pos < len) {
        xg_skip_ws_and_comments(src, len, &pos, &line, &last_cmt, &cmt_line);
        if (pos >= len) break;
        char c = src[pos];

        /* Skip #include lines so header paths are not extracted */
        if (c == '#') {
            size_t p = pos + 1U;

            while (p < len && (src[p] == ' ' || src[p] == '\t')) ++p;
            if (p + 7U <= len && memcmp(src + p, "include", 7U) == 0) {
                while (pos < len && src[pos] != '\n') ++pos;
                continue;
            }
            ++pos;
            continue;
        }
        /* Skip char literal */
        if (c == '\'') {
            ++pos;
            while (pos < len && src[pos] != '\'') {
                if (src[pos] == '\\' && pos + 1U < len) ++pos;
                if (src[pos] == '\n') ++line;
                ++pos;
            }
            if (pos < len) ++pos;
            continue;
        }
        /* Standalone string literal (for -a) */
        if (c == '"') {
            size_t sline = line;
            struct lm_buf lit = {0};

            if (!xg_parse_str_concat(src, len, &pos, &line, &lit)) {
                lm_buf_free(&lit);
                ++pos;
                continue;
            }
            if (st->extract_all) {
                const char *cmt = NULL;
                if (st->copy_comments && last_cmt.len > 0 && cmt_line + 1U >= sline) {
                    if (st->comment_tag == NULL || st->comment_tag[0] == '\0'
                        || strncmp(last_cmt.data, st->comment_tag, strlen(st->comment_tag)) == 0) {
                        cmt = last_cmt.data;
                    }
                }
                if (!xg_record(st, NULL, lit.data, NULL, file, sline, cmt, NULL)) {
                    lm_buf_free(&lit);
                    ok = false;
                    break;
                }
            }
            lm_buf_free(&lit);
            continue;
        }
        /* Identifier */
        if (isalpha((unsigned char)c) || c == '_') {
            size_t id_start = pos;
            size_t id_line = line;

            while (pos < len && (isalnum((unsigned char)src[pos]) || src[pos] == '_')) {
                ++pos;
            }
            const struct xg_kw *kw = xg_find_kw(st, src + id_start, pos - id_start);

            if (kw == NULL) {
                continue;
            }
            size_t save_p = pos;
            size_t save_l = line;

            xg_skip_ws_and_comments(src, len, &pos, &line, NULL, NULL);
            if (pos >= len || src[pos] != '(') {
                pos = save_p;
                line = save_l;
                continue;
            }
            ++pos; /* consume '(' */
            int arg_idx = 1;
            int depth = 1;
            bool arg_has_str = false;
            bool arg_pure_str = true;
            struct lm_buf cur_str = {0};
            char *ctx_val = NULL;
            char *sing_val = NULL;
            char *plur_val = NULL;

            while (pos < len && depth > 0) {
                xg_skip_ws_and_comments(src, len, &pos, &line, NULL, NULL);
                if (pos >= len) break;
                char ch = src[pos];

                if (depth == 1 && (ch == ',' || ch == ')')) {
                    if (arg_has_str && arg_pure_str) {
                        if (arg_idx == kw->ctx_arg && ctx_val == NULL) {
                            ctx_val = lm_dup(cur_str.data != NULL ? cur_str.data : "");
                        } else if (arg_idx == kw->sing_arg && sing_val == NULL) {
                            sing_val = lm_dup(cur_str.data != NULL ? cur_str.data : "");
                        } else if (arg_idx == kw->plur_arg && plur_val == NULL) {
                            plur_val = lm_dup(cur_str.data != NULL ? cur_str.data : "");
                        }
                    }
                    cur_str.len = 0;
                    arg_has_str = false;
                    arg_pure_str = true;
                    ++pos;
                    if (ch == ',') {
                        ++arg_idx;
                    } else {
                        --depth;
                    }
                    continue;
                }
                if (ch == '(' || ch == '[' || ch == '{') {
                    arg_pure_str = false;
                    ++depth;
                    ++pos;
                } else if (ch == ')' || ch == ']' || ch == '}') {
                    arg_pure_str = false;
                    --depth;
                    ++pos;
                } else if (ch == '"') {
                    if (depth == 1 && !arg_has_str && arg_pure_str) {
                        if (xg_parse_str_concat(src, len, &pos, &line, &cur_str)) {
                            arg_has_str = true;
                        } else {
                            ++pos;
                        }
                    } else {
                        struct lm_buf tmp = {0};

                        arg_pure_str = false;
                        if (xg_parse_str_concat(src, len, &pos, &line, &tmp)) {
                            if (st->extract_all) {
                                (void)xg_record(st, NULL, tmp.data, NULL, file, line, NULL, NULL);
                            }
                        } else {
                            ++pos;
                        }
                        lm_buf_free(&tmp);
                    }
                } else if (ch == '\'') {
                    arg_pure_str = false;
                    ++pos;
                    while (pos < len && src[pos] != '\'') {
                        if (src[pos] == '\\' && pos + 1U < len) ++pos;
                        if (src[pos] == '\n') ++line;
                        ++pos;
                    }
                    if (pos < len) ++pos;
                } else {
                    arg_pure_str = false;
                    ++pos;
                }
            }
            lm_buf_free(&cur_str);
            if (sing_val != NULL) {
                const char *cmt = NULL;

                if (st->copy_comments && last_cmt.len > 0 && cmt_line + 1U >= id_line) {
                    if (st->comment_tag == NULL || st->comment_tag[0] == '\0'
                        || strncmp(last_cmt.data, st->comment_tag, strlen(st->comment_tag)) == 0) {
                        cmt = last_cmt.data;
                    }
                }
                if (!xg_record(st, ctx_val, sing_val, plur_val, file, id_line, cmt, NULL)) {
                    ok = false;
                }
            }
            free(ctx_val);
            free(sing_val);
            free(plur_val);
            if (!ok) break;
            continue;
        }
        ++pos;
    }
    lm_buf_free(&last_cmt);
    return ok;
}

static int xg_cmp_item(const void *a, const void *b)
{
    const struct xg_item *ia = (const struct xg_item *)a;
    const struct xg_item *ib = (const struct xg_item *)b;
    int cmp = strcmp(ia->id, ib->id);

    if (cmp != 0) return cmp;
    if (ia->ctx == NULL && ib->ctx == NULL) return 0;
    if (ia->ctx == NULL) return -1;
    if (ib->ctx == NULL) return 1;
    return strcmp(ia->ctx, ib->ctx);
}

static bool xg_load_join_po(struct xg_state *st, const char *path)
{
    FILE *fp = fopen(path, "rb");
    struct po_table tab = {0};
    bool ok;

    if (fp == NULL) {
        return true; /* joining with non-existent output creates it fresh */
    }
    ok = po_parse_stream(fp, &tab, true, true, false, NULL);
    (void)fclose(fp);
    if (!ok) {
        po_table_free(&tab);
        return false;
    }
    for (size_t i = 0; i < tab.count; ++i) {
        const char *orig = tab.items[i].orig;
        size_t olen = tab.items[i].orig_len;
        const char *eot = (const char *)memchr(orig, '\x04', olen);
        const char *nul = (const char *)memchr(orig, '\0', olen);
        char *ctx = NULL;
        const char *id_p = orig;
        char *id = NULL;
        const char *plur = NULL;

        if (olen == 0) continue; /* header */
        if (eot != NULL && (nul == NULL || eot < nul)) {
            ctx = lm_dup_n(orig, (size_t)(eot - orig));
            id_p = eot + 1;
        }
        if (nul != NULL && nul >= id_p) {
            id = lm_dup_n(id_p, (size_t)(nul - id_p));
            plur = nul + 1;
        } else {
            id = lm_dup_n(id_p, (size_t)((orig + olen) - id_p));
        }
        if (id != NULL) {
            ok = xg_record(
                st,
                ctx,
                id,
                plur,
                NULL,
                0,
                NULL,
                tab.items[i].trans_len > 0 ? tab.items[i].trans : NULL
            );
        } else {
            ok = false;
        }
        free(ctx);
        free(id);
        if (!ok) break;
    }
    po_table_free(&tab);
    return ok;
}

static bool xg_write_comment(FILE *out, const char *cmt)
{
    const char *p = cmt;

    for (;;) {
        if (fputs("#. ", out) == EOF) return false;
        while (*p != '\0' && *p != '\n') {
            if (*p != '\r' && fputc((int)(unsigned char)*p, out) == EOF) {
                return false;
            }
            ++p;
        }
        if (fputc('\n', out) == EOF) return false;
        if (*p == '\0') return true;
        ++p;
    }
}

int lu_cmd_xgettext(int argc, char **argv)
{
    struct xg_state st;
    const char *domain = "messages";
    const char *out_opt = NULL;
    const char *out_dir = NULL;
    bool join_existing = false;
    bool sort_out = false;
    int i = 1;
    char *out_path = NULL;
    int rc = 0;

    memset(&st, 0, sizeof(st));
    st.add_locs = true;
    if (!xg_add_defaults(&st)) {
        xg_state_free(&st);
        return 1;
    }

    while (rc == 0 && i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (argv[i][1] == '-') {
            if (strcmp(argv[i], "--no-location") == 0) {
                st.add_locs = false;
            } else if (strcmp(argv[i], "--keyword") == 0 || strcmp(argv[i], "--keyword=") == 0) {
                for (size_t k = 0; k < st.kw_count; ++k) free(st.kws[k].name);
                st.kw_count = 0;
            } else if (strncmp(argv[i], "--keyword=", 10) == 0) {
                if (!xg_add_kw(&st, argv[i] + 10)) {
                    (void)fprintf(stderr, "xgettext: invalid keyword spec %s\n", argv[i] + 10);
                    rc = 1;
                }
            } else if (strcmp(argv[i], "--add-comments") == 0) {
                st.copy_comments = true;
                st.comment_tag = "";
            } else if (strncmp(argv[i], "--add-comments=", 15) == 0) {
                st.copy_comments = true;
                st.comment_tag = argv[i] + 15;
            } else {
                (void)fprintf(stderr, "xgettext: unknown option %s\n", argv[i]);
                rc = 1;
            }
            ++i;
            continue;
        }
        const char *p = argv[i] + 1;

        while (rc == 0 && *p != '\0') {
            char opt = *p++;

            if (opt == 'a') {
                st.extract_all = true;
            } else if (opt == 'j') {
                join_existing = true;
            } else if (opt == 'n') {
                st.add_locs = true;
            } else if (opt == 's') {
                sort_out = true;
            } else if (opt == 'c') {
                st.copy_comments = true;
                st.comment_tag = p;
                break;
            } else if (opt == 'm') {
                st.prefix = p;
                break;
            } else if (opt == 'M') {
                st.suffix = p;
                break;
            } else if (opt == 'k') {
                if (*p == '\0') {
                    for (size_t k = 0; k < st.kw_count; ++k) free(st.kws[k].name);
                    st.kw_count = 0;
                } else if (!xg_add_kw(&st, p)) {
                    (void)fprintf(stderr, "xgettext: invalid keyword spec %s\n", p);
                    rc = 1;
                }
                break;
            } else if (opt == 'd') {
                if (*p != '\0') {
                    domain = p;
                } else {
                    if (++i >= argc) { rc = 1; break; }
                    domain = argv[i];
                }
                break;
            } else if (opt == 'o') {
                if (*p != '\0') {
                    out_opt = p;
                } else {
                    if (++i >= argc) { rc = 1; break; }
                    out_opt = argv[i];
                }
                break;
            } else if (opt == 'p') {
                if (*p != '\0') {
                    out_dir = p;
                } else {
                    if (++i >= argc) { rc = 1; break; }
                    out_dir = argv[i];
                }
                break;
            } else if (opt == 'x') {
                const char *xpath;
                FILE *xfp;

                if (*p != '\0') {
                    xpath = p;
                } else {
                    if (++i >= argc) { rc = 1; break; }
                    xpath = argv[i];
                }
                xfp = fopen(xpath, "rb");
                if (xfp == NULL) {
                    (void)fprintf(stderr, "xgettext: cannot open %s\n", xpath);
                    rc = 1;
                    break;
                }
                bool ok = po_parse_stream(xfp, &st.exclude, true, true, false, NULL);
                (void)fclose(xfp);
                if (!ok) rc = 1;
                break;
            } else {
                (void)fprintf(stderr, "xgettext: unknown option -%c\n", opt);
                rc = 1;
                break;
            }
        }
        ++i;
    }

    if (rc == 0) {
        const char *base_out = out_opt;
        char *gen_name = NULL;

        if (base_out == NULL) {
            size_t need = strlen(domain) + 4U;
            gen_name = (char *)malloc(need);
            if (gen_name == NULL) { rc = 1; }
            else {
                (void)snprintf(gen_name, need, "%s.po", domain);
                base_out = gen_name;
            }
        }
        if (rc == 0) {
            if (out_dir != NULL && strcmp(base_out, "-") != 0 && base_out[0] != '/') {
                size_t need = strlen(out_dir) + strlen(base_out) + 2U;
                out_path = (char *)malloc(need);
                if (out_path == NULL) rc = 1;
                else (void)snprintf(out_path, need, "%s/%s", out_dir, base_out);
            } else {
                out_path = lm_dup(base_out);
                if (out_path == NULL) rc = 1;
            }
        }
        free(gen_name);
    }

    if (rc == 0 && join_existing && strcmp(out_path, "-") != 0) {
        if (!xg_load_join_po(&st, out_path)) {
            rc = 1;
        }
    }

    if (rc == 0 && i >= argc) {
        (void)fprintf(stderr, "xgettext: no input file\n");
        rc = 1;
    }

    for (; rc == 0 && i < argc; ++i) {
        bool is_stdin = strcmp(argv[i], "-") == 0;
        FILE *fp = is_stdin ? stdin : fopen(argv[i], "rb");
        struct lm_buf src = {0};

        if (fp == NULL) {
            (void)fprintf(stderr, "xgettext: cannot open %s\n", argv[i]);
            rc = 1;
            break;
        }
        bool ok = xg_read_file(fp, &src);
        if (!is_stdin) (void)fclose(fp);
        if (!ok || !xg_scan_c(&st, is_stdin ? "standard input" : argv[i],
                              src.data != NULL ? src.data : "", src.len)) {
            rc = 1;
        }
        lm_buf_free(&src);
    }

    if (rc == 0 && (st.item_count > 0 || join_existing)) {
        bool to_stdout = strcmp(out_path, "-") == 0;
        FILE *out = to_stdout ? stdout : fopen(out_path, "wb");

        if (out == NULL) {
            (void)fprintf(stderr, "xgettext: cannot write %s\n", out_path);
            rc = 1;
        } else {
            if (sort_out && st.item_count > 1U) {
                qsort(st.items, st.item_count, sizeof(st.items[0]), xg_cmp_item);
            }
            for (size_t k = 0; k < st.item_count && rc == 0; ++k) {
                const struct xg_item *it = &st.items[k];

                if (k > 0 && fputc('\n', out) == EOF) { rc = 1; break; }
                if (it->comment != NULL && !xg_write_comment(out, it->comment)) {
                    rc = 1;
                    break;
                }
                if (it->locs != NULL && fprintf(out, "#: %s\n", it->locs) < 0) {
                    rc = 1;
                    break;
                }
                if (it->ctx != NULL) {
                    if (fputs("msgctxt ", out) == EOF
                        || !lm_write_escaped_str(out, it->ctx, strlen(it->ctx))
                        || fputc('\n', out) == EOF) {
                        rc = 1;
                        break;
                    }
                }
                if (fputs("msgid ", out) == EOF
                    || !lm_write_escaped_str(out, it->id, strlen(it->id))
                    || fputc('\n', out) == EOF) {
                    rc = 1;
                    break;
                }
                if (it->id_plural != NULL) {
                    if (fputs("msgid_plural ", out) == EOF
                        || !lm_write_escaped_str(out, it->id_plural, strlen(it->id_plural))
                        || fputs("\nmsgstr[0] \"\"\nmsgstr[1] \"\"\n", out) == EOF) {
                        rc = 1;
                        break;
                    }
                } else {
                    const char *ms = it->msgstr;
                    struct lm_buf gen = {0};

                    if (ms == NULL && (st.prefix != NULL || st.suffix != NULL)) {
                        if (st.prefix != NULL) (void)lm_buf_append(&gen, st.prefix, strlen(st.prefix));
                        (void)lm_buf_append(&gen, it->id, strlen(it->id));
                        if (st.suffix != NULL) (void)lm_buf_append(&gen, st.suffix, strlen(st.suffix));
                        ms = gen.data != NULL ? gen.data : "";
                    }
                    if (fputs("msgstr ", out) == EOF
                        || !lm_write_escaped_str(out, ms != NULL ? ms : "", ms != NULL ? strlen(ms) : 0)
                        || fputc('\n', out) == EOF) {
                        rc = 1;
                    }
                    lm_buf_free(&gen);
                }
            }
            if (fflush(out) != 0) rc = 1;
            if (!to_stdout && fclose(out) != 0) rc = 1;
        }
    }

    free(out_path);
    xg_state_free(&st);
    return rc;
}

/* ==================== gettext & ngettext Utilities ==================== */

/* Expand -e escape sequences into out BEFORE catalog lookup; sets *stop_out on \c. */
static bool gt_expand_escapes(const char *s, struct lm_buf *out, bool *stop_out)
{
    out->len = 0;
    if (stop_out != NULL) *stop_out = false;
    if (!lm_buf_reserve(out, strlen(s))) {
        return false;
    }
    out->data[0] = '\0';
    for (size_t i = 0; s[i] != '\0'; ++i) {
        if (s[i] == '\\' && s[i + 1U] != '\0') {
            char c = s[++i];
            char ch;

            if (c == 'a') ch = '\a';
            else if (c == 'b') ch = '\b';
            else if (c == 'c') {
                if (stop_out != NULL) *stop_out = true;
                return true;
            } else if (c == 'f') ch = '\f';
            else if (c == 'n') ch = '\n';
            else if (c == 'r') ch = '\r';
            else if (c == 't') ch = '\t';
            else if (c == 'v') ch = '\v';
            else if (c == '\\') ch = '\\';
            else if (c >= '0' && c <= '7') {
                unsigned int v = (unsigned int)(c - '0');
                int max_more = (c == '0') ? 3 : 2;

                for (int k = 0; k < max_more && s[i + 1U] >= '0' && s[i + 1U] <= '7'; ++k) {
                    v = (v << 3) | (unsigned int)(s[++i] - '0');
                }
                ch = (char)(unsigned char)(v & 0xffU);
            } else {
                if (!lm_buf_push(out, '\\') || !lm_buf_push(out, c)) return false;
                continue;
            }
            if (!lm_buf_push(out, ch)) return false;
        } else {
            if (!lm_buf_push(out, s[i])) return false;
        }
    }
    return true;
}

int lu_cmd_gettext(int argc, char **argv)
{
    const char *domain = NULL;
    bool expand_esc = false;
    bool no_newline = false;
    bool echo_mode = false;
    int i = 1;

    (void)setlocale(LC_ALL, "");
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        const char *p = argv[i] + 1;

        while (*p != '\0') {
            char opt = *p++;

            if (opt == 'e') {
                expand_esc = true;
            } else if (opt == 'E') {
                expand_esc = false;
            } else if (opt == 'n') {
                no_newline = true;
            } else if (opt == 's') {
                echo_mode = true;
            } else if (opt == 'd') {
                if (*p != '\0') {
                    domain = p;
                } else {
                    if (++i >= argc) return 1;
                    domain = argv[i];
                }
                break;
            } else {
                (void)fprintf(stderr, "gettext: unknown option -%c\n", opt);
                return 1;
            }
        }
        ++i;
    }

    if (!echo_mode) {
        const char *msgid;
        struct lm_buf exp = {0};
        const char *query;
        const char *out_s;

        if (i >= argc) {
            (void)fprintf(stderr, "gettext: missing msgid\n");
            return 1;
        }
        if (domain == NULL && i + 2 == argc) {
            domain = argv[i++];
            msgid = argv[i++];
        } else if (i + 1 == argc) {
            msgid = argv[i++];
        } else {
            (void)fprintf(stderr, "gettext: too many arguments\n");
            return 1;
        }
        if (domain == NULL) {
            domain = getenv("TEXTDOMAIN");
        }
        query = msgid;
        if (expand_esc) {
            if (!gt_expand_escapes(msgid, &exp, NULL)) {
                lm_buf_free(&exp);
                return 1;
            }
            query = exp.data != NULL ? exp.data : "";
        }
        out_s = query;
        if (domain != NULL && domain[0] != '\0') {
            const char *dir = getenv("TEXTDOMAINDIR");

            if (dir != NULL && dir[0] != '\0') {
                (void)bindtextdomain(domain, dir);
            }
            out_s = dgettext(domain, query);
        }
        (void)fputs(out_s != NULL ? out_s : query, stdout);
        lm_buf_free(&exp);
        (void)fflush(stdout);
        return 0;
    }

    /* -s echo mode */
    if (domain == NULL) {
        domain = getenv("TEXTDOMAIN");
    }
    if (domain != NULL && domain[0] != '\0') {
        const char *dir = getenv("TEXTDOMAINDIR");

        if (dir != NULL && dir[0] != '\0') {
            (void)bindtextdomain(domain, dir);
        }
    }
    {
        struct lm_buf exp = {0};
        bool stopped = false;

        for (int k = i; k < argc; ++k) {
            const char *query = argv[k];
            const char *out_s;

            if (k > i) (void)putchar(' ');
            if (expand_esc) {
                if (!gt_expand_escapes(argv[k], &exp, &stopped)) {
                    lm_buf_free(&exp);
                    return 1;
                }
                query = exp.data != NULL ? exp.data : "";
            }
            out_s = (domain != NULL && domain[0] != '\0') ? dgettext(domain, query) : query;
            (void)fputs(out_s != NULL ? out_s : query, stdout);
            if (stopped) {
                break;
            }
        }
        lm_buf_free(&exp);
        if (!no_newline && !stopped) {
            (void)putchar('\n');
        }
    }
    (void)fflush(stdout);
    return 0;
}

int lu_cmd_ngettext(int argc, char **argv)
{
    const char *domain = NULL;
    bool expand_esc = false;
    int i = 1;
    const char *msgid1;
    const char *msgid2;
    const char *cnt_str;
    char *end = NULL;
    unsigned long cnt;
    struct lm_buf exp1 = {0};
    struct lm_buf exp2 = {0};
    const char *q1;
    const char *q2;
    const char *out_s;

    (void)setlocale(LC_ALL, "");
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        const char *p = argv[i] + 1;

        while (*p != '\0') {
            char opt = *p++;

            if (opt == 'e') {
                expand_esc = true;
            } else if (opt == 'E') {
                expand_esc = false;
            } else if (opt == 'd') {
                if (*p != '\0') {
                    domain = p;
                } else {
                    if (++i >= argc) return 1;
                    domain = argv[i];
                }
                break;
            } else {
                (void)fprintf(stderr, "ngettext: unknown option -%c\n", opt);
                return 1;
            }
        }
        ++i;
    }

    if (domain == NULL && i + 4 == argc) {
        domain = argv[i++];
        msgid1 = argv[i++];
        msgid2 = argv[i++];
        cnt_str = argv[i++];
    } else if (i + 3 == argc) {
        msgid1 = argv[i++];
        msgid2 = argv[i++];
        cnt_str = argv[i++];
    } else {
        (void)fprintf(stderr, "ngettext: usage: ngettext [-e] [-d domain] [domain] msgid msgid_plural count\n");
        return 1;
    }

    while (isspace((unsigned char)*cnt_str)) {
        ++cnt_str;
    }
    if (!isdigit((unsigned char)*cnt_str)) {
        (void)fprintf(stderr, "ngettext: invalid count '%s'\n", cnt_str);
        return 1;
    }
    errno = 0;
    cnt = strtoul(cnt_str, &end, 10);
    if (errno != 0 || end == cnt_str || *end != '\0') {
        (void)fprintf(stderr, "ngettext: invalid count '%s'\n", cnt_str);
        return 1;
    }

    q1 = msgid1;
    q2 = msgid2;
    if (expand_esc) {
        if (!gt_expand_escapes(msgid1, &exp1, NULL)
            || !gt_expand_escapes(msgid2, &exp2, NULL)) {
            lm_buf_free(&exp1);
            lm_buf_free(&exp2);
            return 1;
        }
        q1 = exp1.data != NULL ? exp1.data : "";
        q2 = exp2.data != NULL ? exp2.data : "";
    }

    if (domain == NULL) {
        domain = getenv("TEXTDOMAIN");
    }
    if (domain != NULL && domain[0] != '\0') {
        const char *dir = getenv("TEXTDOMAINDIR");

        if (dir != NULL && dir[0] != '\0') {
            (void)bindtextdomain(domain, dir);
        }
        out_s = dngettext(domain, q1, q2, cnt);
    } else {
        out_s = (cnt == 1UL) ? q1 : q2;
    }
    (void)fputs(out_s != NULL ? out_s : ((cnt == 1UL) ? q1 : q2), stdout);
    lm_buf_free(&exp1);
    lm_buf_free(&exp2);
    (void)fflush(stdout);
    return 0;
}
