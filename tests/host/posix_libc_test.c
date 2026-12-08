#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/posix/posix_core.h"

#define EXPECT_TRUE(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

struct mock_pages {
    size_t alloc_calls;
    size_t free_calls;
    size_t live_bytes;
    bool fail_next;
};

static void *mock_page_alloc(void *ctx_ptr, size_t size)
{
    struct mock_pages *ctx = ctx_ptr;
    void *ptr;

    if (ctx->fail_next || size == 0 || (size % 4096U) != 0) {
        ctx->fail_next = false;
        return NULL;
    }
    ptr = calloc(1, size);
    if (ptr == NULL) {
        return NULL;
    }
    ++ctx->alloc_calls;
    ctx->live_bytes += size;
    return ptr;
}

static int mock_page_free(void *ctx_ptr, void *addr, size_t size)
{
    struct mock_pages *ctx = ctx_ptr;

    if (addr == NULL || size == 0 || ctx->live_bytes < size) {
        return -1;
    }
    ctx->live_bytes -= size;
    ++ctx->free_calls;
    free(addr);
    return 0;
}

static bool test_errno_and_strerror(void)
{
    EXPECT_TRUE(
        micros_posix_errno_from_pm(MICROS_PM_RESULT_OK) == 0
        && micros_posix_errno_from_pm(MICROS_PM_RESULT_NO_CHILD) == MICROS_POSIX_ECHILD
        && micros_posix_errno_from_pm(MICROS_PM_RESULT_NOT_FOUND) == MICROS_POSIX_ESRCH
        && micros_posix_errno_from_pm(MICROS_PM_RESULT_ACCESS) == MICROS_POSIX_EPERM
        && micros_posix_errno_from_pm(MICROS_PM_RESULT_INTERRUPTED) == MICROS_POSIX_EINTR
        && micros_posix_errno_from_pm(MICROS_PM_RESULT_NOT_TTY) == MICROS_POSIX_ENOTTY
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_NOT_FOUND) == MICROS_POSIX_ENOENT
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_EXISTS) == MICROS_POSIX_EEXIST
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_ACCESS) == MICROS_POSIX_EACCES
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_DESCRIPTOR) == MICROS_POSIX_EBADF
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_BROKEN_PIPE) == MICROS_POSIX_EPIPE
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_NO_DEVICE) == MICROS_POSIX_ENXIO
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_AGAIN) == MICROS_POSIX_EAGAIN
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_NOT_EMPTY) == MICROS_POSIX_ENOTEMPTY
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_LOOP) == MICROS_POSIX_ELOOP
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_DEADLK) == MICROS_POSIX_EDEADLK
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_NO_LOCKS) == MICROS_POSIX_ENOLCK
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_OVERFLOW) == MICROS_POSIX_EOVERFLOW
        && strcmp(micros_posix_strerror_text(MICROS_POSIX_EDEADLK), "Resource deadlock avoided") == 0
        && strcmp(micros_posix_strerror_text(MICROS_POSIX_ENOLCK), "No locks available") == 0
        && micros_posix_errno_from_vm(MICROS_VM_USER_RESULT_NO_SPACE) == MICROS_POSIX_ENOMEM
        && micros_posix_errno_from_client(MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT)
            == MICROS_POSIX_EINVAL
        && strcmp(micros_posix_strerror_text(MICROS_POSIX_ENOENT), "No such file or directory") == 0
        && strcmp(micros_posix_strerror_text(9999), "Unknown error") == 0
    );
    return true;
}

static uint64_t lcg_next(uint64_t *state)
{
    *state = *state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return *state >> 32;
}

static bool test_allocator_unit_and_randomized(void)
{
    struct mock_pages pages = {0};
    struct micros_posix_allocator alloc;
    struct {
        uint8_t *ptr;
        size_t size;
        uint8_t tag;
    } slots[64];
    uint64_t seed = UINT64_C(0x123456789abcdef0);
    uint64_t rng = seed;

    memset(slots, 0, sizeof(slots));
    micros_posix_alloc_init(&alloc, mock_page_alloc, mock_page_free, &pages);

    /* Basic edge cases: calloc overflow, malloc(0), large block, shrink/grow realloc, OOM. */
    EXPECT_TRUE(micros_posix_alloc_calloc(&alloc, SIZE_MAX / 2U + 2U, 4) == NULL);
    {
        void *p0 = micros_posix_alloc_malloc(&alloc, 0);
        void *big = micros_posix_alloc_malloc(&alloc, 12000);
        uint8_t *z = micros_posix_alloc_calloc(&alloc, 32, 8);

        EXPECT_TRUE(p0 != NULL && ((uintptr_t)p0 % 16U) == 0);
        EXPECT_TRUE(big != NULL && ((uintptr_t)big % 16U) == 0);
        EXPECT_TRUE(z != NULL && ((uintptr_t)z % 16U) == 0);
        for (size_t i = 0; i < 256; ++i) {
            EXPECT_TRUE(z[i] == 0);
        }
        micros_posix_alloc_free(&alloc, p0);
        micros_posix_alloc_free(&alloc, big);
        micros_posix_alloc_free(&alloc, z);
        EXPECT_TRUE(
            micros_posix_alloc_validate(&alloc)
            && alloc.active_allocations == 0
            && alloc.mapped_bytes == 0
            && pages.live_bytes == 0
        );
    }

    /* Randomized 5,000-op stress model verifying alignment, data integrity, and 100% reclaim! */
    for (size_t step = 0; step < 5000; ++step) {
        size_t idx = (size_t)(lcg_next(&rng) % 64U);
        uint64_t op = lcg_next(&rng) % 4U;

        if (slots[idx].ptr == NULL) {
            size_t sz = (lcg_next(&rng) % 10U == 0)
                ? (size_t)(9000 + (lcg_next(&rng) % 8000U))
                : (size_t)(1 + (lcg_next(&rng) % 1024U));
            uint8_t tag = (uint8_t)((step & 0x7fU) | 1U);
            uint8_t *p = (op == 0)
                ? micros_posix_alloc_calloc(&alloc, 1, sz)
                : micros_posix_alloc_malloc(&alloc, sz);

            if (p == NULL || ((uintptr_t)p % 16U) != 0) {
                fprintf(stderr, "alloc fail seed=0x%" PRIx64 " step=%zu\n", seed, step);
                return false;
            }
            memset(p, tag, sz);
            slots[idx].ptr = p;
            slots[idx].size = sz;
            slots[idx].tag = tag;
        } else if (op == 0 || op == 1) {
            for (size_t i = 0; i < slots[idx].size; ++i) {
                if (slots[idx].ptr[i] != slots[idx].tag) {
                    fprintf(stderr, "corruption seed=0x%" PRIx64 " step=%zu\n", seed, step);
                    return false;
                }
            }
            micros_posix_alloc_free(&alloc, slots[idx].ptr);
            slots[idx].ptr = NULL;
            slots[idx].size = 0;
        } else {
            size_t new_sz = (lcg_next(&rng) % 8U == 0)
                ? (size_t)(9500 + (lcg_next(&rng) % 4000U))
                : (size_t)(1 + (lcg_next(&rng) % 1500U));
            size_t min_sz = slots[idx].size < new_sz ? slots[idx].size : new_sz;
            uint8_t *np = micros_posix_alloc_realloc(&alloc, slots[idx].ptr, new_sz);

            if (np == NULL || ((uintptr_t)np % 16U) != 0) {
                fprintf(stderr, "realloc fail seed=0x%" PRIx64 " step=%zu\n", seed, step);
                return false;
            }
            for (size_t i = 0; i < min_sz; ++i) {
                if (np[i] != slots[idx].tag) {
                    fprintf(stderr, "realloc data mismatch seed=0x%" PRIx64 " step=%zu\n", seed, step);
                    return false;
                }
            }
            memset(np, slots[idx].tag, new_sz);
            slots[idx].ptr = np;
            slots[idx].size = new_sz;
        }
        if ((step % 50U) == 0 && !micros_posix_alloc_validate(&alloc)) {
            fprintf(stderr, "validate fail seed=0x%" PRIx64 " step=%zu\n", seed, step);
            return false;
        }
    }
    for (size_t i = 0; i < 64; ++i) {
        if (slots[i].ptr != NULL) {
            micros_posix_alloc_free(&alloc, slots[i].ptr);
        }
    }
    EXPECT_TRUE(
        micros_posix_alloc_validate(&alloc)
        && alloc.active_allocations == 0
        && alloc.mapped_bytes == 0
        && pages.live_bytes == 0
        && pages.alloc_calls == pages.free_calls
    );

    /* Explicit OOM coverage: malloc/calloc/realloc fail cleanly without corrupting live blocks. */
    {
        void *live;
        void *oom;

        pages.fail_next = true;
        EXPECT_TRUE(micros_posix_alloc_malloc(&alloc, 64) == NULL && micros_posix_alloc_validate(&alloc));
        pages.fail_next = true;
        EXPECT_TRUE(micros_posix_alloc_calloc(&alloc, 8, 8) == NULL && micros_posix_alloc_validate(&alloc));

        live = micros_posix_alloc_malloc(&alloc, 64);
        EXPECT_TRUE(live != NULL);
        memset(live, 0x5a, 64);
        pages.fail_next = true;
        oom = micros_posix_alloc_realloc(&alloc, live, 20000);
        EXPECT_TRUE(oom == NULL && ((uint8_t *)live)[0] == 0x5a && ((uint8_t *)live)[63] == 0x5a);
        EXPECT_TRUE(micros_posix_alloc_validate(&alloc));
        micros_posix_alloc_free(&alloc, live);
        EXPECT_TRUE(
            micros_posix_alloc_validate(&alloc)
            && alloc.active_allocations == 0
            && alloc.mapped_bytes == 0
            && pages.live_bytes == 0
        );
    }
    return true;
}

static bool test_vsnprintf_and_snprintf(void)
{
    char buf[128];
    int n;

    n = micros_posix_snprintf(buf, sizeof(buf), "%d %+d %u %#x %08X %o", -42, 7, 100U, 0x2aU, 0xbeefU, 0755U);
    EXPECT_TRUE(n > 0 && strcmp(buf, "-42 +7 100 0x2a 0000BEEF 755") == 0);

    n = micros_posix_snprintf(buf, sizeof(buf), "|%-6s|%6.3s|%c|%%|", "hi", "abcdef", 'Z');
    EXPECT_TRUE(n > 0 && strcmp(buf, "|hi    |   abc|Z|%|") == 0);

    n = micros_posix_snprintf(
        buf, sizeof(buf), "%lld %llu %zu %td %jd %ju",
        (long long)INT64_MIN, (unsigned long long)UINT64_MAX,
        (size_t)4096, (ptrdiff_t)-17, (intmax_t)-99, (uintmax_t)123456
    );
    EXPECT_TRUE(n > 0 && strcmp(buf, "-9223372036854775808 18446744073709551615 4096 -17 -99 123456") == 0);

    /* C17 %#o precision rules: # adds '0' only if precision doesn't already guarantee one. */
    n = micros_posix_snprintf(buf, sizeof(buf), "%#.4o %#.1o %#.0o %#o", 7U, 7U, 0U, 0U);
    EXPECT_TRUE(n > 0 && strcmp(buf, "0007 07 0 0") == 0);

    /* Huge width/precision strings clamp cleanly without signed overflow UB. */
    n = micros_posix_snprintf(buf, sizeof(buf), "%.99999999999999999999s", "ok");
    EXPECT_TRUE(n == 2 && strcmp(buf, "ok") == 0);

    /* Truncation returns full untruncated length and NUL-terminates cleanly. */
    n = micros_posix_snprintf(buf, 6, "hello world");
    EXPECT_TRUE(n == 11 && strcmp(buf, "hello") == 0);
    n = micros_posix_snprintf(NULL, 0, "length=%d", 12345);
    EXPECT_TRUE(n == 12);
    return true;
}

static int cmp_ints(const void *a, const void *b)
{
    int va = *(const int *)a;
    int vb = *(const int *)b;

    return (va > vb) - (va < vb);
}

static bool test_strtol_sort_getopt_and_path(void)
{
    char *end = NULL;
    int err = 0;
    int vals[] = {42, -7, 100, 0, 15, -99, 15, 3};
    int key = 15;
    int missing = 16;
    char norm[64];

    EXPECT_TRUE(
        micros_posix_strtoll("  -0x2a_rest", &end, 0, &err) == -42
        && err == 0 && strcmp(end, "_rest") == 0
        && micros_posix_strtoll("0755", &end, 0, &err) == 0755 && err == 0
        && micros_posix_strtoll("999999999999999999999999", &end, 10, &err) == INT64_MAX
        && err == MICROS_POSIX_ERANGE
        && micros_posix_strtoll("-999999999999999999999999", &end, 10, &err) == INT64_MIN
        && err == MICROS_POSIX_ERANGE
        && micros_posix_strtoull("18446744073709551615", &end, 10, &err) == UINT64_MAX
        && err == 0
        && micros_posix_strtoull("18446744073709551616", &end, 10, &err) == UINT64_MAX
        && err == MICROS_POSIX_ERANGE
    );

    micros_posix_qsort(vals, sizeof(vals) / sizeof(vals[0]), sizeof(vals[0]), cmp_ints);
    for (size_t i = 1; i < sizeof(vals) / sizeof(vals[0]); ++i) {
        EXPECT_TRUE(vals[i - 1] <= vals[i]);
    }
    EXPECT_TRUE(
        micros_posix_bsearch(&key, vals, sizeof(vals) / sizeof(vals[0]), sizeof(vals[0]), cmp_ints) != NULL
        && micros_posix_bsearch(&missing, vals, sizeof(vals) / sizeof(vals[0]), sizeof(vals[0]), cmp_ints) == NULL
    );

    {
        char a0[] = "prog", a1[] = "-ab", a2[] = "-f", a3[] = "file.txt", a4[] = "--", a5[] = "-x";
        char *argv[] = {a0, a1, a2, a3, a4, a5, NULL};
        struct micros_posix_getopt_state gs = {.optind = 1};

        EXPECT_TRUE(
            micros_posix_getopt(6, argv, "abf:", &gs) == 'a'
            && micros_posix_getopt(6, argv, "abf:", &gs) == 'b'
            && micros_posix_getopt(6, argv, "abf:", &gs) == 'f'
            && strcmp(gs.optarg, "file.txt") == 0
            && micros_posix_getopt(6, argv, "abf:", &gs) == -1
            && gs.optind == 5 && strcmp(argv[gs.optind], "-x") == 0
        );

        /* Regression: resetting optind = 1 after stopping mid-cluster must not OOB-read new argv. */
        {
            char b0[] = "p1", b1[] = "-?foo";
            char *argv1[] = {b0, b1, NULL};
            char c0[] = "p2", c1[] = "a";
            char *argv2[] = {c0, c1, NULL};
            char d0[] = "p3", d1[] = "-x";
            char *argv3[] = {d0, d1, NULL};

            gs.optind = 1;
            EXPECT_TRUE(micros_posix_getopt(2, argv1, "a", &gs) == '?' && gs.subind == 2);
            gs.optind = 1;
            EXPECT_TRUE(micros_posix_getopt(2, argv2, "a", &gs) == -1 && gs.optind == 1);
            gs.optind = 1;
            EXPECT_TRUE(micros_posix_getopt(2, argv3, "x", &gs) == 'x' && gs.optind == 2);
        }
    }

    EXPECT_TRUE(
        micros_posix_normalize_path("/a/b", "../c/./d/", norm, sizeof(norm))
        && strcmp(norm, "/a/c/d") == 0
        && micros_posix_normalize_path("/a/b", "../../../../", norm, sizeof(norm))
        && strcmp(norm, "/") == 0
        && micros_posix_normalize_path("/a/b", "/x//y/../z", norm, sizeof(norm))
        && strcmp(norm, "/x/z") == 0
    );
    return true;
}

int main(void)
{
    if (
        !test_errno_and_strerror()
        || !test_allocator_unit_and_randomized()
        || !test_vsnprintf_and_snprintf()
        || !test_strtol_sort_getopt_and_path()
    ) {
        return 1;
    }
    puts("POSIX libc core tests passed");
    return 0;
}
