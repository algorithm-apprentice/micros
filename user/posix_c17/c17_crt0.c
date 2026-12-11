#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

static FILE *c17_rt_stdin(void) { return stdin; }
static FILE *c17_rt_stdout(void) { return stdout; }
static FILE *c17_rt_stderr(void) { return stderr; }
static int *c17_rt_errno(void) { return &errno; }

struct c17_sym_entry {
    const char *name;
    uintptr_t addr;
};

static const struct c17_sym_entry c17_exports[] = {
    /* stdio */
    {"__c17_stdin", (uintptr_t)c17_rt_stdin},
    {"__c17_stdout", (uintptr_t)c17_rt_stdout},
    {"__c17_stderr", (uintptr_t)c17_rt_stderr},
    {"__c17_errno", (uintptr_t)c17_rt_errno},
    {"printf", (uintptr_t)printf},
    {"fprintf", (uintptr_t)fprintf},
    {"sprintf", (uintptr_t)sprintf},
    {"snprintf", (uintptr_t)snprintf},
    {"vprintf", (uintptr_t)vprintf},
    {"vfprintf", (uintptr_t)vfprintf},
    {"vsnprintf", (uintptr_t)vsnprintf},
    {"puts", (uintptr_t)puts},
    {"fputs", (uintptr_t)fputs},
    {"putchar", (uintptr_t)putchar},
    {"fputc", (uintptr_t)fputc},
    {"getchar", (uintptr_t)getchar},
    {"fgetc", (uintptr_t)fgetc},
    {"ungetc", (uintptr_t)ungetc},
    {"fgets", (uintptr_t)fgets},
    {"fopen", (uintptr_t)fopen},
    {"fclose", (uintptr_t)fclose},
    {"fread", (uintptr_t)fread},
    {"fwrite", (uintptr_t)fwrite},
    {"fseek", (uintptr_t)fseek},
    {"ftell", (uintptr_t)ftell},
    {"rewind", (uintptr_t)rewind},
    {"fflush", (uintptr_t)fflush},
    {"feof", (uintptr_t)feof},
    {"ferror", (uintptr_t)ferror},
    {"clearerr", (uintptr_t)clearerr},
    {"fileno", (uintptr_t)fileno},
    {"perror", (uintptr_t)perror},
    {"remove", (uintptr_t)remove},
    {"rename", (uintptr_t)rename},
    {"sscanf", (uintptr_t)sscanf},
    {"fscanf", (uintptr_t)fscanf},
    {"scanf", (uintptr_t)scanf},
    {"popen", (uintptr_t)popen},
    {"pclose", (uintptr_t)pclose},

    /* stdlib */
    {"malloc", (uintptr_t)malloc},
    {"calloc", (uintptr_t)calloc},
    {"realloc", (uintptr_t)realloc},
    {"free", (uintptr_t)free},
    {"atoi", (uintptr_t)atoi},
    {"atol", (uintptr_t)atol},
    {"atoll", (uintptr_t)atoll},
    {"strtol", (uintptr_t)strtol},
    {"strtoul", (uintptr_t)strtoul},
    {"strtoll", (uintptr_t)strtoll},
    {"strtoull", (uintptr_t)strtoull},
    {"abs", (uintptr_t)abs},
    {"labs", (uintptr_t)labs},
    {"qsort", (uintptr_t)qsort},
    {"bsearch", (uintptr_t)bsearch},
    {"rand", (uintptr_t)rand},
    {"srand", (uintptr_t)srand},
    {"exit", (uintptr_t)exit},
    {"_exit", (uintptr_t)_exit},
    {"abort", (uintptr_t)abort},
    {"getenv", (uintptr_t)getenv},
    {"setenv", (uintptr_t)setenv},
    {"unsetenv", (uintptr_t)unsetenv},
    {"system", (uintptr_t)system},

    /* string */
    {"memcpy", (uintptr_t)memcpy},
    {"memmove", (uintptr_t)memmove},
    {"memset", (uintptr_t)memset},
    {"memcmp", (uintptr_t)memcmp},
    {"memchr", (uintptr_t)memchr},
    {"strlen", (uintptr_t)strlen},
    {"strnlen", (uintptr_t)strnlen},
    {"strcmp", (uintptr_t)strcmp},
    {"strncmp", (uintptr_t)strncmp},
    {"strcpy", (uintptr_t)strcpy},
    {"strncpy", (uintptr_t)strncpy},
    {"strcat", (uintptr_t)strcat},
    {"strncat", (uintptr_t)strncat},
    {"strchr", (uintptr_t)strchr},
    {"strrchr", (uintptr_t)strrchr},
    {"strstr", (uintptr_t)strstr},
    {"strspn", (uintptr_t)strspn},
    {"strcspn", (uintptr_t)strcspn},
    {"strpbrk", (uintptr_t)strpbrk},
    {"strtok", (uintptr_t)strtok},
    {"strdup", (uintptr_t)strdup},
    {"strndup", (uintptr_t)strndup},
    {"strerror", (uintptr_t)strerror},

    /* ctype */
    {"isalpha", (uintptr_t)isalpha},
    {"isdigit", (uintptr_t)isdigit},
    {"isalnum", (uintptr_t)isalnum},
    {"isspace", (uintptr_t)isspace},
    {"isupper", (uintptr_t)isupper},
    {"islower", (uintptr_t)islower},
    {"isxdigit", (uintptr_t)isxdigit},
    {"isprint", (uintptr_t)isprint},
    {"ispunct", (uintptr_t)ispunct},
    {"iscntrl", (uintptr_t)iscntrl},
    {"toupper", (uintptr_t)toupper},
    {"tolower", (uintptr_t)tolower},

    /* POSIX unistd / fcntl / stat / wait / dirent / time / signal / mman */
    {"open", (uintptr_t)open},
    {"close", (uintptr_t)close},
    {"read", (uintptr_t)read},
    {"write", (uintptr_t)write},
    {"lseek", (uintptr_t)lseek},
    {"dup", (uintptr_t)dup},
    {"dup2", (uintptr_t)dup2},
    {"pipe", (uintptr_t)pipe},
    {"unlink", (uintptr_t)unlink},
    {"rmdir", (uintptr_t)rmdir},
    {"mkdir", (uintptr_t)mkdir},
    {"chdir", (uintptr_t)chdir},
    {"getcwd", (uintptr_t)getcwd},
    {"access", (uintptr_t)access},
    {"chmod", (uintptr_t)chmod},
    {"stat", (uintptr_t)stat},
    {"lstat", (uintptr_t)lstat},
    {"fstat", (uintptr_t)fstat},
    {"fork", (uintptr_t)fork},
    {"execv", (uintptr_t)execv},
    {"execvp", (uintptr_t)execvp},
    {"execve", (uintptr_t)execve},
    {"wait", (uintptr_t)wait},
    {"waitpid", (uintptr_t)waitpid},
    {"getpid", (uintptr_t)getpid},
    {"getppid", (uintptr_t)getppid},
    {"getuid", (uintptr_t)getuid},
    {"getgid", (uintptr_t)getgid},
    {"isatty", (uintptr_t)isatty},
    {"sleep", (uintptr_t)sleep},
    {"time", (uintptr_t)time},
    {"clock_gettime", (uintptr_t)clock_gettime},
    {"gettimeofday", (uintptr_t)gettimeofday},
    {"kill", (uintptr_t)kill},
    {"signal", (uintptr_t)signal},
    {"raise", (uintptr_t)raise},
    {"opendir", (uintptr_t)opendir},
    {"readdir", (uintptr_t)readdir},
    {"closedir", (uintptr_t)closedir},
    {"mmap", (uintptr_t)mmap},
    {"munmap", (uintptr_t)munmap},
    {"mprotect", (uintptr_t)mprotect},

    /* pthread / sockets / regex */
    {"pthread_create", (uintptr_t)pthread_create},
    {"pthread_join", (uintptr_t)pthread_join},
    {"pthread_mutex_init", (uintptr_t)pthread_mutex_init},
    {"pthread_mutex_lock", (uintptr_t)pthread_mutex_lock},
    {"pthread_mutex_unlock", (uintptr_t)pthread_mutex_unlock},
    {"pthread_mutex_destroy", (uintptr_t)pthread_mutex_destroy},
    {"socket", (uintptr_t)socket},
    {"bind", (uintptr_t)bind},
    {"listen", (uintptr_t)listen},
    {"accept", (uintptr_t)accept},
    {"connect", (uintptr_t)connect},
    {"send", (uintptr_t)send},
    {"recv", (uintptr_t)recv},
    {"sendto", (uintptr_t)sendto},
    {"recvfrom", (uintptr_t)recvfrom},
    {"setsockopt", (uintptr_t)setsockopt},
    {"poll", (uintptr_t)poll},
    {"getaddrinfo", (uintptr_t)getaddrinfo},
    {"freeaddrinfo", (uintptr_t)freeaddrinfo},
    {"regcomp", (uintptr_t)regcomp},
    {"regexec", (uintptr_t)regexec},
    {"regfree", (uintptr_t)regfree},

    /* dlfcn */
    {"dlopen", (uintptr_t)dlopen},
    {"dlsym", (uintptr_t)dlsym},
    {"dlclose", (uintptr_t)dlclose},
    {"dlerror", (uintptr_t)dlerror},
    {"dladdr", (uintptr_t)dladdr},
};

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
    for (size_t i = 0U; i < sizeof(c17_exports) / sizeof(c17_exports[0]); ++i) {
        if (strcmp(c17_exports[i].name, name) == 0) {
            *addr_out = c17_exports[i].addr;
            return true;
        }
    }
    return false;
}

int main(int argc, char **argv)
{
    uint64_t payload_va = c17_anchor.payload_va;
    uint64_t payload_size = c17_anchor.payload_size;

    if (payload_va == 0U || payload_size < 64U) {
        (void)fprintf(stderr, "c17 crt0: no linked payload\n");
        return 126;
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
