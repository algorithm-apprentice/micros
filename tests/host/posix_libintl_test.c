#include "lib/posix/posix_issue8_core.h"
#include "lib/posix/posix_libintl_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            return 1;                                                            \
        }                                                                        \
    } while (0)

static void put_u32(uint8_t *p, uint32_t v, bool be)
{
    if (!be) {
        p[0] = (uint8_t)(v & 0xffU);
        p[1] = (uint8_t)((v >> 8) & 0xffU);
        p[2] = (uint8_t)((v >> 16) & 0xffU);
        p[3] = (uint8_t)((v >> 24) & 0xffU);
    } else {
        p[0] = (uint8_t)((v >> 24) & 0xffU);
        p[1] = (uint8_t)((v >> 16) & 0xffU);
        p[2] = (uint8_t)((v >> 8) & 0xffU);
        p[3] = (uint8_t)(v & 0xffU);
    }
}

struct mo_item {
    const char *orig;
    size_t orig_len;
    const char *trans;
    size_t trans_len;
};

static size_t build_mo(
    uint8_t *buf,
    size_t cap,
    const struct mo_item *items,
    size_t count,
    bool big_endian
)
{
    size_t orig_tab = 28U;
    size_t trans_tab = orig_tab + count * 8U;
    size_t pos = trans_tab + count * 8U;

    memset(buf, 0, cap);
    put_u32(buf + 0, 0x950412deU, big_endian);
    put_u32(buf + 4, 0U, big_endian);
    put_u32(buf + 8, (uint32_t)count, big_endian);
    put_u32(buf + 12, (uint32_t)orig_tab, big_endian);
    put_u32(buf + 16, (uint32_t)trans_tab, big_endian);
    put_u32(buf + 20, 0U, big_endian);
    put_u32(buf + 24, 0U, big_endian);

    for (size_t i = 0; i < count; ++i) {
        put_u32(buf + orig_tab + i * 8U, (uint32_t)items[i].orig_len, big_endian);
        put_u32(buf + orig_tab + i * 8U + 4U, (uint32_t)pos, big_endian);
        memcpy(buf + pos, items[i].orig, items[i].orig_len);
        buf[pos + items[i].orig_len] = 0;
        pos += items[i].orig_len + 1U;
    }
    for (size_t i = 0; i < count; ++i) {
        put_u32(buf + trans_tab + i * 8U, (uint32_t)items[i].trans_len, big_endian);
        put_u32(buf + trans_tab + i * 8U + 4U, (uint32_t)pos, big_endian);
        memcpy(buf + pos, items[i].trans, items[i].trans_len);
        buf[pos + items[i].trans_len] = 0;
        pos += items[i].trans_len + 1U;
    }
    return pos;
}

static int test_mo_le_be_and_plural(void)
{
    const char *hdr = "Content-Type: text/plain; charset=UTF-8\n"
                      "Plural-Forms: nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : "
                      "n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);\n";
    const char plural_orig[] = "file\0files";
    const char plural_trans[] = "f_one\0f_few\0f_many";
    const struct mo_item items[] = {
        {"", 0, hdr, strlen(hdr)},
        {"bye", 3, "salut", 5},
        {plural_orig, sizeof(plural_orig) - 1U, plural_trans, sizeof(plural_trans) - 1U},
        {"hello", 5, "bonjour", 7},
    };
    uint8_t buf[1024];

    for (int endian = 0; endian < 2; ++endian) {
        bool be = endian == 1;
        size_t sz = build_mo(buf, sizeof(buf), items, sizeof(items) / sizeof(items[0]), be);
        struct micros_mo_db *db = micros_mo_parse(buf, sz);
        const char *r;

        CHECK(db != NULL && db->swapped == be && db->sorted && db->nplurals == 3U);
        r = micros_mo_lookup(db, "hello", 5, NULL);
        CHECK(r != NULL && strcmp(r, "bonjour") == 0);
        r = micros_mo_lookup(db, "bye", 3, NULL);
        CHECK(r != NULL && strcmp(r, "salut") == 0);
        /* Primary key matches plural entry (returns msgstr[0]) */
        r = micros_mo_lookup(db, "file", 4, NULL);
        CHECK(r != NULL && strcmp(r, "f_one") == 0);
        CHECK(micros_mo_lookup(db, "missing", 7, NULL) == NULL);

        /* Slavic 3-form plural verification (including differing msgid2 & singular fallback) */
        CHECK(strcmp(micros_mo_lookup_plural(db, "file", "files", 1), "f_one") == 0);
        CHECK(strcmp(micros_mo_lookup_plural(db, "file", "files", 21), "f_one") == 0);
        CHECK(strcmp(micros_mo_lookup_plural(db, "file", "DIFFERENT_PLURAL", 2), "f_few") == 0);
        CHECK(strcmp(micros_mo_lookup_plural(db, "file", "files", 24), "f_few") == 0);
        CHECK(strcmp(micros_mo_lookup_plural(db, "file", "files", 0), "f_many") == 0);
        CHECK(strcmp(micros_mo_lookup_plural(db, "file", "files", 11), "f_many") == 0);
        CHECK(strcmp(micros_mo_lookup_plural(db, "file", "files", 14), "f_many") == 0);
        CHECK(strcmp(micros_mo_lookup_plural(db, "hello", "hellos", 1), "bonjour") == 0);
        CHECK(micros_mo_lookup_plural(db, "", "x", 1) == NULL);
        CHECK(micros_mo_lookup_plural(db, "cat", "cats", 2) == NULL);
        micros_mo_free(db);
    }

    /* Unsorted .mo fallback */
    {
        const struct mo_item uns[] = {
            {"z_key", 5, "z_val", 5},
            {"a_key", 5, "a_val", 5},
        };
        size_t sz = build_mo(buf, sizeof(buf), uns, 2, false);
        struct micros_mo_db *db = micros_mo_parse(buf, sz);

        CHECK(db != NULL && !db->sorted);
        CHECK(strcmp(micros_mo_lookup(db, "a_key", 5, NULL), "a_val") == 0);
        CHECK(strcmp(micros_mo_lookup(db, "z_key", 5, NULL), "z_val") == 0);
        micros_mo_free(db);
    }

    /* Malformed / truncated / missing-NUL / bad-magic / bad-rev / overflow rejected cleanly */
    CHECK(micros_mo_parse(NULL, 0) == NULL);
    CHECK(micros_mo_parse(buf, 12) == NULL);
    {
        size_t sz = build_mo(buf, sizeof(buf), items, 2, false);

        buf[0] ^= 0xffU;
        CHECK(micros_mo_parse(buf, sz) == NULL);
        sz = build_mo(buf, sizeof(buf), items, 2, false);
        put_u32(buf + 4, 0x00010000U, false); /* major rev 1 */
        CHECK(micros_mo_parse(buf, sz) == NULL);
        sz = build_mo(buf, sizeof(buf), items, 2, false);
        put_u32(buf + 8, 0xffffffffU, false); /* huge nstrings */
        CHECK(micros_mo_parse(buf, sz) == NULL);
        sz = build_mo(buf, sizeof(buf), items, 2, false);
        buf[sz - 1U] = 'X'; /* missing NUL terminator on last translation */
        CHECK(micros_mo_parse(buf, sz) == NULL);
    }
    return 0;
}

static int test_plural_eval_edge_cases(void)
{
    bool ok = false;

    CHECK(micros_mo_plural_eval("n != 1", 1, &ok) == 0U && ok);
    CHECK(micros_mo_plural_eval("n != 1", 0, &ok) == 1U && ok);
    CHECK(micros_mo_plural_eval("n > 1", 0, &ok) == 0U && ok);
    CHECK(micros_mo_plural_eval("n > 1", 2, &ok) == 1U && ok);
    CHECK(micros_mo_plural_eval("n / 0 + n % 0 + !0", 5, &ok) == 1U && ok);
    CHECK(micros_mo_plural_eval("((n + 2) * 3 - 4) / 2", 4, &ok) == 7U && ok);
    CHECK(micros_mo_plural_eval("1 ? 0 ? 10 : 20 : 30", 0, &ok) == 20U && ok);
    /* Malformed & overly nested expressions (> MO_PLURAL_DEPTH_MAX=16) fail closed */
    (void)micros_mo_plural_eval("n +", 1, &ok);
    CHECK(!ok);
    (void)micros_mo_plural_eval("((((((((((((((((((1))))))))))))))))))", 1, &ok);
    CHECK(!ok);
    return 0;
}

static int test_getsubopt_and_cat_delset(void)
{
    char *const keys[] = {"ro", "rw", "size", NULL};
    char buf[] = "rw,size=4096,bad=9,,ro";
    char *opt = buf;
    char *val = (char *)(uintptr_t)0x1;

    CHECK(micros_getsubopt_core(&opt, keys, &val) == 1 && val == NULL);
    CHECK(micros_getsubopt_core(&opt, keys, &val) == 2 && val != NULL && strcmp(val, "4096") == 0);
    CHECK(micros_getsubopt_core(&opt, keys, &val) == -1 && val != NULL && strcmp(val, "bad=9") == 0);
    CHECK(micros_getsubopt_core(&opt, keys, &val) == -1 && val != NULL && strcmp(val, "") == 0);
    CHECK(micros_getsubopt_core(&opt, keys, &val) == 0 && val == NULL);
    CHECK(micros_getsubopt_core(&opt, keys, &val) == -1 && val == NULL && *opt == '\0');

    /* cat_parse_core: $delset, message deletion, and \n/\t/\ooo escapes */
    {
        const char *cat_src =
            "$quote \"\n"
            "$set 1\n"
            "1 \"hi\\t\\101\\n\"\n"
            "2 \"temp\"\n"
            "2\n"
            "$set 2\n"
            "1 \"dropme\"\n"
            "$delset 2\n";
        int err = 0;
        struct micros_cat_db *cdb = micros_cat_parse_core(cat_src, strlen(cat_src), &err);

        CHECK(cdb != NULL && err == 0);
        CHECK(strcmp(micros_cat_lookup_core(cdb, 1, 1), "hi\tA\n") == 0);
        CHECK(micros_cat_lookup_core(cdb, 1, 2) == NULL);
        CHECK(micros_cat_lookup_core(cdb, 2, 1) == NULL);
        micros_cat_free_core(cdb);
    }
    return 0;
}

int main(void)
{
    if (test_mo_le_be_and_plural() != 0) return 1;
    if (test_plural_eval_edge_cases() != 0) return 1;
    if (test_getsubopt_and_cat_delset() != 0) return 1;
    return 0;
}
