#include <dlfcn.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define C17_BIN_MAGIC "MICROS_C17_BIN01"
#define C17_BIN_VERSION UINT32_C(1)
#define C17_PAGE_SIZE UINT64_C(4096)

/*
 * Writable anchor in .data patched by /bin/c17 when packaging an executable.
 * Volatile prevents constant folding so the patched payload_va/payload_size
 * are always read from memory at runtime.
 */
struct c17_crt0_anchor {
    char magic[16];
    uint64_t payload_va;
    uint64_t payload_size;
};

static volatile struct c17_crt0_anchor c17_anchor = {
    .magic = "MICROS_C17_ANCH",
    .payload_va = 0U,
    .payload_size = 0U,
};

FILE *c17_rt_stdin(void);
FILE *c17_rt_stdout(void);
FILE *c17_rt_stderr(void);
int *c17_rt_errno(void);

FILE *c17_rt_stdin(void) { return stdin; }
FILE *c17_rt_stdout(void) { return stdout; }
FILE *c17_rt_stderr(void) { return stderr; }
int *c17_rt_errno(void) { return &errno; }

extern const struct micros_dl_host_export micros_ldso_exports[];
extern const size_t micros_ldso_export_count;

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p)
{
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

static void wr_u64(uint8_t *p, uint64_t v)
{
    for (size_t i = 0U; i < 8U; ++i) {
        p[i] = (uint8_t)(v >> (i * 8U));
    }
}

static uint64_t align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1U) & ~(a - 1U);
}

static bool lookup_export(const char *name, uintptr_t *addr_out)
{
    size_t lo = 0U;
    size_t hi = micros_ldso_export_count;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2U;
        int cmp = strcmp(micros_ldso_exports[mid].name, name);

        if (cmp == 0) {
            *addr_out = micros_ldso_exports[mid].addr;
            return true;
        }
        if (cmp < 0) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }
    return false;
}

static int ldso_run_cli(int argc, char **argv)
{
    struct micros_dl_exec_opts opts = {
        .target_path = NULL,
        .target_fd = -1,
        .library_path = NULL,
        .secure_mode = false,
        .list_only = false,
        .verify_only = false,
    };

    /* Fast path: VFS PT_INTERP execve/spawn invocation:
     *   ld.so --exec[-secure] <path> -- <orig_argv...>
     *   ld.so --exec-fd[-secure] <fd> -- <orig_argv...> */
    if (argc >= 4 && strcmp(argv[3], "--") == 0) {
        bool is_exec = strcmp(argv[1], "--exec") == 0;
        bool is_exec_sec = strcmp(argv[1], "--exec-secure") == 0;
        bool is_fd = strcmp(argv[1], "--exec-fd") == 0;
        bool is_fd_sec = strcmp(argv[1], "--exec-fd-secure") == 0;

        if (is_exec || is_exec_sec) {
            opts.target_path = argv[2];
            opts.secure_mode = is_exec_sec;
            setprogname(argc > 4 && argv[4] != NULL ? argv[4] : opts.target_path);
            return micros_dl_exec_pie(&opts, argc - 4, argv + 4);
        }
        if (is_fd || is_fd_sec) {
            char *endp = NULL;
            long fd;

            if (argv[2][0] < '0' || argv[2][0] > '9') {
                (void)fprintf(stderr, "ld.so: invalid --exec-fd descriptor\n");
                return 126;
            }
            fd = strtol(argv[2], &endp, 10);
            if (endp == NULL || endp == argv[2] || *endp != '\0' || fd < 0 || fd > 1024) {
                (void)fprintf(stderr, "ld.so: invalid --exec-fd descriptor\n");
                return 126;
            }
            opts.target_fd = (int)fd;
            opts.target_path = "<fd>";
            opts.secure_mode = is_fd_sec;
            setprogname(argc > 4 && argv[4] != NULL ? argv[4] : opts.target_path);
            return micros_dl_exec_pie(&opts, argc - 4, argv + 4);
        }
    }

    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--list") == 0) {
            opts.list_only = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--verify") == 0) {
            opts.verify_only = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--library-path") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "ld.so: --library-path requires an argument\n");
                return 2;
            }
            opts.library_path = argv[i + 1];
            i += 2;
            continue;
        }
        (void)fprintf(stderr, "usage: /lib/ld.so [--library-path DIRS] [--list] [--verify] [--] <pie> [args...]\n");
        return 2;
    }
    if (i >= argc) {
        (void)fprintf(stderr, "usage: /lib/ld.so [--library-path DIRS] [--list] [--verify] [--] <pie> [args...]\n");
        return 2;
    }
    opts.target_path = argv[i];
    if (i < argc && argv[i] != NULL) {
        setprogname(argv[i]);
    }
    return micros_dl_exec_pie(&opts, argc - i, argv + i);
}

int main(int argc, char **argv)
{
    uint64_t payload_va = c17_anchor.payload_va;
    uint64_t payload_size = c17_anchor.payload_size;

    micros_dl_register_host_exports(
        micros_ldso_exports, micros_ldso_export_count
    );

    if (payload_va == 0U || payload_size < 64U) {
        return ldso_run_cli(argc, argv);
    }

    const uint8_t *p = (const uint8_t *)(uintptr_t)payload_va;

    if (memcmp(p, C17_BIN_MAGIC, 16U) != 0 || rd_u32(p + 16U) != C17_BIN_VERSION) {
        (void)fprintf(stderr, "c17 crt0: invalid payload header\n");
        return 126;
    }

    uint64_t text_size = rd_u32(p + 24U);
    uint64_t rodata_size = rd_u32(p + 28U);
    uint64_t data_size = rd_u32(p + 32U);
    uint64_t bss_size = rd_u32(p + 36U);
    uint64_t entry_off = rd_u32(p + 40U);
    uint64_t int_cnt = rd_u32(p + 44U);
    uint64_t ext_cnt = rd_u32(p + 48U);
    uint64_t str_size = rd_u32(p + 52U);

    if (
        text_size == 0U
        || entry_off >= text_size
        || (entry_off & 3U) != 0U
        || text_size > payload_size - 64U
        || rodata_size > payload_size - 64U - text_size
        || data_size > payload_size - 64U - text_size - rodata_size
        || bss_size > UINT64_C(64) * 1024U * 1024U
    ) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }

    uint64_t off_text = 64U;
    uint64_t off_rodata = off_text + text_size;
    uint64_t off_data = off_rodata + rodata_size;
    uint64_t off_int = off_data + data_size;
    uint64_t rem = payload_size - off_int;

    if (int_cnt > rem / 16U) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }
    uint64_t off_ext = off_int + int_cnt * 16U;

    rem = payload_size - off_ext;
    if (ext_cnt > rem / 24U) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }
    uint64_t off_str = off_ext + ext_cnt * 24U;

    if (str_size > payload_size - off_str) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }

    uint64_t text_pages = align_up(text_size, C17_PAGE_SIZE);
    uint64_t rodata_pages = rodata_size > 0U ? align_up(rodata_size, C17_PAGE_SIZE) : 0U;
    uint64_t rw_bytes = data_size + bss_size;
    uint64_t rw_pages = rw_bytes > 0U ? align_up(rw_bytes, C17_PAGE_SIZE) : 0U;
    uint64_t total_pages = text_pages + rodata_pages + rw_pages;

    void *mem = mmap(
        NULL,
        (size_t)total_pages,
        PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS,
        -1,
        0
    );
    if (mem == MAP_FAILED) {
        (void)fprintf(stderr, "c17 crt0: mmap failed\n");
        return 126;
    }

    uint8_t *base = (uint8_t *)mem;
    uint64_t base_va = (uint64_t)(uintptr_t)base;

    memcpy(base, p + off_text, (size_t)text_size);
    if (rodata_size > 0U) {
        memcpy(base + text_pages, p + off_rodata, (size_t)rodata_size);
    }
    if (data_size > 0U) {
        memcpy(base + text_pages + rodata_pages, p + off_data, (size_t)data_size);
    }

    /* Apply internal 64-bit pointer fixups (rodata/data only; zero text relocations). */
    for (uint64_t i = 0U; i < int_cnt; ++i) {
        const uint8_t *rec = p + off_int + i * 16U;
        uint64_t patch_off = rd_u64(rec);
        uint64_t target_off = rd_u64(rec + 8U);

        if (patch_off < text_pages || patch_off > total_pages - 8U || target_off >= total_pages) {
            (void)fprintf(stderr, "c17 crt0: invalid internal fixup\n");
            (void)munmap(mem, (size_t)total_pages);
            return 126;
        }
        wr_u64(base + patch_off, base_va + target_off);
    }

    /* Apply external libc GOT/pointer fixups. */
    const char *strtab = (const char *)(p + off_str);

    for (uint64_t i = 0U; i < ext_cnt; ++i) {
        const uint8_t *rec = p + off_ext + i * 24U;
        uint64_t patch_off = rd_u64(rec);
        uint32_t name_off = rd_u32(rec + 8U);
        int64_t addend = (int64_t)rd_u64(rec + 16U);
        uintptr_t sym_addr = 0U;

        if (
            patch_off < text_pages
            || patch_off > total_pages - 8U
            || name_off >= str_size
            || memchr(strtab + name_off, '\0', (size_t)(str_size - name_off)) == NULL
        ) {
            (void)fprintf(stderr, "c17 crt0: invalid external fixup\n");
            (void)munmap(mem, (size_t)total_pages);
            return 126;
        }
        if (!lookup_export(strtab + name_off, &sym_addr)) {
            (void)fprintf(stderr, "c17 crt0: unresolved symbol '%s'\n", strtab + name_off);
            (void)munmap(mem, (size_t)total_pages);
            return 127;
        }
        wr_u64(base + patch_off, (uint64_t)sym_addr + (uint64_t)addend);
    }

    /* Enforce strict W^X before jumping into compiled RISC-V64 code. */
    if (mprotect(base, (size_t)text_pages, PROT_READ | PROT_EXEC) != 0) {
        (void)fprintf(stderr, "c17 crt0: mprotect(RX) failed\n");
        (void)munmap(mem, (size_t)total_pages);
        return 126;
    }
    if (rodata_pages > 0U && mprotect(base + text_pages, (size_t)rodata_pages, PROT_READ) != 0) {
        (void)fprintf(stderr, "c17 crt0: mprotect(R) failed\n");
        (void)munmap(mem, (size_t)total_pages);
        return 126;
    }
#if defined(__riscv)
    __asm__ volatile("fence.i" ::: "memory");
#endif

    int (*user_main)(int, char **) = (int (*)(int, char **))(uintptr_t)(base_va + entry_off);
    int rc = user_main(argc, argv);

    (void)fflush(NULL);
    (void)munmap(mem, (size_t)total_pages);
    return rc;
}
