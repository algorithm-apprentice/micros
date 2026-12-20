#include "lib/posix/posix_core.h"
#include "lib/posix/posix_issue8_core.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            return false;                                                                          \
        }                                                                                          \
    } while (0)

static int64_t call_strfmon(char *s, size_t cap, int *err_out, const char *fmt, ...)
{
    va_list ap;
    int64_t rc;

    va_start(ap, fmt);
    rc = plibc_vstrfmon_core(s, cap, fmt, ap, err_out);
    va_end(ap);
    return rc;
}

static bool test_endian_and_uchar(void)
{
    /* 1. Endian round-trips and exact byte ordering */
    CHECK(plibc_htobe16(0x1234U) == 0x3412U);
    CHECK(plibc_be16toh(0x3412U) == 0x1234U);
    CHECK(plibc_htole16(0x1234U) == 0x1234U);
    CHECK(plibc_le16toh(0x1234U) == 0x1234U);
    CHECK(plibc_htobe32(UINT32_C(0x12345678)) == UINT32_C(0x78563412));
    CHECK(plibc_be32toh(UINT32_C(0x78563412)) == UINT32_C(0x12345678));
    CHECK(plibc_htole32(UINT32_C(0x12345678)) == UINT32_C(0x12345678));
    CHECK(plibc_le32toh(UINT32_C(0x12345678)) == UINT32_C(0x12345678));
    CHECK(plibc_htobe64(UINT64_C(0x0102030405060708)) == UINT64_C(0x0807060504030201));
    CHECK(plibc_be64toh(UINT64_C(0x0807060504030201)) == UINT64_C(0x0102030405060708));
    CHECK(plibc_htole64(UINT64_C(0x0102030405060708)) == UINT64_C(0x0102030405060708));
    CHECK(plibc_le64toh(UINT64_C(0x0102030405060708)) == UINT64_C(0x0102030405060708));

    /* 2. UTF-16 surrogate pairs (U+1F600 = F0 9F 98 80 -> D83D DE00) and UTF-32 */
    {
        const char grin[] = "\xf0\x9f\x98\x80";
        struct plibc_mbstate st = {0};
        uint16_t u16 = 0;
        uint32_t u32 = 0;
        char mb[8] = {0};
        int err = 0;

        CHECK(plibc_mbrtoc16_core(&u16, grin, 4U, &st, true, &err) == 4U && u16 == 0xD83DU);
        CHECK(plibc_mbrtoc16_core(&u16, grin + 4, 0U, &st, true, &err) == (size_t)-3
              && u16 == 0xDE00U);
        CHECK(plibc_mbrtoc16_core(&u16, "", 1U, &st, true, &err) == 0U && u16 == 0U);

        /* Round-trip surrogate pair back to UTF-8 */
        CHECK(plibc_c16rtomb_core(mb, 0xD83DU, &st, true, &err) == 0U);
        CHECK(plibc_c16rtomb_core(mb, 0xDE00U, &st, true, &err) == 4U
              && memcmp(mb, grin, 4U) == 0);

        /* Invalid unpaired low surrogate and broken high+BMP sequence -> EILSEQ */
        CHECK(plibc_c16rtomb_core(mb, 0xDC00U, &st, true, &err) == (size_t)-1 && err == EILSEQ);
        CHECK(plibc_c16rtomb_core(mb, 0xD800U, &st, true, &err) == 0U);
        CHECK(!plibc_mbsinit_core(&st));
        CHECK(plibc_c16rtomb_core(mb, 'A', &st, true, &err) == (size_t)-1 && err == EILSEQ);
        CHECK(plibc_mbsinit_core(&st));
        CHECK(plibc_c16rtomb_core(NULL, 0, &st, true, &err) == 1U);

        /* Finding 1.2: mbsinit + s==NULL state equivalence on pending surrogates & partial UTF-8 */
        st = (struct plibc_mbstate){0};
        CHECK(plibc_mbrtoc16_core(&u16, grin, 4U, &st, true, &err) == 4U && !plibc_mbsinit_core(&st));
        CHECK(plibc_mbrtoc16_core(NULL, NULL, 0U, &st, true, &err) == (size_t)-3
              && plibc_mbsinit_core(&st));
        /* Partial UTF-8 sequence followed by s == NULL -> EILSEQ */
        CHECK(plibc_mbrtoc16_core(&u16, "\xc3", 1U, &st, true, &err) == (size_t)-2
              && !plibc_mbsinit_core(&st));
        CHECK(plibc_mbrtoc16_core(&u16, NULL, 0U, &st, true, &err) == (size_t)-1 && err == EILSEQ);
        /* Partial UTF-8 in mbrtoc32 followed by s == NULL -> EILSEQ */
        st = (struct plibc_mbstate){0};
        CHECK(plibc_mbrtoc32_core(&u32, "\xc3", 1U, &st, true, &err) == (size_t)-2);
        CHECK(plibc_mbrtoc32_core(&u32, NULL, 0U, &st, true, &err) == (size_t)-1 && err == EILSEQ);
        /* Buffered high surrogate in c16rtomb followed by s == NULL -> EILSEQ */
        st = (struct plibc_mbstate){0};
        CHECK(plibc_c16rtomb_core(mb, 0xD83DU, &st, true, &err) == 0U && !plibc_mbsinit_core(&st));
        CHECK(plibc_c16rtomb_core(NULL, 0U, &st, true, &err) == (size_t)-1 && err == EILSEQ
              && plibc_mbsinit_core(&st));

        /* UTF-32 conversion + surrogate/out-of-range rejection */
        st = (struct plibc_mbstate){0};
        CHECK(plibc_mbrtoc32_core(&u32, grin, 4U, &st, true, &err) == 4U && u32 == 0x1F600U);
        CHECK(plibc_c32rtomb_core(mb, 0x1F600U, &st, true, &err) == 4U
              && memcmp(mb, grin, 4U) == 0);
        CHECK(plibc_c32rtomb_core(mb, 0xD800U, &st, true, &err) == (size_t)-1 && err == EILSEQ);
        CHECK(plibc_c32rtomb_core(mb, 0x110000U, &st, true, &err) == (size_t)-1 && err == EILSEQ);
    }
    return true;
}

static bool test_strfmon_and_catalogs(void)
{
    char buf[64];
    int err = 0;

    /* 1. strfmon matching POSIX C locale rules */
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%n", 1234.56) == 7
          && strcmp(buf, "1234.56") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%i", -1234.5) == 8
          && strcmp(buf, "-1234.50") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%(#6.2n", -42.1) == 11
          && strcmp(buf, "(    42.10)") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%=*#6.2n", 42.5) == 10
          && strcmp(buf, " ****42.50") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%10.2n|%-10.2n|%.0n|%%", 12.3, 12.3, 12.6) == 26
          && strcmp(buf, "     12.30|12.30     |13|%") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%+(n", 1.0) == -1 && err == EINVAL);
    CHECK(call_strfmon(buf, 4U, &err, "%n", 1234.56) == -1 && err == E2BIG);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%n", (double)NAN) > 0 && strcmp(buf, "nan") == 0);
    /* Finding 1.4: Inf/NaN ignore (#n / () and large width/prec immediately fail with E2BIG */
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%(#6.2n", -(double)INFINITY) == 4
          && strcmp(buf, "-inf") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%(#6.2n", (double)INFINITY) == 3
          && strcmp(buf, "inf") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%#6.2n", (double)NAN) == 3
          && strcmp(buf, "nan") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%(8#6.2n", -(double)INFINITY) == 8
          && strcmp(buf, "    -inf") == 0);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%.99999n", 1.0) == -1 && err == E2BIG);
    CHECK(call_strfmon(buf, sizeof(buf), &err, "%200000.2n", 1.0) == -1 && err == E2BIG);

    /* 2. nl_types catalog parsing, lookup, and NLSPATH expansion */
    {
        const char *cat_txt =
            "$ comment line\n"
            "$quoted comment must not set quote_ch\n"
            "$quote \"\n"
            "$set 1\n"
            "1 \"Hello world\"\n"
            "2 \"Goodbye\"\n"
            "$set 2\n"
            "1 \"Set two msg one\"\n";
        struct plibc_cat_db *db = plibc_cat_parse_core(cat_txt, strlen(cat_txt), &err);
        char path[128];

        CHECK(db != NULL && err == 0);
        CHECK(strcmp(plibc_cat_lookup_core(db, 1, 1), "Hello world") == 0);
        CHECK(strcmp(plibc_cat_lookup_core(db, 1, 2), "Goodbye") == 0);
        CHECK(strcmp(plibc_cat_lookup_core(db, 2, 1), "Set two msg one") == 0);
        CHECK(plibc_cat_lookup_core(db, 1, 99) == NULL);
        CHECK(plibc_cat_lookup_core(db, 0, 1) == NULL);
        plibc_cat_free_core(db);

        CHECK(plibc_nlspath_expand_core(
            "/usr/share/%L/%N.cat", 20U, "app", "en_US.UTF-8", path, sizeof(path)
        ) && strcmp(path, "/usr/share/en_US.UTF-8/app.cat") == 0);
        CHECK(plibc_nlspath_expand_core(
            "/%l/%t/%c/%N%%", 14U, "msg", "fr_CA.UTF-8", path, sizeof(path)
        ) && strcmp(path, "/fr/CA/UTF-8/msg%") == 0);
        /* Finding 1.5: empty territory and post-dot underscore */
        CHECK(plibc_nlspath_expand_core(
            "/%l/%t/%c", 9U, "msg", "en_.UTF-8", path, sizeof(path)
        ) && strcmp(path, "/en//UTF-8") == 0);
        CHECK(plibc_nlspath_expand_core(
            "/%l/%t/%c", 9U, "msg", "C.ISO_8859-1", path, sizeof(path)
        ) && strcmp(path, "/C//ISO_8859-1") == 0);
    }
    return true;
}

static bool test_strings_signals_and_qsort_r(void)
{
    char dst[16];
    char sbuf[32];
    int sig = -1;

    /* strlcpy / strlcat / memmem / stpcpy / stpncpy / memccpy */
    CHECK(plibc_strlcpy_core(dst, "abcdef", 4U) == 6U && strcmp(dst, "abc") == 0);
    CHECK(plibc_strlcpy_core(dst, "hi", 0U) == 2U);
    CHECK(plibc_strlcat_core(dst, "defgh", 6U) == 8U && strcmp(dst, "abcde") == 0);
    CHECK(plibc_strlcat_core(dst, "xy", 2U) == 4U); /* dlen == dstsize -> no write */

    {
        const uint8_t hay[] = {0, 1, 2, 0, 3, 4, 5};
        const uint8_t ndl[] = {0, 3, 4};

        CHECK(plibc_memmem_core(hay, sizeof(hay), ndl, sizeof(ndl)) == hay + 3);
        CHECK(plibc_memmem_core(hay, sizeof(hay), ndl, 0U) == hay);
        CHECK(plibc_memmem_core(hay, 2U, ndl, sizeof(ndl)) == NULL);
    }
    CHECK(plibc_stpcpy_core(dst, "abc") == dst + 3 && strcmp(dst, "abc") == 0);
    memset(dst, 'X', sizeof(dst));
    CHECK(plibc_stpncpy_core(dst, "hi", 5U) == dst + 2
          && dst[0] == 'h' && dst[1] == 'i' && dst[2] == '\0' && dst[4] == '\0' && dst[5] == 'X');
    CHECK(plibc_stpncpy_core(dst, "abcdef", 3U) == dst + 3 && memcmp(dst, "abc", 3U) == 0);
    memset(dst, 'Z', sizeof(dst));
    CHECK(plibc_memccpy_core(dst, "ab:cd", ':', 5U) == dst + 3 && memcmp(dst, "ab:", 3U) == 0);
    CHECK(plibc_memccpy_core(dst, "abcd", ':', 4U) == NULL && memcmp(dst, "abcd", 4U) == 0);

    /* sig2str / str2sig / strsignal */
    CHECK(plibc_sig2str_core(15, sbuf) == 0 && strcmp(sbuf, "TERM") == 0);
    CHECK(plibc_sig2str_core(24, sbuf) == 0 && strcmp(sbuf, "XCPU") == 0);
    CHECK(plibc_sig2str_core(25, sbuf) == 0 && strcmp(sbuf, "XFSZ") == 0);
    CHECK(plibc_sig2str_core(29, sbuf) == 0 && strcmp(sbuf, "INFO") == 0);
    CHECK(plibc_sig2str_core(32, sbuf) == 0 && strcmp(sbuf, "RTMIN") == 0);
    CHECK(plibc_sig2str_core(35, sbuf) == 0 && strcmp(sbuf, "RTMIN+3") == 0);
    CHECK(plibc_sig2str_core(62, sbuf) == 0 && strcmp(sbuf, "RTMAX-1") == 0);
    CHECK(plibc_sig2str_core(63, sbuf) == 0 && strcmp(sbuf, "RTMAX") == 0);
    CHECK(plibc_sig2str_core(999, sbuf) == -1);

    CHECK(plibc_str2sig_core("TERM", &sig) == 0 && sig == 15);
    CHECK(plibc_str2sig_core("XCPU", &sig) == 0 && sig == 24);
    CHECK(plibc_str2sig_core("XFSZ", &sig) == 0 && sig == 25);
    CHECK(plibc_str2sig_core("INFO", &sig) == 0 && sig == 29);
    CHECK(plibc_str2sig_core("29", &sig) == 0 && sig == 29);
    CHECK(plibc_str2sig_core("RTMIN", &sig) == 0 && sig == 32);
    CHECK(plibc_str2sig_core("RTMIN+3", &sig) == 0 && sig == 35);
    CHECK(plibc_str2sig_core("RTMAX-1", &sig) == 0 && sig == 62);
    CHECK(plibc_str2sig_core("15", &sig) == 0 && sig == 15);
    CHECK(plibc_str2sig_core("RTMIN+0", &sig) == -1);
    CHECK(plibc_str2sig_core("BOGUS", &sig) == -1);
    CHECK(strcmp(plibc_strsignal_core(15, sbuf, sizeof(sbuf)), "Terminated") == 0);
    CHECK(strcmp(plibc_strsignal_core(24, sbuf, sizeof(sbuf)), "CPU time limit exceeded") == 0);
    CHECK(strcmp(plibc_strsignal_core(25, sbuf, sizeof(sbuf)), "File size limit exceeded") == 0);
    CHECK(strcmp(plibc_strsignal_core(29, sbuf, sizeof(sbuf)), "Information request") == 0);
    CHECK(strcmp(plibc_strsignal_core(34, sbuf, sizeof(sbuf)), "Real-time signal 2") == 0);
    CHECK(strcmp(plibc_strsignal_core(999, sbuf, sizeof(sbuf)), "Unknown signal") == 0);
    return true;
}

static int cmp_with_dir(const void *a, const void *b, void *arg)
{
    int va = *(const int *)a;
    int vb = *(const int *)b;
    int dir = *(const int *)arg;

    return dir * ((va > vb) - (va < vb));
}

static void *mock_page_alloc(void *ctx, size_t size)
{
    void *p = NULL;

    (void)ctx;
    if (posix_memalign(&p, 4096U, size) != 0) {
        return NULL;
    }
    return p;
}

static int mock_page_free(void *ctx, void *addr, size_t size)
{
    (void)ctx;
    (void)size;
    free(addr);
    return 0;
}

static bool test_qsort_r_and_aligned_alloc(void)
{
    int vals[] = {5, -1, 9, 0, 3, -7, 4};
    int desc = -1;
    int asc = 1;
    struct plibc_allocator alloc;
    void *p64;
    void *p4096;

    plibc_qsort_r(vals, 7U, sizeof(vals[0]), cmp_with_dir, &desc);
    CHECK(vals[0] == 9 && vals[1] == 5 && vals[6] == -7);
    plibc_qsort_r(vals, 7U, sizeof(vals[0]), cmp_with_dir, &asc);
    CHECK(vals[0] == -7 && vals[6] == 9);

    plibc_alloc_init(&alloc, mock_page_alloc, mock_page_free, NULL);
    CHECK(plibc_alloc_aligned(&alloc, 0U, 16U) == NULL);
    CHECK(plibc_alloc_aligned(&alloc, 24U, 48U) == NULL);
    p64 = plibc_alloc_aligned(&alloc, 64U, 128U);
    p4096 = plibc_alloc_aligned(&alloc, 4096U, 4096U);
    CHECK(p64 != NULL && ((uintptr_t)p64 % 64U) == 0);
    CHECK(p4096 != NULL && ((uintptr_t)p4096 % 4096U) == 0);
    CHECK(plibc_alloc_validate(&alloc));
    memset(p64, 0x5A, 128U);
    p64 = plibc_alloc_realloc(&alloc, p64, 512U);
    CHECK(p64 != NULL && ((uint8_t *)p64)[0] == 0x5A && ((uint8_t *)p64)[127] == 0x5A);
    CHECK(plibc_alloc_validate(&alloc));
    plibc_alloc_free(&alloc, p64);
    plibc_alloc_free(&alloc, p4096);
    CHECK(alloc.active_allocations == 0 && alloc.mapped_bytes == 0);
    CHECK(plibc_alloc_validate(&alloc));
    return true;
}

/* ---- Mock filesystem for realpath core ---- */

struct mock_fs_entry {
    const char *path;
    enum plibc_rp_kind kind;
    const char *target;
};

struct mock_fs {
    const char *cwd;
    const struct mock_fs_entry *entries;
    size_t count;
};

static bool mfs_getcwd(void *ctx, char *buf, size_t cap, int *err_out)
{
    const struct mock_fs *fs = (const struct mock_fs *)ctx;

    (void)err_out;
    plibc_strlcpy_core(buf, fs->cwd, cap);
    return true;
}

static int mfs_lstat(void *ctx, const char *path, enum plibc_rp_kind *kind_out, int *err_out)
{
    const struct mock_fs *fs = (const struct mock_fs *)ctx;

    for (size_t i = 0; i < fs->count; ++i) {
        if (strcmp(fs->entries[i].path, path) == 0) {
            *kind_out = fs->entries[i].kind;
            return 0;
        }
    }
    *err_out = ENOENT;
    return -1;
}

static int64_t mfs_readlink(void *ctx, const char *path, char *buf, size_t cap, int *err_out)
{
    const struct mock_fs *fs = (const struct mock_fs *)ctx;

    for (size_t i = 0; i < fs->count; ++i) {
        if (strcmp(fs->entries[i].path, path) == 0 && fs->entries[i].kind == PLIBC_RP_SYMLINK) {
            size_t len = strlen(fs->entries[i].target);

            if (len > cap) len = cap;
            memcpy(buf, fs->entries[i].target, len);
            return (int64_t)len;
        }
    }
    *err_out = EINVAL;
    return -1;
}

static bool test_realpath_core(void)
{
    static const struct mock_fs_entry entries[] = {
        {"/", PLIBC_RP_DIR, NULL},
        {"/a", PLIBC_RP_DIR, NULL},
        {"/a/b", PLIBC_RP_DIR, NULL},
        {"/a/b/file", PLIBC_RP_FILE, NULL},
        {"/a/rel_link", PLIBC_RP_SYMLINK, "b/file"},
        {"/a/abs_link", PLIBC_RP_SYMLINK, "/a/b"},
        {"/a/loop1", PLIBC_RP_SYMLINK, "loop2"},
        {"/a/loop2", PLIBC_RP_SYMLINK, "loop1"},
        {"/a/dangling", PLIBC_RP_SYMLINK, "no_such"},
        {"/a/toolong", PLIBC_RP_SYMLINK, "/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
    };
    struct mock_fs fs = {
        .cwd = "/a/b",
        .entries = entries,
        .count = sizeof(entries) / sizeof(entries[0]),
    };
    struct plibc_realpath_ops ops = {
        .ctx = &fs,
        .getcwd_fn = mfs_getcwd,
        .lstat_fn = mfs_lstat,
        .readlink_fn = mfs_readlink,
    };
    char out[256];
    char *alloc_out;
    int err = 0;

    CHECK(plibc_realpath_core("../rel_link", out, sizeof(out), &ops, &err) == out
          && strcmp(out, "/a/b/file") == 0);
    alloc_out = plibc_realpath_core("/a/abs_link/./../b/file", NULL, 256U, &ops, &err);
    CHECK(alloc_out != NULL && strcmp(alloc_out, "/a/b/file") == 0);
    free(alloc_out);
    CHECK(plibc_realpath_core("/a/b/file/", out, sizeof(out), &ops, &err) == NULL
          && err == ENOTDIR);
    CHECK(plibc_realpath_core("/a/rel_link/", out, sizeof(out), &ops, &err) == NULL
          && err == ENOTDIR);
    CHECK(plibc_realpath_core("/a/b/file/..", out, sizeof(out), &ops, &err) == NULL
          && err == ENOTDIR);
    CHECK(plibc_realpath_core("/a/loop1", out, sizeof(out), &ops, &err) == NULL
          && err == ELOOP);
    CHECK(plibc_realpath_core("/a/dangling", out, sizeof(out), &ops, &err) == NULL
          && err == ENOENT);
    /* Finding 1.6: truncated readlink target (len >= path_max) must return ENAMETOOLONG */
    CHECK(plibc_realpath_core("/a/toolong", out, 32U, &ops, &err) == NULL
          && err == ENAMETOOLONG);
    CHECK(plibc_realpath_core("", out, sizeof(out), &ops, &err) == NULL && err == ENOENT);
    CHECK(plibc_realpath_core(NULL, out, sizeof(out), &ops, &err) == NULL && err == EINVAL);
    return true;
}

static bool test_net_dev_iface_parser(void)
{
    static const char host_dev[] =
        "iface state mtu mac ipv4 netmask gw dns ipv6_global ipv6_ll rx_pkts rx_bytes rx_drops tx_pkts tx_bytes\n"
        "lo UP 65536 00:00:00:00:00:00 127.0.0.1 255.0.0.0 0.0.0.0 0.0.0.0 ::1/128 - 4 400 0 4 400\n"
        "eth0 UP 1500 52:54:00:12:34:56 10.0.2.16 255.255.255.0 10.0.2.2 10.0.2.3 - - 1 2 0 3 4\n"
        "wg0 DOWN 1420 00:00:00:00:00:00 0.0.0.0 0.0.0.0 0.0.0.0 0.0.0.0 - - 0 0 0 0 0\n"
        "veth0 UP 1500 02:00:00:00:00:01 10.201.1.1 255.255.255.0 0.0.0.0 0.0.0.0 - - 0 0 0 0 0\n";
    static const char ns_dev[] =
        "iface state mtu mac ipv4 netmask gw dns ipv6_global ipv6_ll rx_pkts rx_bytes rx_drops tx_pkts tx_bytes\n"
        "lo UP 65536 00:00:00:00:00:00 127.0.0.1 255.0.0.0 0.0.0.0 0.0.0.0 ::1/128 - 0 0 0 0 0\n"
        "veth_c UP 1500 02:00:00:00:00:02 10.201.1.2 255.255.255.0 0.0.0.0 0.0.0.0 - - 0 0 0 0 0\n";
    char names[NET_DEV_IFACE_CAP][NET_DEV_NAME_CAP];
    size_t n = plibc_parse_proc_net_dev_ifaces_core(
        host_dev, strlen(host_dev), names, NET_DEV_IFACE_CAP
    );

    CHECK(n == 4U);
    CHECK(strcmp(names[0], "lo") == 0);
    CHECK(strcmp(names[1], "eth0") == 0);
    CHECK(strcmp(names[2], "wg0") == 0);
    CHECK(strcmp(names[3], "veth0") == 0);

    n = plibc_parse_proc_net_dev_ifaces_core(
        ns_dev, strlen(ns_dev), names, NET_DEV_IFACE_CAP
    );
    CHECK(n == 2U);
    CHECK(strcmp(names[0], "lo") == 0 && strcmp(names[1], "veth_c") == 0);
    CHECK(plibc_parse_proc_net_dev_ifaces_core("", 0U, names, 4U) == 0U);
    return true;
}

int main(void)
{
    if (!test_endian_and_uchar()
        || !test_strfmon_and_catalogs()
        || !test_strings_signals_and_qsort_r()
        || !test_qsort_r_and_aligned_alloc()
        || !test_realpath_core()
        || !test_net_dev_iface_parser()) {
        return 1;
    }
    return 0;
}
