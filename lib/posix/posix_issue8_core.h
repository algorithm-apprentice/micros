#ifndef PLIBC_LIB_POSIX_ISSUE8_CORE_H
#define PLIBC_LIB_POSIX_ISSUE8_CORE_H

#include "lib/posix/posix_wchar_core.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Byte-order conversions (<endian.h>) ---- */

uint16_t plibc_htobe16(uint16_t v);
uint16_t plibc_htole16(uint16_t v);
uint16_t plibc_be16toh(uint16_t v);
uint16_t plibc_le16toh(uint16_t v);
uint32_t plibc_htobe32(uint32_t v);
uint32_t plibc_htole32(uint32_t v);
uint32_t plibc_be32toh(uint32_t v);
uint32_t plibc_le32toh(uint32_t v);
uint64_t plibc_htobe64(uint64_t v);
uint64_t plibc_htole64(uint64_t v);
uint64_t plibc_be64toh(uint64_t v);
uint64_t plibc_le64toh(uint64_t v);

/* ---- UTF-16 / UTF-32 conversions (<uchar.h>) ---- */

size_t plibc_mbrtoc16_core(
    uint16_t *pc16,
    const char *s,
    size_t n,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);
size_t plibc_c16rtomb_core(
    char *s,
    uint16_t c16,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);
size_t plibc_mbrtoc32_core(
    uint32_t *pc32,
    const char *s,
    size_t n,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);
size_t plibc_c32rtomb_core(
    char *s,
    uint32_t c32,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);

/* ---- Monetary formatting (<monetary.h>) ---- */

int64_t plibc_vstrfmon_core(
    char *s,
    size_t maxsize,
    const char *format,
    va_list ap,
    int *err_out
);

/* ---- Message catalogs (<nl_types.h>) ---- */

struct plibc_cat_entry {
    int set_id;
    int msg_id;
    char *text;
};

struct plibc_cat_db {
    struct plibc_cat_entry *entries;
    size_t count;
    size_t cap;
};

struct plibc_cat_db *plibc_cat_parse_core(const char *data, size_t len, int *err_out);
const char *plibc_cat_lookup_core(const struct plibc_cat_db *db, int set_id, int msg_id);
void plibc_cat_free_core(struct plibc_cat_db *db);
bool plibc_nlspath_expand_core(
    const char *tmpl,
    size_t tmpl_len,
    const char *name,
    const char *locale,
    char *out,
    size_t out_cap
);

/* ---- String & memory utilities (<string.h>) ---- */

size_t plibc_strlcpy_core(char *dst, const char *src, size_t dstsize);
size_t plibc_strlcat_core(char *dst, const char *src, size_t dstsize);
void *plibc_memmem_core(
    const void *haystack,
    size_t haystacklen,
    const void *needle,
    size_t needlelen
);
char *plibc_stpcpy_core(char *dst, const char *src);
char *plibc_stpncpy_core(char *dst, const char *src, size_t n);
void *plibc_memccpy_core(void *dst, const void *src, int c, size_t n);

/* ---- Signal name conversions (<signal.h> & <string.h>) ---- */

int plibc_sig2str_core(int signum, char *str);
int plibc_str2sig_core(const char *str, int *pnum);
const char *plibc_strsignal_core(int signum, char *rt_buf, size_t rt_cap);

/* ---- Canonical path resolution (realpath) ---- */

enum plibc_rp_kind {
    PLIBC_RP_MISSING = 0,
    PLIBC_RP_FILE = 1,
    PLIBC_RP_DIR = 2,
    PLIBC_RP_SYMLINK = 3,
};

struct plibc_realpath_ops {
    void *ctx;
    bool (*getcwd_fn)(void *ctx, char *buf, size_t cap, int *err_out);
    int (*lstat_fn)(void *ctx, const char *path, enum plibc_rp_kind *kind_out, int *err_out);
    int64_t (*readlink_fn)(void *ctx, const char *path, char *buf, size_t cap, int *err_out);
};

char *plibc_realpath_core(
    const char *file_name,
    char *resolved_name,
    size_t path_max,
    const struct plibc_realpath_ops *ops,
    int *err_out
);

/* ---- Live /proc/net/dev interface list parser (<net/if.h>) ---- */

enum {
    NET_DEV_IFACE_CAP = 16,
    NET_DEV_NAME_CAP = 16,
};

size_t plibc_parse_proc_net_dev_ifaces_core(
    const char *text,
    size_t len,
    char names_out[][NET_DEV_NAME_CAP],
    size_t max_names
);

#endif
