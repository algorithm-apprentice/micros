#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/posix/posix_aio_core.h"
#include "lib/posix/posix_core.h"
#include "lib/posix/posix_ipc_core.h"
#include "lib/posix/posix_net_core.h"
#include "lib/posix/posix_pthread_core.h"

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
    size_t max_single_bytes;
    bool fail_next;
};

static void *mock_page_alloc(void *ctx_ptr, size_t size)
{
    struct mock_pages *ctx = ctx_ptr;
    void *ptr;

    if (ctx->fail_next || size == 0 || (size % 4096U) != 0
        || (ctx->max_single_bytes != 0U && size > ctx->max_single_bytes)) {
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
        && micros_posix_errno_from_vfs(MICROS_VFS_RESULT_PERM) == MICROS_POSIX_EPERM
        && micros_posix_errno_from_vfs((enum micros_vfs_result)INT_MIN) == MICROS_POSIX_EINVAL
        && micros_posix_errno_from_pm((enum micros_pm_result)INT_MIN) == MICROS_POSIX_EINVAL
        && micros_posix_errno_from_vm((enum micros_vm_user_result)INT_MIN) == MICROS_POSIX_EINVAL
        && strcmp(micros_posix_strerror_text(MICROS_POSIX_EDEADLK), "Resource deadlock avoided") == 0
        && strcmp(micros_posix_strerror_text(MICROS_POSIX_ENOLCK), "No locks available") == 0
        && strcmp(micros_posix_strerror_text(MICROS_POSIX_EMSGSIZE), "Message too long") == 0
        && strcmp(micros_posix_strerror_text(MICROS_POSIX_ETIMEDOUT), "Connection timed out") == 0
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

    /* ADR-0258: geometric chunk growth (2 MiB allocated in <= 12 chunks, NOT 128+!),
     * OOM chunk step-down under tight single-mapping cap, and in-place forward-coalescing realloc. */
    {
        void *ptrs[512];
        size_t start_calls = pages.alloc_calls;

        for (size_t i = 0U; i < 512U; ++i) {
            ptrs[i] = micros_posix_alloc_malloc(&alloc, 4096U);
            EXPECT_TRUE(ptrs[i] != NULL);
            memset(ptrs[i], (int)(i & 0xffU), 4096U);
        }
        EXPECT_TRUE(micros_posix_alloc_validate(&alloc));
        EXPECT_TRUE(pages.alloc_calls - start_calls <= 12U);
        for (size_t i = 0U; i < 512U; ++i) {
            EXPECT_TRUE(((uint8_t *)ptrs[i])[0] == (uint8_t)(i & 0xffU));
            micros_posix_alloc_free(&alloc, ptrs[i]);
        }
        EXPECT_TRUE(micros_posix_alloc_validate(&alloc) && alloc.mapped_bytes == 0U);

        /* Step-down fallback when OS rejects chunks > 32 KiB (e.g. tight RLIMIT_AS). */
        pages.max_single_bytes = 32768U;
        for (size_t i = 0U; i < 64U; ++i) {
            ptrs[i] = micros_posix_alloc_malloc(&alloc, 1024U);
            EXPECT_TRUE(ptrs[i] != NULL);
        }
        EXPECT_TRUE(micros_posix_alloc_validate(&alloc));
        for (size_t i = 0U; i < 64U; ++i) {
            micros_posix_alloc_free(&alloc, ptrs[i]);
        }
        pages.max_single_bytes = 0U;
        EXPECT_TRUE(micros_posix_alloc_validate(&alloc) && alloc.mapped_bytes == 0U);

        /* In-place forward-coalescing realloc: p1 followed by freed p2 grows in-place! */
        uint8_t *p1 = micros_posix_alloc_malloc(&alloc, 128U);
        uint8_t *p2 = micros_posix_alloc_malloc(&alloc, 256U);
        uint8_t *p3 = micros_posix_alloc_malloc(&alloc, 64U);
        EXPECT_TRUE(p1 != NULL && p2 != NULL && p3 != NULL);
        memset(p1, 0x3c, 128U);
        micros_posix_alloc_free(&alloc, p2);
        uint8_t *p1_grown = micros_posix_alloc_realloc(&alloc, p1, 300U);
        EXPECT_TRUE(p1_grown == p1 && p1_grown[0] == 0x3c && p1_grown[127] == 0x3c);
        EXPECT_TRUE(micros_posix_alloc_validate(&alloc));
        micros_posix_alloc_free(&alloc, p1_grown);
        micros_posix_alloc_free(&alloc, p3);
        EXPECT_TRUE(
            micros_posix_alloc_validate(&alloc)
            && alloc.active_allocations == 0U
            && alloc.mapped_bytes == 0U
            && pages.live_bytes == 0U
        );

        /* Review regression (Finding 1): >16 smaller free blocks at the head of a bin must not
         * cause false OOM when a fitting block sits deeper in the same bin and mmap fails. */
        {
            void *b[19];
            void *g[19];
            void *drain[128];
            size_t drain_n = 0U;

            b[0] = micros_posix_alloc_malloc(&alloc, 240U);
            g[0] = micros_posix_alloc_malloc(&alloc, 16U);
            EXPECT_TRUE(b[0] != NULL && g[0] != NULL);
            for (size_t i = 1U; i < 19U; ++i) {
                b[i] = micros_posix_alloc_malloc(&alloc, 128U);
                g[i] = micros_posix_alloc_malloc(&alloc, 16U);
                EXPECT_TRUE(b[i] != NULL && g[i] != NULL);
            }
            /* Drain all higher bins (>= bin 4) so higher == 0 when probing bin 3. */
            while ((alloc.free_mask & ~UINT32_C(0x0f)) != 0U && drain_n < 128U) {
                drain[drain_n] = micros_posix_alloc_malloc(&alloc, 256U);
                EXPECT_TRUE(drain[drain_n] != NULL);
                ++drain_n;
            }
            EXPECT_TRUE((alloc.free_mask & ~UINT32_C(0x0f)) == 0U);
            /* Free b[0] (240B) first, then 18 smaller (128B) blocks LIFO ahead of it in bin 3. */
            for (size_t i = 0U; i < 19U; ++i) {
                micros_posix_alloc_free(&alloc, b[i]);
            }
            pages.max_single_bytes = 1U;
            void *hit = micros_posix_alloc_malloc(&alloc, 240U);
            pages.max_single_bytes = 0U;
            EXPECT_TRUE(hit == b[0] && micros_posix_alloc_validate(&alloc));
            micros_posix_alloc_free(&alloc, hit);
            for (size_t i = 0U; i < drain_n; ++i) micros_posix_alloc_free(&alloc, drain[i]);
            for (size_t i = 0U; i < 19U; ++i) micros_posix_alloc_free(&alloc, g[i]);
            EXPECT_TRUE(
                micros_posix_alloc_validate(&alloc)
                && alloc.active_allocations == 0U
                && alloc.mapped_bytes == 0U
                && pages.live_bytes == 0U
            );
        }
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

static bool test_sem_and_mq_core_and_randomized_model(void)
{
    struct micros_posix_sem_state sem;
    int val = -1;
    char path[64];

    /* 1. IPC name validation */
    EXPECT_TRUE(
        micros_posix_ipc_format_path("/ok1", "/.sem_", path, sizeof(path)) == 0
        && strcmp(path, "/.sem_ok1") == 0
        && micros_posix_ipc_format_path("noslash", "/.sem_", path, sizeof(path)) == MICROS_POSIX_EINVAL
        && micros_posix_ipc_format_path("/", "/.sem_", path, sizeof(path)) == MICROS_POSIX_EINVAL
        && micros_posix_ipc_format_path("/.", "/.sem_", path, sizeof(path)) == MICROS_POSIX_EINVAL
        && micros_posix_ipc_format_path("/..", "/.sem_", path, sizeof(path)) == MICROS_POSIX_EINVAL
        && micros_posix_ipc_format_path("/a/b", "/.sem_", path, sizeof(path)) == MICROS_POSIX_EINVAL
        && micros_posix_ipc_format_path(
            "/012345678901234567890123456789012345678901234567891", "/.sem_", path, sizeof(path)
        ) == MICROS_POSIX_ENAMETOOLONG
    );

    /* 2. Semaphore state machine: init, trywait, post, EOVERFLOW, EBUSY destroy */
    EXPECT_TRUE(
        micros_posix_sem_init_state(&sem, true, (unsigned int)MICROS_POSIX_SEM_VALUE_MAX + 1U)
            == MICROS_POSIX_EINVAL
        && micros_posix_sem_init_state(&sem, true, 1) == 0
        && micros_posix_sem_getvalue_state(&sem, &val) == 0 && val == 1
        && micros_posix_sem_trywait_state(&sem) == 0
        && micros_posix_sem_getvalue_state(&sem, &val) == 0 && val == 0
        && micros_posix_sem_trywait_state(&sem) == MICROS_POSIX_EAGAIN
        && micros_posix_sem_post_state(&sem) == 0
        && micros_posix_sem_getvalue_state(&sem, &val) == 0 && val == 1
    );
    sem.value = MICROS_POSIX_SEM_VALUE_MAX;
    EXPECT_TRUE(micros_posix_sem_post_state(&sem) == MICROS_POSIX_EOVERFLOW);
    sem.waiters = 1;
    EXPECT_TRUE(micros_posix_sem_destroy_state(&sem) == MICROS_POSIX_EBUSY);
    sem.waiters = 0;
    EXPECT_TRUE(
        micros_posix_sem_destroy_state(&sem) == 0
        && micros_posix_sem_trywait_state(&sem) == MICROS_POSIX_EINVAL
    );

    /* 3. Message queue unit + notification suppression + 1,000-step randomized priority model */
    {
        static _Alignas(8) uint8_t backing[MICROS_POSIX_MQ_SHM_MAX_BYTES];
        struct micros_posix_mq_shm *shm = (struct micros_posix_mq_shm *)backing;
        size_t map_bytes = 0;
        uint32_t stride = 0;
        int64_t npid = 0;
        uint32_t nsig = 0;
        int64_t exist_pid = 0;
        char buf[64];
        unsigned int prio = 0;
        size_t rlen = 0;

        EXPECT_TRUE(
            !micros_posix_mq_compute_size(0, 16, &map_bytes, &stride)
            && !micros_posix_mq_compute_size(33, 16, &map_bytes, &stride)
            && !micros_posix_mq_compute_size(10, 0, &map_bytes, &stride)
            && micros_posix_mq_compute_size(10, 256, &map_bytes, &stride) && map_bytes == 4096
            && micros_posix_mq_init_shm(shm, 8, 32) == 0
        );
        EXPECT_TRUE(
            micros_posix_mq_try_send(shm, "x", 33, 0, &npid, &nsig) == MICROS_POSIX_EMSGSIZE
            && micros_posix_mq_try_send(shm, "x", 1, MICROS_POSIX_MQ_PRIO_MAX, &npid, &nsig)
                == MICROS_POSIX_EINVAL
            && micros_posix_mq_try_receive(shm, buf, 16, &prio, &rlen) == MICROS_POSIX_EMSGSIZE
            && micros_posix_mq_try_receive(shm, buf, 32, &prio, &rlen) == MICROS_POSIX_EAGAIN
        );

        /* Notification: EBUSY on duplicate, suppressed when recv_waiters > 0, fires & clears on 0->1! */
        EXPECT_TRUE(
            micros_posix_mq_notify_set(shm, 10, 100, true, 10, 0, &exist_pid) == 0
            && micros_posix_mq_notify_set(shm, 11, 101, true, 12, 0, &exist_pid) == MICROS_POSIX_EBUSY
            && exist_pid == 10
        );
        shm->recv_waiters = 1;
        EXPECT_TRUE(
            micros_posix_mq_try_send(shm, "A", 1, 1, &npid, &nsig) == 0
            && npid == 0 && nsig == 0 && shm->notify_pid == 10
            && micros_posix_mq_try_receive(shm, buf, 32, &prio, &rlen) == 0
        );
        shm->recv_waiters = 0;
        EXPECT_TRUE(
            micros_posix_mq_try_send(shm, "B", 1, 2, &npid, &nsig) == 0
            && npid == 10 && nsig == 10 && shm->notify_pid == 0
            && micros_posix_mq_try_receive(shm, buf, 32, &prio, &rlen) == 0
        );
        /* Close of non-owner does not clear; close of owner clears! */
        EXPECT_TRUE(micros_posix_mq_notify_set(shm, 10, 200, true, 12, 0, &exist_pid) == 0);
        micros_posix_mq_clear_owner_notify(shm, 11, 200);
        EXPECT_TRUE(shm->notify_pid == 10);
        micros_posix_mq_clear_owner_notify(shm, 10, 200);
        EXPECT_TRUE(shm->notify_pid == 0);

        /* Explicit deregistration (own vs non-owner) and stale-registrant PID reclaim! */
        EXPECT_TRUE(micros_posix_mq_notify_set(shm, 20, 300, true, 10, 0, &exist_pid) == 0);
        EXPECT_TRUE(micros_posix_mq_notify_set(shm, 21, 301, false, 0, 0, NULL) == 0);
        EXPECT_TRUE(shm->notify_pid == 20);
        EXPECT_TRUE(micros_posix_mq_notify_set(shm, 20, 300, false, 0, 0, NULL) == 0);
        EXPECT_TRUE(shm->notify_pid == 0);
        EXPECT_TRUE(micros_posix_mq_notify_set(shm, 22, 302, true, 10, 0, &exist_pid) == 0);
        micros_posix_mq_reclaim_stale_notify(shm, 99);
        EXPECT_TRUE(shm->notify_pid == 22);
        micros_posix_mq_reclaim_stale_notify(shm, 22);
        EXPECT_TRUE(shm->notify_pid == 0);

        /* 1,000-step replayable randomized priority-queue model vs exact reference oracle! */
        struct ref_msg {
            bool used;
            unsigned int prio;
            uint64_t seq;
            size_t len;
            uint8_t data[32];
        } ref[8];
        memset(ref, 0, sizeof(ref));
        const uint64_t seed = UINT64_C(0x50150000c0ffee01);
        uint64_t rng = seed;
        uint64_t ref_seq = 0;
        size_t ref_count = 0;

        for (unsigned int step = 0; step < 1000U; ++step) {
            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            bool do_send = ((rng >> 62) & 1U) == 0 || ref_count == 0;
            if (ref_count == 8 && ((rng >> 61) & 1U) != 0) {
                do_send = false;
            }
            if (do_send) {
                unsigned int p = (unsigned int)((rng >> 16) % MICROS_POSIX_MQ_PRIO_MAX);
                size_t l = (size_t)((rng >> 24) % 33U);
                uint8_t msg[32];
                for (size_t k = 0; k < l; ++k) {
                    msg[k] = (uint8_t)((step + k * 7U) & 0xffU);
                }
                int rc = micros_posix_mq_try_send(shm, msg, l, p, &npid, &nsig);
                if (ref_count == 8) {
                    if (rc != MICROS_POSIX_EAGAIN) {
                        fprintf(
                            stderr,
                            "mq model seed=0x%" PRIx64 " step=%u op=send(full) rc=%d\n",
                            seed, step, rc
                        );
                        return false;
                    }
                } else {
                    if (rc != 0) {
                        fprintf(
                            stderr,
                            "mq model seed=0x%" PRIx64 " step=%u op=send(p=%u,l=%zu) rc=%d\n",
                            seed, step, p, l, rc
                        );
                        return false;
                    }
                    for (size_t s = 0; s < 8; ++s) {
                        if (!ref[s].used) {
                            ref[s].used = true;
                            ref[s].prio = p;
                            ref[s].seq = ++ref_seq;
                            ref[s].len = l;
                            if (l != 0) memcpy(ref[s].data, msg, l);
                            ++ref_count;
                            break;
                        }
                    }
                }
            } else {
                int rc = micros_posix_mq_try_receive(shm, buf, 32, &prio, &rlen);
                if (ref_count == 0) {
                    if (rc != MICROS_POSIX_EAGAIN) {
                        fprintf(
                            stderr,
                            "mq model seed=0x%" PRIx64 " step=%u op=recv(empty) rc=%d\n",
                            seed, step, rc
                        );
                        return false;
                    }
                } else {
                    size_t best = 8;
                    for (size_t s = 0; s < 8; ++s) {
                        if (!ref[s].used) continue;
                        if (best == 8 || ref[s].prio > ref[best].prio
                            || (ref[s].prio == ref[best].prio && ref[s].seq < ref[best].seq)) {
                            best = s;
                        }
                    }
                    if (rc != 0 || best >= 8 || prio != ref[best].prio || rlen != ref[best].len
                        || (rlen != 0 && memcmp(buf, ref[best].data, rlen) != 0)) {
                        fprintf(
                            stderr,
                            "mq model seed=0x%" PRIx64 " step=%u op=recv rc=%d got=(%u,%zu)\n",
                            seed, step, rc, prio, rlen
                        );
                        return false;
                    }
                    ref[best].used = false;
                    --ref_count;
                }
            }
            if (shm->curmsgs != ref_count) {
                fprintf(
                    stderr,
                    "mq model seed=0x%" PRIx64 " step=%u curmsgs=%u ref=%zu\n",
                    seed, step, shm->curmsgs, ref_count
                );
                return false;
            }
        }
    }
    return true;
}

struct tls_dtor_ctx {
    struct micros_pthread_tls_table *table;
    struct micros_pthread_tls_values *vals;
    uint32_t key;
    int calls;
};

static void tls_test_dtor(void *arg)
{
    struct tls_dtor_ctx *ctx = (struct tls_dtor_ctx *)arg;

    ++ctx->calls;
    if (ctx->calls < 2) {
        (void)micros_pthread_tls_set_state(ctx->table, ctx->vals, ctx->key, ctx);
    }
}

static bool test_pthread_sync_and_tls_core_and_model(void)
{
    /* 1. Mutex: static zero-init, NORMAL, ERRORCHECK, RECURSIVE, waiters EBUSY. */
    {
        struct micros_pthread_mutex_state m = {0};

        EXPECT_TRUE(micros_pthread_mutex_try_lock_state(&m, 10, false) == 0);
        EXPECT_TRUE(micros_pthread_mutex_try_lock_state(&m, 10, false) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_mutex_try_lock_state(&m, 20, true) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_mutex_destroy_state(&m) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_mutex_unlock_state(&m, 20) == MICROS_POSIX_EPERM);
        EXPECT_TRUE(micros_pthread_mutex_unlock_state(&m, 10) == 0);
        EXPECT_TRUE(micros_pthread_mutex_unlock_state(&m, 10) == MICROS_POSIX_EPERM);
        micros_pthread_mutex_waiter_adjust(&m, 1);
        EXPECT_TRUE(micros_pthread_mutex_destroy_state(&m) == MICROS_POSIX_EBUSY);
        micros_pthread_mutex_waiter_adjust(&m, -1);
        EXPECT_TRUE(micros_pthread_mutex_destroy_state(&m) == 0);

        EXPECT_TRUE(
            micros_pthread_mutex_init_state(
                &m, MICROS_PTHREAD_MUTEX_ERRORCHECK, MICROS_PTHREAD_PROCESS_SHARED
            ) == 0
            && micros_pthread_mutex_try_lock_state(&m, 10, true) == 0
            && micros_pthread_mutex_try_lock_state(&m, 10, false) == MICROS_POSIX_EBUSY
            && micros_pthread_mutex_try_lock_state(&m, 10, true) == MICROS_POSIX_EDEADLK
            && micros_pthread_mutex_unlock_state(&m, 20) == MICROS_POSIX_EPERM
            && micros_pthread_mutex_unlock_state(&m, 10) == 0
            && micros_pthread_mutex_destroy_state(&m) == 0
        );

        EXPECT_TRUE(
            micros_pthread_mutex_init_state(
                &m, MICROS_PTHREAD_MUTEX_RECURSIVE, MICROS_PTHREAD_PROCESS_PRIVATE
            ) == 0
            && micros_pthread_mutex_try_lock_state(&m, 10, true) == 0
            && micros_pthread_mutex_try_lock_state(&m, 10, false) == 0
            && micros_pthread_mutex_try_lock_state(&m, 20, true) == MICROS_POSIX_EBUSY
            && micros_pthread_mutex_unlock_state(&m, 10) == 0
            && m.recursion == 1
            && micros_pthread_mutex_unlock_state(&m, 10) == 0
            && m.recursion == 0
            && micros_pthread_mutex_destroy_state(&m) == 0
        );
    }

    /* 2. Condvar: no signal stealing by later arrivals, broadcast, abort clamp, EBUSY destroy. */
    {
        struct micros_pthread_cond_state c = {0};
        uint32_t s1 = 0, b1 = 0, s2 = 0, b2 = 0, s3 = 0, b3 = 0;
        bool woke = false;

        EXPECT_TRUE(micros_pthread_cond_enter_wait(&c, &s1, &b1) == 0);
        EXPECT_TRUE(micros_pthread_cond_destroy_state(&c) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_cond_signal_state(&c) == 0);
        /* Waiter 2 arrives AFTER signal -> must NOT steal Waiter 1's signal! */
        EXPECT_TRUE(micros_pthread_cond_enter_wait(&c, &s2, &b2) == 0);
        EXPECT_TRUE(micros_pthread_cond_try_consume_wake(&c, s2, b2, &woke) == 0 && !woke);
        EXPECT_TRUE(micros_pthread_cond_try_consume_wake(&c, s1, b1, &woke) == 0 && woke);
        /* Waiter 3 joins Waiter 2; broadcast wakes both and NOT a later Waiter 4. */
        EXPECT_TRUE(micros_pthread_cond_enter_wait(&c, &s3, &b3) == 0);
        EXPECT_TRUE(micros_pthread_cond_broadcast_state(&c) == 0);
        uint32_t s4 = 0, b4 = 0;
        EXPECT_TRUE(micros_pthread_cond_enter_wait(&c, &s4, &b4) == 0);
        EXPECT_TRUE(micros_pthread_cond_try_consume_wake(&c, s4, b4, &woke) == 0 && !woke);
        EXPECT_TRUE(micros_pthread_cond_try_consume_wake(&c, s2, b2, &woke) == 0 && woke);
        EXPECT_TRUE(micros_pthread_cond_try_consume_wake(&c, s3, b3, &woke) == 0 && woke);
        micros_pthread_cond_abort_wait(&c);
        EXPECT_TRUE(c.waiters == 0 && c.signal_credit == 0);
        EXPECT_TRUE(micros_pthread_cond_destroy_state(&c) == 0);
    }

    /* 3. RWLock: concurrent readers, writer preference, EDEADLK, EPERM, EBUSY. */
    {
        struct micros_pthread_rwlock_state rw = {0};

        EXPECT_TRUE(micros_pthread_rwlock_try_rdlock_state(&rw, 1, true) == 0);
        EXPECT_TRUE(micros_pthread_rwlock_try_rdlock_state(&rw, 2, true) == 0);
        EXPECT_TRUE(micros_pthread_rwlock_try_wrlock_state(&rw, 3, true) == MICROS_POSIX_EBUSY);
        micros_pthread_rwlock_waiter_adjust(&rw, true, 1);
        /* Writer preference blocks new readers while a writer waits! */
        EXPECT_TRUE(micros_pthread_rwlock_try_rdlock_state(&rw, 4, false) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_rwlock_unlock_state(&rw, 1) == 0);
        EXPECT_TRUE(micros_pthread_rwlock_unlock_state(&rw, 2) == 0);
        micros_pthread_rwlock_waiter_adjust(&rw, true, -1);
        EXPECT_TRUE(micros_pthread_rwlock_try_wrlock_state(&rw, 3, true) == 0);
        EXPECT_TRUE(micros_pthread_rwlock_try_wrlock_state(&rw, 3, true) == MICROS_POSIX_EDEADLK);
        EXPECT_TRUE(micros_pthread_rwlock_try_rdlock_state(&rw, 3, true) == MICROS_POSIX_EDEADLK);
        EXPECT_TRUE(micros_pthread_rwlock_unlock_state(&rw, 4) == MICROS_POSIX_EPERM);
        EXPECT_TRUE(micros_pthread_rwlock_unlock_state(&rw, 3) == 0);
        EXPECT_TRUE(micros_pthread_rwlock_destroy_state(&rw) == 0);
    }

    /* 4. Barrier (reusable generations + active_waiters destroy guard) & Spinlock. */
    {
        struct micros_pthread_barrier_state b;
        struct micros_pthread_spin_state sp;
        bool serial = false;
        uint32_t g1 = 0, g2 = 0, g3 = 0;

        EXPECT_TRUE(micros_pthread_barrier_init_state(&b, 0, 0) == MICROS_POSIX_EINVAL);
        EXPECT_TRUE(micros_pthread_barrier_init_state(&b, 3, MICROS_PTHREAD_PROCESS_SHARED) == 0);
        EXPECT_TRUE(micros_pthread_barrier_arrive_state(&b, &serial, &g1) == 0 && !serial);
        EXPECT_TRUE(micros_pthread_barrier_arrive_state(&b, &serial, &g2) == 0 && !serial);
        EXPECT_TRUE(!micros_pthread_barrier_poll_release_state(&b, g1));
        EXPECT_TRUE(micros_pthread_barrier_arrive_state(&b, &serial, &g3) == 0 && serial);
        /* Must stay EBUSY until non-serial waiters observe release! */
        EXPECT_TRUE(micros_pthread_barrier_destroy_state(&b) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_barrier_poll_release_state(&b, g1));
        EXPECT_TRUE(micros_pthread_barrier_poll_release_state(&b, g2));
        EXPECT_TRUE(micros_pthread_barrier_destroy_state(&b) == 0);

        EXPECT_TRUE(micros_pthread_spin_init_state(&sp) == 0);
        EXPECT_TRUE(micros_pthread_spin_trylock_state(&sp) == 0);
        EXPECT_TRUE(micros_pthread_spin_trylock_state(&sp) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_spin_destroy_state(&sp) == MICROS_POSIX_EBUSY);
        EXPECT_TRUE(micros_pthread_spin_unlock_state(&sp) == 0);
        EXPECT_TRUE(micros_pthread_spin_unlock_state(&sp) == MICROS_POSIX_EPERM);
        EXPECT_TRUE(micros_pthread_spin_destroy_state(&sp) == 0);
    }

    /* 5. Generation-safe TLS keys + multi-pass destructors. */
    {
        struct micros_pthread_tls_table table;
        struct micros_pthread_tls_values vals;
        uint32_t k1 = 0, k2 = 0;
        struct tls_dtor_ctx dctx;

        memset(&table, 0, sizeof(table));
        memset(&vals, 0, sizeof(vals));
        EXPECT_TRUE(micros_pthread_tls_key_create_state(&table, &k1, NULL) == 0);
        EXPECT_TRUE(micros_pthread_tls_set_state(&table, &vals, k1, (void *)0x1234) == 0);
        EXPECT_TRUE(micros_pthread_tls_get_state(&table, &vals, k1) == (void *)0x1234);
        EXPECT_TRUE(micros_pthread_tls_key_delete_state(&table, k1) == 0);
        EXPECT_TRUE(micros_pthread_tls_get_state(&table, &vals, k1) == NULL);
        /* Reusing deleted slot MUST NOT expose stale 0x1234! */
        EXPECT_TRUE(micros_pthread_tls_key_create_state(&table, &k2, tls_test_dtor) == 0);
        EXPECT_TRUE(k2 == k1 && micros_pthread_tls_get_state(&table, &vals, k2) == NULL);
        dctx = (struct tls_dtor_ctx){.table = &table, .vals = &vals, .key = k2, .calls = 0};
        EXPECT_TRUE(micros_pthread_tls_set_state(&table, &vals, k2, &dctx) == 0);
        micros_pthread_tls_run_destructors(&table, &vals);
        EXPECT_TRUE(dctx.calls == 2 && micros_pthread_tls_get_state(&table, &vals, k2) == NULL);
        EXPECT_TRUE(micros_pthread_tls_key_delete_state(&table, k2) == 0);

        /* Exhaust all MICROS_PTHREAD_KEYS_MAX (128) keys and verify 129th fails with EAGAIN. */
        uint32_t all_keys[MICROS_PTHREAD_KEYS_MAX];
        uint32_t extra = 0;

        EXPECT_TRUE(MICROS_PTHREAD_KEYS_MAX == 128);
        for (uint32_t i = 0; i < MICROS_PTHREAD_KEYS_MAX; ++i) {
            EXPECT_TRUE(micros_pthread_tls_key_create_state(&table, &all_keys[i], NULL) == 0);
            EXPECT_TRUE(
                micros_pthread_tls_set_state(&table, &vals, all_keys[i], (void *)(uintptr_t)(i + 1U))
                    == 0
            );
        }
        EXPECT_TRUE(
            micros_pthread_tls_key_create_state(&table, &extra, NULL) == MICROS_POSIX_EAGAIN
        );
        EXPECT_TRUE(
            micros_pthread_tls_get_state(&table, &vals, all_keys[0]) == (void *)(uintptr_t)1U
            && micros_pthread_tls_get_state(&table, &vals, all_keys[127])
                == (void *)(uintptr_t)128U
        );
        for (uint32_t i = 0; i < MICROS_PTHREAD_KEYS_MAX; ++i) {
            EXPECT_TRUE(micros_pthread_tls_key_delete_state(&table, all_keys[i]) == 0);
        }
    }

    /* 6. 1,000-step replayable randomized mutex + rwlock model vs reference oracle. */
    {
        struct micros_pthread_mutex_state m;
        struct micros_pthread_rwlock_state rw;
        uint64_t m_owner = 0;
        uint32_t m_depth = 0;
        int32_t rw_readers[4] = {0, 0, 0, 0};
        uint64_t rw_writer = 0;
        const uint64_t seed = UINT64_C(0x50080000deadbeef);
        uint64_t rng = seed;

        EXPECT_TRUE(micros_pthread_mutex_init_state(&m, MICROS_PTHREAD_MUTEX_RECURSIVE, 0) == 0);
        EXPECT_TRUE(micros_pthread_rwlock_init_state(&rw, 0) == 0);
        for (unsigned int step = 0; step < 1000U; ++step) {
            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            uint64_t tid = ((rng >> 16) & 3U) + 1U;
            unsigned int op = (unsigned int)((rng >> 24) % 5U);

            if (op == 0) {
                int rc = micros_pthread_mutex_try_lock_state(&m, tid, false);
                bool expect_ok = (m_owner == 0 || m_owner == tid);
                if (expect_ok != (rc == 0)) {
                    fprintf(stderr, "pthread model seed=0x%" PRIx64 " step=%u op=mlock tid=%" PRIu64 " rc=%d\n",
                            seed, step, tid, rc);
                    return false;
                }
                if (rc == 0) {
                    m_owner = tid;
                    ++m_depth;
                }
            } else if (op == 1) {
                int rc = micros_pthread_mutex_unlock_state(&m, tid);
                bool expect_ok = (m_owner == tid && m_depth > 0);
                if (expect_ok != (rc == 0)) {
                    fprintf(stderr, "pthread model seed=0x%" PRIx64 " step=%u op=munlock tid=%" PRIu64 " rc=%d\n",
                            seed, step, tid, rc);
                    return false;
                }
                if (rc == 0 && --m_depth == 0) {
                    m_owner = 0;
                }
            } else if (op == 2) {
                int rc = micros_pthread_rwlock_try_rdlock_state(&rw, tid, false);
                bool expect_ok = (rw_writer == 0);
                if (expect_ok != (rc == 0)) {
                    fprintf(stderr, "pthread model seed=0x%" PRIx64 " step=%u op=rdlock tid=%" PRIu64 " rc=%d\n",
                            seed, step, tid, rc);
                    return false;
                }
                if (rc == 0) {
                    ++rw_readers[tid - 1U];
                }
            } else if (op == 3) {
                int rc = micros_pthread_rwlock_try_wrlock_state(&rw, tid, false);
                int32_t total_r = rw_readers[0] + rw_readers[1] + rw_readers[2] + rw_readers[3];
                bool expect_ok = (rw_writer == 0 && total_r == 0);
                if (expect_ok != (rc == 0)) {
                    fprintf(stderr, "pthread model seed=0x%" PRIx64 " step=%u op=wrlock tid=%" PRIu64 " rc=%d\n",
                            seed, step, tid, rc);
                    return false;
                }
                if (rc == 0) {
                    rw_writer = tid;
                }
            } else {
                if (rw_writer == tid) {
                    int rc = micros_pthread_rwlock_unlock_state(&rw, tid);
                    if (rc != 0) {
                        fprintf(stderr, "pthread model seed=0x%" PRIx64 " step=%u op=wrunlock rc=%d\n",
                                seed, step, rc);
                        return false;
                    }
                    rw_writer = 0;
                } else if (rw_readers[tid - 1U] > 0) {
                    int rc = micros_pthread_rwlock_unlock_state(&rw, tid);
                    if (rc != 0) {
                        fprintf(stderr, "pthread model seed=0x%" PRIx64 " step=%u op=rdunlock rc=%d\n",
                                seed, step, rc);
                        return false;
                    }
                    --rw_readers[tid - 1U];
                }
            }
        }
    }
    return true;
}

static bool test_socket_net_core_and_errnos(void)
{
    uint8_t ip4[4] = {0};
    uint8_t ip6[16] = {0};
    char buf[64];
    uint16_t port = 0;

    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_NOT_SOCK) == MICROS_POSIX_ENOTSOCK);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_ADDR_IN_USE) == MICROS_POSIX_EADDRINUSE);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_CONN_REFUSED) == MICROS_POSIX_ECONNREFUSED);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_CONN_RESET) == MICROS_POSIX_ECONNRESET);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_IN_PROGRESS) == MICROS_POSIX_EINPROGRESS);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_ALREADY) == MICROS_POSIX_EALREADY);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_IS_CONN) == MICROS_POSIX_EISCONN);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_NOT_CONN) == MICROS_POSIX_ENOTCONN);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_MSG_SIZE) == MICROS_POSIX_EMSGSIZE);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_AF_NO_SUPPORT) == MICROS_POSIX_EAFNOSUPPORT);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_NO_PROTO_OPT) == MICROS_POSIX_ENOPROTOOPT);
    EXPECT_TRUE(strcmp(micros_posix_strerror_text(MICROS_POSIX_ECONNREFUSED), "Connection refused") == 0);
    EXPECT_TRUE(strcmp(micros_posix_strerror_text(MICROS_POSIX_EADDRINUSE), "Address already in use") == 0);

    EXPECT_TRUE(micros_posix_bswap16(0x1234U) == 0x3412U);
    EXPECT_TRUE(micros_posix_bswap32(UINT32_C(0x7f000001)) == UINT32_C(0x0100007f));

    EXPECT_TRUE(micros_posix_inet_pton4("127.0.0.1", ip4)
                && ip4[0] == 127 && ip4[1] == 0 && ip4[2] == 0 && ip4[3] == 1);
    EXPECT_TRUE(micros_posix_inet_ntop4(ip4, buf, sizeof(buf)) && strcmp(buf, "127.0.0.1") == 0);
    EXPECT_TRUE(!micros_posix_inet_ntop4(ip4, buf, 9));
    EXPECT_TRUE(micros_posix_inet_pton4("0.0.0.0", ip4) && micros_posix_inet_ntop4(ip4, buf, sizeof(buf))
                && strcmp(buf, "0.0.0.0") == 0);
    EXPECT_TRUE(micros_posix_inet_pton4("255.255.255.255", ip4));
    EXPECT_TRUE(!micros_posix_inet_pton4("256.0.0.1", ip4));
    EXPECT_TRUE(!micros_posix_inet_pton4("01.0.0.1", ip4));
    EXPECT_TRUE(!micros_posix_inet_pton4("127.0.0", ip4));
    EXPECT_TRUE(!micros_posix_inet_pton4("127.0.0.1.2", ip4));
    EXPECT_TRUE(!micros_posix_inet_pton4("127.0.0.1 ", ip4));

    EXPECT_TRUE(micros_posix_inet_pton6("::", ip6)
                && micros_posix_inet_ntop6(ip6, buf, sizeof(buf)) && strcmp(buf, "::") == 0);
    EXPECT_TRUE(micros_posix_inet_pton6("::1", ip6) && ip6[15] == 1
                && micros_posix_inet_ntop6(ip6, buf, sizeof(buf)) && strcmp(buf, "::1") == 0);
    EXPECT_TRUE(micros_posix_inet_pton6("2001:0db8:0000:0000:0000:0000:0000:0001", ip6)
                && micros_posix_inet_ntop6(ip6, buf, sizeof(buf)) && strcmp(buf, "2001:db8::1") == 0);
    EXPECT_TRUE(micros_posix_inet_pton6("::ffff:127.0.0.1", ip6)
                && ip6[10] == 0xff && ip6[11] == 0xff && ip6[12] == 127 && ip6[15] == 1);
    EXPECT_TRUE(!micros_posix_inet_pton6("2001::db8::1", ip6));
    EXPECT_TRUE(!micros_posix_inet_pton6(":1", ip6));
    EXPECT_TRUE(!micros_posix_inet_pton6("1:2:3:4:5:6:7:8:9", ip6));

    EXPECT_TRUE(micros_posix_parse_port_service("8080", "tcp", true, &port) && port == 8080);
    EXPECT_TRUE(!micros_posix_parse_port_service("65536", "tcp", true, &port));
    EXPECT_TRUE(!micros_posix_parse_port_service("http", "tcp", true, &port));
    EXPECT_TRUE(micros_posix_parse_port_service("http", "tcp", false, &port) && port == 80);
    EXPECT_TRUE(!micros_posix_parse_port_service("http", "udp", false, &port));
    EXPECT_TRUE(micros_posix_parse_port_service("domain", "udp", false, &port) && port == 53);
    EXPECT_TRUE(strcmp(micros_posix_service_name_for_port(80, false), "http") == 0);
    EXPECT_TRUE(micros_posix_service_name_for_port(80, true) == NULL);
    EXPECT_TRUE(micros_posix_proto_num_for_name("tcp") == 6
                && micros_posix_proto_num_for_name("UDP") == 17
                && strcmp(micros_posix_proto_name_for_num(6), "tcp") == 0);
    EXPECT_TRUE(strcmp(micros_posix_gai_strerror_text(-2), "Name or service not known") == 0);
    return true;
}

static bool test_pm_rusage_and_ptrace_contracts(void)
{
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_ACCESS) == MICROS_POSIX_EPERM);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_NOT_FOUND) == MICROS_POSIX_ESRCH);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_BUSY) == MICROS_POSIX_EBUSY);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_NO_CHILD) == MICROS_POSIX_ECHILD);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_GRANT) == MICROS_POSIX_EFAULT);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_INTERRUPTED) == MICROS_POSIX_EINTR);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_MALFORMED) == MICROS_POSIX_EINVAL);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_STATE) == MICROS_POSIX_EPERM);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_IO) == MICROS_POSIX_EIO);
    EXPECT_TRUE(micros_posix_errno_from_vfs(MICROS_VFS_RESULT_READ_ONLY) == MICROS_POSIX_EROFS);
    EXPECT_TRUE(MICROS_PM_EXIT_FLAG_COREDUMP == 0x80);
    EXPECT_TRUE(sizeof(struct micros_pm_rusage_snapshot) == MICROS_PM_RUSAGE_SNAPSHOT_SIZE);
    {
        static const uint32_t cases[] = {
            0U, 1U, 32768U, 65536U, 98304U, 165709U, 0x7FFFFFFFU, 0xFFFFFFFFU
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            uint64_t got_bits = micros_posix_q16_to_f64_bits(cases[i]);
            double expected = (double)cases[i] / 65536.0;
            uint64_t exp_bits = 0;

            memcpy(&exp_bits, &expected, sizeof(exp_bits));
            EXPECT_TRUE(got_bits == exp_bits);
        }
    }
    EXPECT_TRUE(MICROS_PM_CORE_LIMIT_DEFAULT == 65536);
    return true;
}

static bool mock_owner_dead(uint64_t owner_id, bool pshared, void *ctx)
{
    const uint64_t *dead_id = (const uint64_t *)ctx;

    (void)pshared;
    return dead_id != NULL && owner_id == *dead_id;
}

static bool test_robust_mutex_and_mq_thread_notify(void)
{
    struct micros_pthread_mutex_state m;
    uint64_t dead_owner = 0x101ULL;
    uint64_t live_owner = 0x202ULL;
    uint64_t third_owner = 0x303ULL;

    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_AGAIN) == MICROS_POSIX_EAGAIN);
    EXPECT_TRUE(micros_posix_errno_from_pm(MICROS_PM_RESULT_DENIED) == MICROS_POSIX_EACCES);
    EXPECT_TRUE(strcmp(micros_posix_strerror_text(MICROS_POSIX_EOWNERDEAD), "Owner died") == 0);
    EXPECT_TRUE(
        strcmp(micros_posix_strerror_text(MICROS_POSIX_ENOTRECOVERABLE), "State not recoverable")
        == 0
    );

    /* Case 1: dead owner -> EOWNERDEAD -> consistent -> normal recovery */
    EXPECT_TRUE(
        micros_pthread_mutex_init_state_ex(
            &m, MICROS_PTHREAD_MUTEX_NORMAL, MICROS_PTHREAD_PROCESS_PRIVATE,
            MICROS_PTHREAD_MUTEX_ROBUST
        ) == 0
    );
    EXPECT_TRUE(micros_pthread_mutex_try_lock_robust(&m, dead_owner, true, NULL, NULL) == 0);
    EXPECT_TRUE(
        micros_pthread_mutex_try_lock_robust(&m, dead_owner, true, NULL, NULL)
        == MICROS_POSIX_EDEADLK
    );
    EXPECT_TRUE(
        micros_pthread_mutex_try_lock_robust(&m, live_owner, true, mock_owner_dead, &dead_owner)
        == MICROS_POSIX_EOWNERDEAD
    );
    EXPECT_TRUE(micros_pthread_mutex_consistent_state(&m, third_owner) == MICROS_POSIX_EINVAL);
    EXPECT_TRUE(micros_pthread_mutex_consistent_state(&m, live_owner) == 0);
    EXPECT_TRUE(micros_pthread_mutex_consistent_state(&m, live_owner) == MICROS_POSIX_EINVAL);
    EXPECT_TRUE(micros_pthread_mutex_unlock_state(&m, live_owner) == 0);
    EXPECT_TRUE(micros_pthread_mutex_try_lock_robust(&m, third_owner, true, NULL, NULL) == 0);
    EXPECT_TRUE(micros_pthread_mutex_unlock_state(&m, third_owner) == 0);

    /* Case 2: dead owner -> EOWNERDEAD -> unlock without consistent -> ENOTRECOVERABLE */
    EXPECT_TRUE(micros_pthread_mutex_try_lock_robust(&m, dead_owner, true, NULL, NULL) == 0);
    EXPECT_TRUE(
        micros_pthread_mutex_try_lock_robust(&m, live_owner, true, mock_owner_dead, &dead_owner)
        == MICROS_POSIX_EOWNERDEAD
    );
    EXPECT_TRUE(micros_pthread_mutex_unlock_state(&m, live_owner) == 0);
    EXPECT_TRUE(
        micros_pthread_mutex_try_lock_robust(&m, third_owner, true, mock_owner_dead, &dead_owner)
        == MICROS_POSIX_ENOTRECOVERABLE
    );
    EXPECT_TRUE(
        micros_pthread_mutex_try_lock_robust(&m, third_owner, false, NULL, NULL)
        == MICROS_POSIX_ENOTRECOVERABLE
    );
    EXPECT_TRUE(micros_pthread_mutex_destroy_state(&m) == 0);

    /* Case 3: mq_notify SIGEV_THREAD seq bump & SIGEV_SIGNAL 64-bit sival */
    {
        uint8_t shm_buf[4096];
        struct micros_posix_mq_shm *shm = (struct micros_posix_mq_shm *)shm_buf;
        int64_t npid = 0;
        uint32_t nsig = 0;
        uint64_t nsival = 0;
        const char msg1[4] = "abc";

        uint32_t seq_out = 99;
        uint64_t cleared_tok = 0;

        EXPECT_TRUE(micros_posix_mq_init_shm(shm, 4, 32) == 0);
        EXPECT_TRUE(
            micros_posix_mq_notify_set_ex(
                shm, 77, 1, true, MICROS_POSIX_MQ_NOTIFY_THREAD, 0, UINT64_C(0x123456789abcdef0),
                NULL, &seq_out, NULL
            ) == 0
            && seq_out == 0
        );
        EXPECT_TRUE(shm->notify_thread_seq == 0);
        EXPECT_TRUE(
            micros_posix_mq_try_send_ex(shm, msg1, 3, 1, &npid, &nsig, &nsival) == 0
            && npid == 0 && nsig == 0 && shm->notify_thread_seq == 1U && shm->notify_pid == 0
        );
        /* Verify atomic seq capture and cleared_token_out on cancel from another descriptor token. */
        EXPECT_TRUE(
            micros_posix_mq_notify_set_ex(
                shm, 77, 55, true, MICROS_POSIX_MQ_NOTIFY_THREAD, 0, UINT64_C(0x7777),
                NULL, &seq_out, NULL
            ) == 0
            && seq_out == 1U
        );
        EXPECT_TRUE(
            micros_posix_mq_notify_set_ex(
                shm, 77, 99, false, 0, 0, 0, NULL, NULL, &cleared_tok
            ) == 0
            && cleared_tok == 55U
            && shm->notify_pid == 0
        );
        /* Drain then test SIGEV_SIGNAL with 64-bit sival */
        char out[32];
        size_t out_len = 0;

        EXPECT_TRUE(micros_posix_mq_try_receive(shm, out, sizeof(out), NULL, &out_len) == 0);
        EXPECT_TRUE(
            micros_posix_mq_notify_set_ex(
                shm, 88, 2, true, MICROS_POSIX_MQ_NOTIFY_SIGNAL, 32, UINT64_C(0xdeadbeefcafe0001),
                NULL, &seq_out, NULL
            ) == 0
            && seq_out == 1U
        );
        EXPECT_TRUE(
            micros_posix_mq_try_send_ex(shm, msg1, 3, 2, &npid, &nsig, &nsival) == 0
            && npid == 88 && nsig == 32 && nsival == UINT64_C(0xdeadbeefcafe0001)
            && shm->notify_pid == 0
        );
    }
    return true;
}

static bool test_aio_queue_core_and_randomized_model(void)
{
    struct micros_aio_queue q;
    struct micros_aio_cancel_list clist;
    struct micros_aio_job job;
    struct micros_aio_notify n_sig = {
        .kind = MICROS_AIO_NOTIFY_SIGNAL, .signo = 32, .sival64 = 1001U
    };
    struct micros_aio_notify n_batch = {
        .kind = MICROS_AIO_NOTIFY_THREAD, .sival64 = 2002U, .thread_fn = 0x1234U
    };
    int cbs[MICROS_POSIX_AIO_MAX + 4];
    uint32_t seq = 0;

    /* 1. ECANCELED strerror mapping */
    EXPECT_TRUE(strcmp(micros_posix_strerror_text(MICROS_POSIX_ECANCELED), "Operation canceled") == 0);

    /* 2. FIFO ordering, duplicate rejection, capacity EAGAIN, cancel states, LIO batching */
    micros_aio_queue_init(&q);
    EXPECT_TRUE(micros_aio_queue_validate(&q));
    int16_t bid = -1;

    EXPECT_TRUE(
        micros_aio_queue_batch_alloc(&q, false, true, &n_batch, &bid) == 0
        && bid >= 0
        && micros_aio_queue_validate(&q)
    );
    EXPECT_TRUE(
        micros_aio_queue_enqueue(
            &q, &cbs[0], 5, MICROS_AIO_OP_READ, 0, NULL, 16, &n_sig, bid, &seq
        ) == 0 && seq == 1U
        && micros_aio_queue_enqueue(
            &q, &cbs[0], 5, MICROS_AIO_OP_READ, 0, NULL, 16, &n_sig, bid, &seq
        ) == MICROS_POSIX_EINVAL
        && micros_aio_queue_enqueue(
            &q, &cbs[1], 5, MICROS_AIO_OP_WRITE, 16, NULL, 16, &n_sig, bid, &seq
        ) == 0 && seq == 2U
        && micros_aio_queue_enqueue(
            &q, &cbs[2], 6, MICROS_AIO_OP_FSYNC, 0, NULL, 0, &n_sig, bid, &seq
        ) == 0 && seq == 3U
        && micros_aio_queue_validate(&q)
    );
    /* Dequeue cbs[0] (strict FIFO) -> IN_PROGRESS */
    EXPECT_TRUE(
        micros_aio_queue_dequeue_next(&q, &job)
        && job.cb_ptr == &cbs[0]
        && job.seq == 1U
        && micros_aio_queue_validate(&q)
    );
    /* Cancel fd=5 with NULL: cancels queued cbs[1] and reports NOTCANCELED due to cbs[0] */
    EXPECT_TRUE(
        micros_aio_queue_cancel(&q, 5, NULL, &clist) == MICROS_AIO_CANCEL_NOTCANCELED
        && clist.cb_count == 1
        && clist.canceled_cbs[0] == &cbs[1]
        && clist.notify_count == 1
        && clist.notifies[0].sival64 == 1001U
        && micros_aio_queue_validate(&q)
    );
    /* Cancel fd=6 specific cbs[2] -> CANCELED */
    EXPECT_TRUE(
        micros_aio_queue_cancel(&q, 6, &cbs[2], &clist) == MICROS_AIO_CANCEL_CANCELED
        && clist.cb_count == 1
        && clist.canceled_cbs[0] == &cbs[2]
        && clist.notify_count == 1
        && micros_aio_queue_validate(&q)
    );
    /* Complete cbs[0] -> finishes LIO batch and emits batch notify */
    void *done_cb = NULL;
    struct micros_aio_notify req_n;
    bool has_bn = false;
    struct micros_aio_notify batch_n;

    EXPECT_TRUE(
        micros_aio_queue_complete(
            &q, job.slot_idx, job.seq, 0, &done_cb, &req_n, &has_bn, &batch_n
        )
        && done_cb == &cbs[0]
        && req_n.kind == MICROS_AIO_NOTIFY_SIGNAL
        && has_bn
        && batch_n.kind == MICROS_AIO_NOTIFY_THREAD
        && batch_n.sival64 == 2002U
        && q.active_count == 0
        && micros_aio_queue_validate(&q)
    );
    /* Cancel when empty -> ALLDONE */
    EXPECT_TRUE(micros_aio_queue_cancel(&q, 5, NULL, &clist) == MICROS_AIO_CANCEL_ALLDONE);

    /* Capacity test: 32 succeed, 33rd returns EAGAIN */
    for (size_t i = 0; i < MICROS_POSIX_AIO_MAX; ++i) {
        EXPECT_TRUE(
            micros_aio_queue_enqueue(
                &q, &cbs[i], 7, MICROS_AIO_OP_READ, (int64_t)i, NULL, 1, NULL, -1, &seq
            ) == 0
        );
    }
    EXPECT_TRUE(
        micros_aio_queue_enqueue(
            &q, &cbs[MICROS_POSIX_AIO_MAX], 7, MICROS_AIO_OP_READ, 0, NULL, 1, NULL, -1, &seq
        ) == MICROS_POSIX_EAGAIN
        && micros_aio_queue_cancel(&q, 7, NULL, &clist) == MICROS_AIO_CANCEL_CANCELED
        && clist.cb_count == MICROS_POSIX_AIO_MAX
        && q.active_count == 0
        && micros_aio_queue_validate(&q)
    );

    /* 3. Deterministic randomized model test with replayable seed */
    const uint64_t seed = UINT64_C(0x51a0c0de10032024);
    uint64_t rng = seed;
    uint8_t ref_state[MICROS_POSIX_AIO_MAX]; /* 0=free, 1=queued, 2=in_progress */
    int32_t ref_fd[MICROS_POSIX_AIO_MAX];
    struct micros_aio_job in_flight[MICROS_POSIX_AIO_MAX];

    micros_aio_queue_init(&q);
    memset(ref_state, 0, sizeof(ref_state));
    memset(ref_fd, 0, sizeof(ref_fd));
    memset(in_flight, 0, sizeof(in_flight));

    for (size_t step = 0; step < 2000; ++step) {
        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        uint32_t op_sel = (uint32_t)((rng >> 32) % 5U);
        size_t idx = (size_t)((rng >> 16) % MICROS_POSIX_AIO_MAX);
        int32_t fd = (int32_t)((rng >> 8) % 4U) + 3;

        if (op_sel <= 1U) {
            /* Enqueue */
            int rc = micros_aio_queue_enqueue(
                &q, &cbs[idx], fd, (uint8_t)((step % 3U) + 1U), (int64_t)step,
                NULL, 8, &n_sig, -1, &seq
            );

            if (ref_state[idx] != 0) {
                if (rc != MICROS_POSIX_EINVAL) {
                    fprintf(stderr, "aio model seed=0x%" PRIx64 " step=%zu dup\n", seed, step);
                    return false;
                }
            } else {
                if (rc != 0) {
                    fprintf(stderr, "aio model seed=0x%" PRIx64 " step=%zu enq rc=%d\n", seed, step, rc);
                    return false;
                }
                ref_state[idx] = 1;
                ref_fd[idx] = fd;
            }
        } else if (op_sel == 2U) {
            /* Dequeue */
            if (micros_aio_queue_dequeue_next(&q, &job)) {
                size_t got = (size_t)((int *)job.cb_ptr - cbs);

                if (got >= MICROS_POSIX_AIO_MAX || ref_state[got] != 1) {
                    fprintf(stderr, "aio model seed=0x%" PRIx64 " step=%zu deq\n", seed, step);
                    return false;
                }
                ref_state[got] = 2;
                in_flight[got] = job;
            }
        } else if (op_sel == 3U) {
            /* Complete in-flight */
            if (ref_state[idx] == 2) {
                if (
                    !micros_aio_queue_complete(
                        &q, in_flight[idx].slot_idx, in_flight[idx].seq, 0,
                        &done_cb, &req_n, &has_bn, &batch_n
                    ) || done_cb != &cbs[idx]
                ) {
                    fprintf(stderr, "aio model seed=0x%" PRIx64 " step=%zu comp\n", seed, step);
                    return false;
                }
                ref_state[idx] = 0;
            }
        } else {
            /* Cancel specific or whole fd */
            bool whole_fd = ((rng & 1U) != 0);
            int st = micros_aio_queue_cancel(&q, fd, whole_fd ? NULL : &cbs[idx], &clist);
            size_t exp_can = 0;
            bool exp_inprog = false;

            for (size_t k = 0; k < MICROS_POSIX_AIO_MAX; ++k) {
                if (ref_state[k] == 0 || ref_fd[k] != fd) {
                    continue;
                }
                if (!whole_fd && k != idx) {
                    continue;
                }
                if (ref_state[k] == 1) {
                    ref_state[k] = 0;
                    ++exp_can;
                } else if (ref_state[k] == 2) {
                    exp_inprog = true;
                }
            }
            int exp_st = exp_inprog
                ? MICROS_AIO_CANCEL_NOTCANCELED
                : (exp_can > 0 ? MICROS_AIO_CANCEL_CANCELED : MICROS_AIO_CANCEL_ALLDONE);

            if (st != exp_st || clist.cb_count != exp_can) {
                fprintf(stderr, "aio model seed=0x%" PRIx64 " step=%zu cancel st=%d exp=%d\n", seed, step, st, exp_st);
                return false;
            }
        }
        if (!micros_aio_queue_validate(&q)) {
            fprintf(stderr, "aio model seed=0x%" PRIx64 " step=%zu invalid\n", seed, step);
            return false;
        }
    }
    return true;
}

static bool test_shebang_parser(void)
{
    char interp[64];
    char arg[64];
    bool has_arg = false;

    /* Basic #!/bin/sh */
    EXPECT_TRUE(
        micros_posix_parse_shebang("#!/bin/sh\necho hi\n", 18, false, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
        && strcmp(interp, "/bin/sh") == 0
        && !has_arg
    );
    /* Leading spaces, optional argument, trailing whitespace, CRLF */
    EXPECT_TRUE(
        micros_posix_parse_shebang("#!  /bin/awk   -f  \r\nBEGIN{}\n", 29, false, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
        && strcmp(interp, "/bin/awk") == 0
        && has_arg
        && strcmp(arg, "-f") == 0
    );
    /* Multi-token optional arg preserved as single string (BSD/Linux semantics) */
    EXPECT_TRUE(
        micros_posix_parse_shebang("#!/bin/env -S foo bar\n", 22, false, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
        && strcmp(interp, "/bin/env") == 0
        && has_arg
        && strcmp(arg, "-S foo bar") == 0
    );
    /* No newline allowed when NOT truncated (1-line script) */
    EXPECT_TRUE(
        micros_posix_parse_shebang("#!/bin/sh", 9, false, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
        && strcmp(interp, "/bin/sh") == 0
        && !has_arg
    );
    /* Truncated first line without newline rejected (fail closed) */
    EXPECT_TRUE(
        !micros_posix_parse_shebang("#!/bin/sh", 9, true, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
    );
    /* Embedded NUL, empty interpreter, non-shebang binary, interp/arg overflow cap rejected */
    EXPECT_TRUE(
        !micros_posix_parse_shebang("#!/bin/\0sh\n", 11, false, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
        && !micros_posix_parse_shebang("#!   \n", 6, false, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
        && !micros_posix_parse_shebang("\x7f""ELF", 4, false, interp, sizeof(interp), arg, sizeof(arg), &has_arg)
        && !micros_posix_parse_shebang("#!/bin/sh\n", 10, false, interp, 4, arg, sizeof(arg), &has_arg)
        && !micros_posix_parse_shebang("#!/bin/sh -longarg\n", 19, false, interp, sizeof(interp), arg, 4, &has_arg)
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
        || !test_shebang_parser()
        || !test_sem_and_mq_core_and_randomized_model()
        || !test_pthread_sync_and_tls_core_and_model()
        || !test_socket_net_core_and_errnos()
        || !test_pm_rusage_and_ptrace_contracts()
        || !test_robust_mutex_and_mq_thread_notify()
        || !test_aio_queue_core_and_randomized_model()
    ) {
        return 1;
    }
    puts("POSIX libc core tests passed");
    return 0;
}
