#ifndef MICROS_LIB_POSIX_ISSUE8_CORE_H
#define MICROS_LIB_POSIX_ISSUE8_CORE_H

#include "lib/posix/posix_wchar_core.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Byte-order conversions (<endian.h>) ---- */

uint16_t micros_htobe16(uint16_t v);
uint16_t micros_htole16(uint16_t v);
uint16_t micros_be16toh(uint16_t v);
uint16_t micros_le16toh(uint16_t v);
uint32_t micros_htobe32(uint32_t v);
uint32_t micros_htole32(uint32_t v);
uint32_t micros_be32toh(uint32_t v);
uint32_t micros_le32toh(uint32_t v);
uint64_t micros_htobe64(uint64_t v);
uint64_t micros_htole64(uint64_t v);
uint64_t micros_be64toh(uint64_t v);
uint64_t micros_le64toh(uint64_t v);

/* ---- UTF-16 / UTF-32 conversions (<uchar.h>) ---- */

size_t micros_mbrtoc16_core(
    uint16_t *pc16,
    const char *s,
    size_t n,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);
size_t micros_c16rtomb_core(
    char *s,
    uint16_t c16,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);
size_t micros_mbrtoc32_core(
    uint32_t *pc32,
    const char *s,
    size_t n,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);
size_t micros_c32rtomb_core(
    char *s,
    uint32_t c32,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);

/* ---- Monetary formatting (<monetary.h>) ---- */

int64_t micros_vstrfmon_core(
    char *s,
    size_t maxsize,
    const char *format,
    va_list ap,
    int *err_out
);

/* ---- Message catalogs (<nl_types.h>) ---- */

struct micros_cat_entry {
    int set_id;
    int msg_id;
    char *text;
};

struct micros_cat_db {
    struct micros_cat_entry *entries;
    size_t count;
    size_t cap;
};

struct micros_cat_db *micros_cat_parse_core(const char *data, size_t len, int *err_out);
const char *micros_cat_lookup_core(const struct micros_cat_db *db, int set_id, int msg_id);
void micros_cat_free_core(struct micros_cat_db *db);
bool micros_nlspath_expand_core(
    const char *tmpl,
    size_t tmpl_len,
    const char *name,
    const char *locale,
    char *out,
    size_t out_cap
);

/* ---- String & memory utilities (<string.h>) ---- */

size_t micros_strlcpy_core(char *dst, const char *src, size_t dstsize);
size_t micros_strlcat_core(char *dst, const char *src, size_t dstsize);
void *micros_memmem_core(
    const void *haystack,
    size_t haystacklen,
    const void *needle,
    size_t needlelen
);
char *micros_stpcpy_core(char *dst, const char *src);
char *micros_stpncpy_core(char *dst, const char *src, size_t n);
void *micros_memccpy_core(void *dst, const void *src, int c, size_t n);

/* ---- Signal name conversions (<signal.h> & <string.h>) ---- */

int micros_sig2str_core(int signum, char *str);
int micros_str2sig_core(const char *str, int *pnum);
const char *micros_strsignal_core(int signum, char *rt_buf, size_t rt_cap);

/* ---- Canonical path resolution (realpath) ---- */

enum micros_rp_kind {
    MICROS_RP_MISSING = 0,
    MICROS_RP_FILE = 1,
    MICROS_RP_DIR = 2,
    MICROS_RP_SYMLINK = 3,
};

struct micros_realpath_ops {
    void *ctx;
    bool (*getcwd_fn)(void *ctx, char *buf, size_t cap, int *err_out);
    int (*lstat_fn)(void *ctx, const char *path, enum micros_rp_kind *kind_out, int *err_out);
    int64_t (*readlink_fn)(void *ctx, const char *path, char *buf, size_t cap, int *err_out);
};

char *micros_realpath_core(
    const char *file_name,
    char *resolved_name,
    size_t path_max,
    const struct micros_realpath_ops *ops,
    int *err_out
);

/* ---- Live /proc/net/dev interface list parser (<net/if.h>) ---- */

enum {
    MICROS_NET_DEV_IFACE_CAP = 16,
    MICROS_NET_DEV_NAME_CAP = 16,
};

size_t micros_parse_proc_net_dev_ifaces_core(
    const char *text,
    size_t len,
    char names_out[][MICROS_NET_DEV_NAME_CAP],
    size_t max_names
);

#endif
