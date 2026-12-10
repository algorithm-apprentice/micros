#ifndef MICROS_LIB_POSIX_LIBINTL_CORE_H
#define MICROS_LIB_POSIX_LIBINTL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct micros_mo_db {
    uint8_t *data;
    size_t size;
    bool swapped;
    bool sorted;
    uint32_t nstrings;
    uint32_t orig_tab_off;
    uint32_t trans_tab_off;
    uint64_t nplurals;
    char *plural_expr;
};

struct micros_mo_db *micros_mo_parse(const uint8_t *bytes, size_t size);
void micros_mo_free(struct micros_mo_db *db);
const char *micros_mo_lookup(
    const struct micros_mo_db *db,
    const char *key,
    size_t key_len,
    size_t *trans_len_out
);
const char *micros_mo_lookup_plural(
    const struct micros_mo_db *db,
    const char *msgid1,
    const char *msgid2,
    unsigned long n
);
uint64_t micros_mo_plural_eval(const char *expr, uint64_t n, bool *ok_out);

int micros_getsubopt_core(
    char **optionp,
    char *const *keylistp,
    char **valuep
);

#endif
