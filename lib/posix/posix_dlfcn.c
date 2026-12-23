#include "lib/posix/posix_dlfcn_core.h"
#include "lib/posix/posix_internal.h"
#include "micros/sandbox.h"

#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    PLIBC_DL_MAX_OBJECTS = 16,
    PLIBC_DL_MAX_ERR_SLOTS = PTHREAD_THREADS_MAX,
    PLIBC_DL_PATH_MAX = 256,
    PLIBC_DL_ERR_MAX = 128,
};

enum dl_obj_state {
    DL_OBJ_FREE = 0,
    DL_OBJ_LOADING = 1,
    DL_OBJ_LOADED = 2,
    DL_OBJ_UNLOADING = 3,
};

struct dl_object {
    enum dl_obj_state state;
    uint32_t generation;
    uint32_t refcount;
    uint32_t init_order;
    uint32_t search_order;
    bool global;
    bool pinned;
    bool ctors_ran;
    dev_t dev;
    ino_t ino;
    uint8_t *map_base;
    size_t map_size;
    uintptr_t load_bias;
    struct plibc_dl_image_plan plan;
    struct plibc_dl_dynamic_info dyn;
    int deps[PLIBC_DL_MAX_NEEDED];
    size_t dep_count;
    char dir[PLIBC_DL_PATH_MAX];
    char path[PLIBC_DL_PATH_MAX];
};

struct dl_err_slot {
    uint64_t thread_key;
    bool used;
    bool pending;
    char msg[PLIBC_DL_ERR_MAX];
};

struct dl_load_batch {
    int new_slots[PLIBC_DL_MAX_OBJECTS];
    size_t new_count;
    int bumped_slots[PLIBC_DL_MAX_OBJECTS];
    size_t bumped_count;
    bool prev_global[PLIBC_DL_MAX_OBJECTS];
    bool had_prev_global[PLIBC_DL_MAX_OBJECTS];
};

struct dl_resolve_ctx {
    int root_slot;
    int self_slot;
};

#define DL_MAIN_HANDLE ((void *)(uintptr_t)0x20U)

static struct dl_object dl_objects[PLIBC_DL_MAX_OBJECTS];
static struct dl_err_slot *dl_err_slots;
static uint32_t dl_init_seq = 0;
static uint32_t dl_search_seq = 0;
static const struct micros_dl_host_export *dl_host_exports = NULL;
static size_t dl_host_export_count = 0U;
static bool dl_host_exports_sorted = false;
static bool dl_secure_mode = false;
static const char *dl_cli_library_path = NULL;

extern double __adddf3(double, double);
extern double __subdf3(double, double);
extern double __muldf3(double, double);
extern double __divdf3(double, double);
extern double __negdf2(double);
extern int __eqdf2(double, double);
extern int __nedf2(double, double);
extern int __ltdf2(double, double);
extern int __ledf2(double, double);
extern int __gtdf2(double, double);
extern int __gedf2(double, double);
extern int __unorddf2(double, double);
extern int32_t __fixdfsi(double);
extern int64_t __fixdfdi(double);
extern uint32_t __fixunsdfsi(double);
extern uint64_t __fixunsdfdi(double);
extern double __floatsidf(int32_t);
extern double __floatdidf(int64_t);
extern double __floatunsidf(uint32_t);
extern double __floatundidf(uint64_t);
extern float __addsf3(float, float);
extern float __subsf3(float, float);
extern float __mulsf3(float, float);
extern float __divsf3(float, float);
extern float __negsf2(float);
extern int __eqsf2(float, float);
extern int __nesf2(float, float);
extern int __ltsf2(float, float);
extern int __lesf2(float, float);
extern int __gtsf2(float, float);
extern int __gesf2(float, float);
extern int __unordsf2(float, float);
extern int32_t __fixsfsi(float);
extern int64_t __fixsfdi(float);
extern uint32_t __fixunssfsi(float);
extern uint64_t __fixunssfdi(float);
extern float __floatsisf(int32_t);
extern float __floatdisf(int64_t);
extern float __floatunsisf(uint32_t);
extern float __floatundisf(uint64_t);
extern double __extendsfdf2(float);
extern float __truncdfsf2(double);

struct dl_export_entry {
    const char *name;
    uintptr_t addr;
};

static const struct dl_export_entry dl_libc_exports[] = {
    {"malloc", (uintptr_t)malloc},
    {"calloc", (uintptr_t)calloc},
    {"realloc", (uintptr_t)realloc},
    {"free", (uintptr_t)free},
    {"memcpy", (uintptr_t)memcpy},
    {"memmove", (uintptr_t)memmove},
    {"memset", (uintptr_t)memset},
    {"memcmp", (uintptr_t)memcmp},
    {"strlen", (uintptr_t)strlen},
    {"strnlen", (uintptr_t)strnlen},
    {"strcmp", (uintptr_t)strcmp},
    {"strncmp", (uintptr_t)strncmp},
    {"strcpy", (uintptr_t)strcpy},
    {"strncpy", (uintptr_t)strncpy},
    {"strchr", (uintptr_t)strchr},
    {"strrchr", (uintptr_t)strrchr},
    {"strstr", (uintptr_t)strstr},
    {"snprintf", (uintptr_t)snprintf},
    {"vsnprintf", (uintptr_t)vsnprintf},
    {"printf", (uintptr_t)printf},
    {"fprintf", (uintptr_t)fprintf},
    {"puts", (uintptr_t)puts},
    {"open", (uintptr_t)open},
    {"close", (uintptr_t)close},
    {"read", (uintptr_t)read},
    {"write", (uintptr_t)write},
    {"lseek", (uintptr_t)lseek},
    {"pipe", (uintptr_t)pipe},
    {"stat", (uintptr_t)stat},
    {"fstat", (uintptr_t)fstat},
    {"unlink", (uintptr_t)unlink},
    {"getpid", (uintptr_t)getpid},
    {"getppid", (uintptr_t)getppid},
    {"mmap", (uintptr_t)mmap},
    {"munmap", (uintptr_t)munmap},
    {"mprotect", (uintptr_t)mprotect},
    {"__micros_errno_location", (uintptr_t)__micros_errno_location},
    {"dlopen", (uintptr_t)dlopen},
    {"dlsym", (uintptr_t)dlsym},
    {"stdin", (uintptr_t)&stdin},
    {"stdout", (uintptr_t)&stdout},
    {"stderr", (uintptr_t)&stderr},
    {"environ", (uintptr_t)&environ},
    {"__micros_assert_fail", (uintptr_t)__micros_assert_fail},
    {"dlclose", (uintptr_t)dlclose},
    {"dlerror", (uintptr_t)dlerror},
    {"dladdr", (uintptr_t)dladdr},
    {"__adddf3", (uintptr_t)__adddf3},
    {"__subdf3", (uintptr_t)__subdf3},
    {"__muldf3", (uintptr_t)__muldf3},
    {"__divdf3", (uintptr_t)__divdf3},
    {"__negdf2", (uintptr_t)__negdf2},
    {"__eqdf2", (uintptr_t)__eqdf2},
    {"__nedf2", (uintptr_t)__nedf2},
    {"__ltdf2", (uintptr_t)__ltdf2},
    {"__ledf2", (uintptr_t)__ledf2},
    {"__gtdf2", (uintptr_t)__gtdf2},
    {"__gedf2", (uintptr_t)__gedf2},
    {"__unorddf2", (uintptr_t)__unorddf2},
    {"__fixdfsi", (uintptr_t)__fixdfsi},
    {"__fixdfdi", (uintptr_t)__fixdfdi},
    {"__fixunsdfsi", (uintptr_t)__fixunsdfsi},
    {"__fixunsdfdi", (uintptr_t)__fixunsdfdi},
    {"__floatsidf", (uintptr_t)__floatsidf},
    {"__floatdidf", (uintptr_t)__floatdidf},
    {"__floatunsidf", (uintptr_t)__floatunsidf},
    {"__floatundidf", (uintptr_t)__floatundidf},
    {"__addsf3", (uintptr_t)__addsf3},
    {"__subsf3", (uintptr_t)__subsf3},
    {"__mulsf3", (uintptr_t)__mulsf3},
    {"__divsf3", (uintptr_t)__divsf3},
    {"__negsf2", (uintptr_t)__negsf2},
    {"__eqsf2", (uintptr_t)__eqsf2},
    {"__nesf2", (uintptr_t)__nesf2},
    {"__ltsf2", (uintptr_t)__ltsf2},
    {"__lesf2", (uintptr_t)__lesf2},
    {"__gtsf2", (uintptr_t)__gtsf2},
    {"__gesf2", (uintptr_t)__gesf2},
    {"__unordsf2", (uintptr_t)__unordsf2},
    {"__fixsfsi", (uintptr_t)__fixsfsi},
    {"__fixsfdi", (uintptr_t)__fixsfdi},
    {"__fixunssfsi", (uintptr_t)__fixunssfsi},
    {"__fixunssfdi", (uintptr_t)__fixunssfdi},
    {"__floatsisf", (uintptr_t)__floatsisf},
    {"__floatdisf", (uintptr_t)__floatdisf},
    {"__floatunsisf", (uintptr_t)__floatunsisf},
    {"__floatundisf", (uintptr_t)__floatundisf},
    {"__extendsfdf2", (uintptr_t)__extendsfdf2},
    {"__truncdfsf2", (uintptr_t)__truncdfsf2},
    {"strtod", (uintptr_t)strtod},
    {"strtof", (uintptr_t)strtof},
    {"atof", (uintptr_t)atof},
    {"__micros_fpclassifyf", (uintptr_t)__micros_fpclassifyf},
    {"__micros_fpclassifyd", (uintptr_t)__micros_fpclassifyd},
    {"__micros_signbitf", (uintptr_t)__micros_signbitf},
    {"__micros_signbitd", (uintptr_t)__micros_signbitd},
    {"fabs", (uintptr_t)fabs},
    {"fabsf", (uintptr_t)fabsf},
    {"copysign", (uintptr_t)copysign},
    {"copysignf", (uintptr_t)copysignf},
    {"ceil", (uintptr_t)ceil},
    {"ceilf", (uintptr_t)ceilf},
    {"floor", (uintptr_t)floor},
    {"floorf", (uintptr_t)floorf},
    {"trunc", (uintptr_t)trunc},
    {"truncf", (uintptr_t)truncf},
    {"round", (uintptr_t)round},
    {"roundf", (uintptr_t)roundf},
    {"fmod", (uintptr_t)fmod},
    {"fmodf", (uintptr_t)fmodf},
    {"fmin", (uintptr_t)fmin},
    {"fminf", (uintptr_t)fminf},
    {"fmax", (uintptr_t)fmax},
    {"fmaxf", (uintptr_t)fmaxf},
    {"fma", (uintptr_t)fma},
    {"fmaf", (uintptr_t)fmaf},
    {"sqrt", (uintptr_t)sqrt},
    {"sqrtf", (uintptr_t)sqrtf},
    {"cbrt", (uintptr_t)cbrt},
    {"cbrtf", (uintptr_t)cbrtf},
    {"hypot", (uintptr_t)hypot},
    {"hypotf", (uintptr_t)hypotf},
    {"pow", (uintptr_t)pow},
    {"powf", (uintptr_t)powf},
    {"exp", (uintptr_t)exp},
    {"expf", (uintptr_t)expf},
    {"exp2", (uintptr_t)exp2},
    {"exp2f", (uintptr_t)exp2f},
    {"expm1", (uintptr_t)expm1},
    {"expm1f", (uintptr_t)expm1f},
    {"log", (uintptr_t)log},
    {"logf", (uintptr_t)logf},
    {"log2", (uintptr_t)log2},
    {"log2f", (uintptr_t)log2f},
    {"log10", (uintptr_t)log10},
    {"log10f", (uintptr_t)log10f},
    {"log1p", (uintptr_t)log1p},
    {"log1pf", (uintptr_t)log1pf},
    {"sin", (uintptr_t)sin},
    {"sinf", (uintptr_t)sinf},
    {"cos", (uintptr_t)cos},
    {"cosf", (uintptr_t)cosf},
    {"tan", (uintptr_t)tan},
    {"tanf", (uintptr_t)tanf},
    {"asin", (uintptr_t)asin},
    {"asinf", (uintptr_t)asinf},
    {"acos", (uintptr_t)acos},
    {"acosf", (uintptr_t)acosf},
    {"atan", (uintptr_t)atan},
    {"atanf", (uintptr_t)atanf},
    {"atan2", (uintptr_t)atan2},
    {"atan2f", (uintptr_t)atan2f},
    {"sinh", (uintptr_t)sinh},
    {"sinhf", (uintptr_t)sinhf},
    {"cosh", (uintptr_t)cosh},
    {"coshf", (uintptr_t)coshf},
    {"tanh", (uintptr_t)tanh},
    {"tanhf", (uintptr_t)tanhf},
    {"ldexp", (uintptr_t)ldexp},
    {"ldexpf", (uintptr_t)ldexpf},
    {"frexp", (uintptr_t)frexp},
    {"frexpf", (uintptr_t)frexpf},
    {"modf", (uintptr_t)modf},
    {"modff", (uintptr_t)modff},
    {"scalbn", (uintptr_t)scalbn},
    {"scalbnf", (uintptr_t)scalbnf},
    {"ilogb", (uintptr_t)ilogb},
    {"ilogbf", (uintptr_t)ilogbf},
    {"logb", (uintptr_t)logb},
    {"logbf", (uintptr_t)logbf},
    {"nan", (uintptr_t)nan},
    {"nanf", (uintptr_t)nanf},
};

void micros_dl_register_host_exports(
    const struct micros_dl_host_export *entries,
    size_t count
)
{
    bool sorted = true;

    dl_host_exports = entries;
    dl_host_export_count = entries != NULL ? count : 0U;
    for (size_t i = 1U; i < dl_host_export_count; ++i) {
        if (strcmp(entries[i - 1U].name, entries[i].name) >= 0) {
            sorted = false;
            break;
        }
    }
    dl_host_exports_sorted = sorted;
}

static bool dl_is_builtin_runtime_soname(const char *name)
{
    static const char *const k_builtin[] = {
        "libc.so",
        "libc.so.0",
        "libc.so.12",
        "libm.so",
        "libm.so.0",
        "libpthread.so",
        "libpthread.so.0",
        "libdl.so",
        "libdl.so.0",
        "librt.so",
        "librt.so.0",
        "libutil.so",
        "libmicros.so",
    };

    if (name == NULL) {
        return false;
    }
    for (size_t i = 0U; i < sizeof(k_builtin) / sizeof(k_builtin[0]); ++i) {
        if (strcmp(name, k_builtin[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool dl_is_secure(void)
{
    return dl_secure_mode || getuid() != geteuid() || getgid() != getegid();
}

static uintptr_t dl_lookup_libc_export(const char *name, bool *found_out)
{
    if (dl_host_exports != NULL && dl_host_export_count > 0U) {
        if (dl_host_exports_sorted) {
            size_t lo = 0U;
            size_t hi = dl_host_export_count;

            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2U;
                int cmp = strcmp(dl_host_exports[mid].name, name);

                if (cmp == 0) {
                    *found_out = true;
                    return dl_host_exports[mid].addr;
                }
                if (cmp < 0) {
                    lo = mid + 1U;
                } else {
                    hi = mid;
                }
            }
        } else {
            for (size_t i = 0; i < dl_host_export_count; ++i) {
                if (strcmp(dl_host_exports[i].name, name) == 0) {
                    *found_out = true;
                    return dl_host_exports[i].addr;
                }
            }
        }
    }
    for (size_t i = 0; i < sizeof(dl_libc_exports) / sizeof(dl_libc_exports[0]); ++i) {
        if (strcmp(dl_libc_exports[i].name, name) == 0) {
            *found_out = true;
            return dl_libc_exports[i].addr;
        }
    }
    *found_out = false;
    return 0;
}

static uint64_t dl_thread_key(void)
{
    if (plibc_pthread_hooks != NULL && plibc_pthread_hooks->thread_key_hook != NULL) {
        return plibc_pthread_hooks->thread_key_hook();
    }
    return 0;
}

static struct dl_err_slot *dl_get_err_slot(bool create)
{
    uint64_t key = dl_thread_key();
    size_t idx = (size_t)(key & (uint64_t)(PLIBC_DL_MAX_ERR_SLOTS - 1U));
    struct dl_err_slot *slots = __atomic_load_n(&dl_err_slots, __ATOMIC_ACQUIRE);
    struct dl_err_slot *entry;

    if (slots == NULL) {
        struct dl_err_slot *fresh;
        struct dl_err_slot *expected = NULL;

        if (!create) {
            return NULL;
        }
        fresh = (struct dl_err_slot *)calloc(
            PLIBC_DL_MAX_ERR_SLOTS, sizeof(*fresh)
        );
        if (fresh == NULL) {
            return NULL;
        }
        if (!__atomic_compare_exchange_n(
                &dl_err_slots, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE
            )) {
            free(fresh);
            slots = expected;
        } else {
            slots = fresh;
        }
    }
    entry = &slots[idx];
    if (entry->used && entry->thread_key == key) {
        return entry;
    }
    if (!create) {
        return NULL;
    }
    entry->used = true;
    entry->thread_key = key;
    entry->pending = false;
    entry->msg[0] = '\0';
    return entry;
}

static void dl_set_error(const char *msg)
{
    struct dl_err_slot *slot = dl_get_err_slot(true);
    size_t len;

    if (slot == NULL || msg == NULL) {
        return;
    }
    len = strlen(msg);
    if (len >= PLIBC_DL_ERR_MAX) {
        len = PLIBC_DL_ERR_MAX - 1U;
    }
    memcpy(slot->msg, msg, len);
    slot->msg[len] = '\0';
    slot->pending = true;
}

static void *dl_encode_handle(int slot)
{
    uint32_t gen = dl_objects[slot].generation;

    return (void *)(((uintptr_t)gen << 8) | (uintptr_t)0x40U | (uintptr_t)(slot + 1));
}

static int dl_decode_handle(void *handle)
{
    uintptr_t raw = (uintptr_t)handle;
    int slot;

    if (handle == NULL || handle == RTLD_NEXT || handle == DL_MAIN_HANDLE) {
        return -1;
    }
    if ((raw & (uintptr_t)0x40U) == 0) {
        return -1;
    }
    slot = (int)(raw & (uintptr_t)0x1fU) - 1;
    if (slot < 0 || slot >= PLIBC_DL_MAX_OBJECTS) {
        return -1;
    }
    if (dl_objects[slot].state != DL_OBJ_LOADED || dl_encode_handle(slot) != handle) {
        return -1;
    }
    return slot;
}

static int dl_to_mman_prot(uint32_t prot)
{
    int out = PROT_NONE;

    if ((prot & PLIBC_DL_PROT_READ) != 0) {
        out |= PROT_READ;
    }
    if ((prot & PLIBC_DL_PROT_WRITE) != 0) {
        out |= PROT_WRITE;
    }
    if ((prot & PLIBC_DL_PROT_EXEC) != 0) {
        out |= PROT_EXEC;
    }
    return out;
}

static void dl_extract_dir(const char *path, char *out, size_t cap)
{
    const char *slash = strrchr(path, '/');

    if (slash == NULL) {
        out[0] = '.';
        out[1] = '\0';
        return;
    }
    if (slash == path) {
        out[0] = '/';
        out[1] = '\0';
        return;
    }
    size_t len = (size_t)(slash - path);

    if (len >= cap) {
        len = cap - 1U;
    }
    memcpy(out, path, len);
    out[len] = '\0';
}

static int dl_try_open_in_dir(const char *dir, size_t dir_len, const char *name, char *resolved, size_t cap)
{
    size_t nlen = strlen(name);
    size_t pos = 0;

    if (dir_len == 0) {
        dir = ".";
        dir_len = 1;
    }
    while (dir_len > 1 && dir[dir_len - 1] == '/') {
        --dir_len;
    }
    if (dir_len + 1U + nlen + 1U > cap) {
        return -1;
    }
    memcpy(resolved, dir, dir_len);
    pos = dir_len;
    if (pos == 0 || resolved[pos - 1] != '/') {
        resolved[pos++] = '/';
    }
    memcpy(resolved + pos, name, nlen);
    resolved[pos + nlen] = '\0';
    return open(resolved, O_RDONLY | O_CLOEXEC);
}

static int dl_try_open_colon_list(
    const char *list,
    const char *origin_dir,
    bool secure,
    const char *name,
    char *resolved,
    size_t cap
)
{
    const char *p = list;

    if (p == NULL || *p == '\0') {
        return -1;
    }
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t len = colon != NULL ? (size_t)(colon - p) : strlen(p);
        char expanded[PLIBC_DL_PATH_MAX];

        if (plibc_dl_expand_rpath_entry(p, len, origin_dir, secure, expanded, sizeof(expanded))) {
            int fd = dl_try_open_in_dir(expanded, strlen(expanded), name, resolved, cap);

            if (fd >= 0) {
                return fd;
            }
        }
        if (colon == NULL) {
            return -1;
        }
        p = colon + 1;
    }
}

static int dl_open_library_file(const char *file, int loader_slot, char *resolved, size_t cap)
{
    bool secure = dl_is_secure();

    if (strchr(file, '/') != NULL) {
        size_t len = strlen(file);

        if (len >= cap) {
            return -1;
        }
        memcpy(resolved, file, len + 1U);
        return open(file, O_RDONLY | O_CLOEXEC);
    }

    if (loader_slot >= 0) {
        const struct dl_object *loader = &dl_objects[loader_slot];

        if (loader->dyn.has_rpath && !loader->dyn.has_runpath) {
            const char *rp = plibc_dl_dyn_string(
                loader->map_base, &loader->plan, &loader->dyn, loader->dyn.rpath_off
            );
            int fd = dl_try_open_colon_list(rp, loader->dir, secure, file, resolved, cap);

            if (fd >= 0) {
                return fd;
            }
        }
    }

    if (!secure) {
        int fd = dl_try_open_colon_list(getenv("LD_LIBRARY_PATH"), NULL, false, file, resolved, cap);

        if (fd >= 0) {
            return fd;
        }
    }

    if (loader_slot >= 0) {
        const struct dl_object *loader = &dl_objects[loader_slot];

        if (loader->dyn.has_runpath) {
            const char *rp = plibc_dl_dyn_string(
                loader->map_base, &loader->plan, &loader->dyn, loader->dyn.runpath_off
            );
            int fd = dl_try_open_colon_list(rp, loader->dir, secure, file, resolved, cap);

            if (fd >= 0) {
                return fd;
            }
        }
        if (!secure && loader->dir[0] != '\0') {
            int fd = dl_try_open_in_dir(loader->dir, strlen(loader->dir), file, resolved, cap);

            if (fd >= 0) {
                return fd;
            }
        }
    }

    if (!secure && dl_cli_library_path != NULL && dl_cli_library_path[0] != '\0') {
        int fd = dl_try_open_colon_list(dl_cli_library_path, NULL, false, file, resolved, cap);

        if (fd >= 0) {
            return fd;
        }
    }

    static const char *const default_dirs[] = {"/lib", "/usr/lib"};

    for (size_t i = 0; i < sizeof(default_dirs) / sizeof(default_dirs[0]); ++i) {
        int fd = dl_try_open_in_dir(
            default_dirs[i], strlen(default_dirs[i]), file, resolved, cap
        );

        if (fd >= 0) {
            return fd;
        }
    }
    return -1;
}

static bool dl_lookup_in_global(
    const char *name,
    uint32_t min_order_exclusive,
    int skip_slot,
    uintptr_t *addr_out,
    uint64_t *size_out
)
{
    int order_slots[PLIBC_DL_MAX_OBJECTS];
    size_t count = 0;

    for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
        if (
            i != skip_slot
            && dl_objects[i].state == DL_OBJ_LOADED
            && dl_objects[i].global
            && dl_objects[i].search_order > min_order_exclusive
        ) {
            order_slots[count++] = i;
        }
    }
    /* Insertion sort ascending by BFS search_order (N <= 16). */
    for (size_t i = 1; i < count; ++i) {
        int key = order_slots[i];
        size_t j = i;

        while (j > 0 && dl_objects[order_slots[j - 1]].search_order > dl_objects[key].search_order) {
            order_slots[j] = order_slots[j - 1];
            --j;
        }
        order_slots[j] = key;
    }
    for (size_t i = 0; i < count; ++i) {
        const struct dl_object *o = &dl_objects[order_slots[i]];

        if (plibc_dl_lookup_symbol(
                o->map_base, &o->plan, &o->dyn, o->load_bias, name, addr_out, size_out, NULL
            )) {
            return true;
        }
    }
    return false;
}

static bool dl_lookup_bfs_tree(
    int root_slot, int skip_slot, const char *name, uintptr_t *addr_out, uint64_t *size_out
)
{
    int queue[PLIBC_DL_MAX_OBJECTS];
    bool visited[PLIBC_DL_MAX_OBJECTS];
    size_t head = 0;
    size_t tail = 0;

    if (root_slot < 0 || root_slot >= PLIBC_DL_MAX_OBJECTS) {
        return false;
    }
    memset(visited, 0, sizeof(visited));
    visited[root_slot] = true;
    queue[tail++] = root_slot;

    while (head < tail) {
        int cur = queue[head++];
        const struct dl_object *o = &dl_objects[cur];

        if (o->state != DL_OBJ_LOADED && o->state != DL_OBJ_LOADING) {
            continue;
        }
        if (cur != skip_slot) {
            if (plibc_dl_lookup_symbol(
                    o->map_base, &o->plan, &o->dyn, o->load_bias, name, addr_out, size_out, NULL
                )) {
                return true;
            }
        }
        for (size_t i = 0; i < o->dep_count; ++i) {
            int d = o->deps[i];

            if (d >= 0 && d < PLIBC_DL_MAX_OBJECTS && !visited[d]) {
                visited[d] = true;
                queue[tail++] = d;
            }
        }
    }
    return false;
}

static bool dl_reloc_resolver(
    void *ctx_ptr,
    const char *name,
    bool is_copy_reloc,
    uintptr_t *addr_out,
    uint64_t *size_out
)
{
    const struct dl_resolve_ctx *ctx = (const struct dl_resolve_ctx *)ctx_ptr;
    int skip = is_copy_reloc ? ctx->self_slot : -1;
    bool libc_found = false;
    uintptr_t libc_addr;

    if (dl_lookup_in_global(name, 0, skip, addr_out, size_out)) {
        return true;
    }
    if (dl_lookup_bfs_tree(ctx->root_slot, skip, name, addr_out, size_out)) {
        return true;
    }
    if (ctx->self_slot != ctx->root_slot
        && dl_lookup_bfs_tree(ctx->self_slot, skip, name, addr_out, size_out)) {
        return true;
    }
    if (!is_copy_reloc) {
        libc_addr = dl_lookup_libc_export(name, &libc_found);
        if (libc_found) {
            *addr_out = libc_addr;
            *size_out = 0;
            return true;
        }
    }
    return false;
}

static void dl_promote_tree_global(int root_slot, struct dl_load_batch *batch)
{
    int queue[PLIBC_DL_MAX_OBJECTS];
    bool visited[PLIBC_DL_MAX_OBJECTS];
    size_t head = 0;
    size_t tail = 0;

    if (root_slot < 0 || root_slot >= PLIBC_DL_MAX_OBJECTS) {
        return;
    }
    memset(visited, 0, sizeof(visited));
    visited[root_slot] = true;
    queue[tail++] = root_slot;

    while (head < tail) {
        int cur = queue[head++];
        struct dl_object *o = &dl_objects[cur];

        if (o->state != DL_OBJ_LOADED && o->state != DL_OBJ_LOADING) {
            continue;
        }
        if (batch != NULL && !batch->had_prev_global[cur]) {
            batch->had_prev_global[cur] = true;
            batch->prev_global[cur] = o->global;
        }
        o->global = true;
        for (size_t i = 0; i < o->dep_count; ++i) {
            int d = o->deps[i];

            if (d >= 0 && d < PLIBC_DL_MAX_OBJECTS && !visited[d]) {
                visited[d] = true;
                queue[tail++] = d;
            }
        }
    }
}

struct dl_fd_reader {
    int fd;
    uint64_t cursor;
    bool cursor_known;
};

/* Stream exact file slices directly via VFS client (avoiding cancellation points and full-file heap copies). */
static bool dl_fd_read_at(void *ctx, uint64_t offset, uint8_t *dst, size_t length)
{
    struct dl_fd_reader *r = (struct dl_fd_reader *)ctx;
    size_t total = 0;

    if (r == NULL || r->fd < 0) {
        return false;
    }
    if (length == 0U) {
        return true;
    }
    if (!r->cursor_known || r->cursor != offset) {
        if (lseek(r->fd, (off_t)offset, SEEK_SET) == (off_t)-1) {
            r->cursor_known = false;
            return false;
        }
        r->cursor = offset;
        r->cursor_known = true;
    }
    while (total < length) {
        struct app_vfs_result res = {0};
        struct app_client *client;
        enum app_client_error cerr;
        size_t chunk = length - total;
        int cslot = -1;

        if (chunk > VFS_TRANSFER_MAX) {
            chunk = VFS_TRANSFER_MAX;
        }
        client = plibc_acquire_client(&cslot);
        if (client == NULL) {
            r->cursor_known = false;
            return false;
        }
        cerr = app_read(client, (uint32_t)r->fd, chunk, &res);
        if (cerr == APP_CLIENT_OK && res.result == VFS_RESULT_OK) {
            if (res.count > 0) {
                memcpy(dst + total, client->page, res.count);
                total += (size_t)res.count;
                r->cursor += (uint64_t)res.count;
            }
            plibc_release_client(cslot);
            if (res.count == 0) {
                break;
            }
            continue;
        }
        plibc_release_client(cslot);
        if (cerr == APP_CLIENT_OK && res.result == VFS_RESULT_INTERRUPTED) {
            continue;
        }
        r->cursor_known = false;
        return false;
    }
    return total == length;
}

static bool dl_seg_overlaps_other(
    const struct plibc_dl_image_plan *plan,
    size_t self_idx,
    uint64_t page_start,
    uint64_t page_end
)
{
    for (size_t j = 0; j < plan->load_count; ++j) {
        const struct plibc_dl_segment *o = &plan->loads[j];
        uint64_t o_start;
        uint64_t o_end;

        if (j == self_idx || o->mem_size == 0U) {
            continue;
        }
        o_start = (o->vaddr - plan->min_vaddr) & ~(uint64_t)4095U;
        o_end = ((o->vaddr - plan->min_vaddr) + o->mem_size + 4095U) & ~(uint64_t)4095U;
        if (o_start < page_end && page_start < o_end) {
            return true;
        }
    }
    return false;
}

static bool dl_load_segments_shared(
    int fd,
    size_t file_size,
    struct dl_fd_reader *reader,
    const struct plibc_dl_image_plan *plan,
    uint8_t *mapped,
    size_t mapped_size,
    char *err,
    size_t err_cap
)
{
    for (size_t i = 0; i < plan->load_count; ++i) {
        const struct plibc_dl_segment *seg = &plan->loads[i];
        uint64_t dst_off;
        uint64_t full_len = 0U;
        bool shared_mapped = false;

        if (seg->vaddr < plan->min_vaddr) {
            snprintf(err, err_cap, "PT_LOAD segment vaddr below min_vaddr");
            return false;
        }
        dst_off = seg->vaddr - plan->min_vaddr;
        if (dst_off > mapped_size || seg->mem_size > mapped_size - dst_off
            || seg->file_offset > file_size || seg->file_size > file_size - seg->file_offset) {
            snprintf(err, err_cap, "PT_LOAD segment out of range");
            return false;
        }
        /* Map page-aligned full-page prefixes of readable non-writable PT_LOAD segments (.text/.rodata)
         * via MAP_PRIVATE|MAP_FIXED so VM's unified page cache physically shares them across processes. */
        if ((seg->prot & PLIBC_DL_PROT_READ) != 0U
            && (seg->prot & PLIBC_DL_PROT_WRITE) == 0U
            && (seg->vaddr & 4095U) == 0U
            && (seg->file_offset & 4095U) == 0U
            && seg->file_size >= 4096U) {
            full_len = seg->file_size & ~(uint64_t)4095U;
            if (!dl_seg_overlaps_other(plan, i, dst_off, dst_off + full_len)) {
                int sprot = PROT_READ
                    | ((seg->prot & PLIBC_DL_PROT_EXEC) != 0U ? PROT_EXEC : 0);
                void *sm = mmap(
                    mapped + dst_off, (size_t)full_len, sprot,
                    MAP_PRIVATE | MAP_FIXED, fd, (off_t)seg->file_offset
                );
                if (sm != MAP_FAILED) {
                    shared_mapped = true;
                } else {
                    /* Restore anonymous RW backing in case MAP_FIXED unmapped the range before failing. */
                    if (mmap(
                            mapped + dst_off, (size_t)full_len, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0
                        ) == MAP_FAILED) {
                        snprintf(err, err_cap, "mmap restore failed after shared PT_LOAD fallback");
                        return false;
                    }
                }
            }
        }
        if (shared_mapped) {
            uint64_t rem = seg->file_size - full_len;
            if (rem > 0U
                && !dl_fd_read_at(
                       reader, seg->file_offset + full_len,
                       mapped + dst_off + full_len, (size_t)rem
                   )) {
                snprintf(err, err_cap, "I/O error streaming PT_LOAD tail");
                return false;
            }
        } else if (seg->file_size > 0U
                   && !dl_fd_read_at(
                          reader, seg->file_offset, mapped + dst_off, (size_t)seg->file_size
                      )) {
            snprintf(err, err_cap, "I/O error streaming PT_LOAD segment");
            return false;
        }
    }
    return true;
}

static int dl_load_recursive_ex(
    const char *file,
    int direct_fd,
    int loader_slot,
    bool make_global,
    bool is_top_level,
    bool pin_loaded,
    struct dl_load_batch *batch,
    char *err,
    size_t err_cap
)
{
    char *resolved = (char *)malloc(PLIBC_DL_PATH_MAX);
    struct stat st;
    int fd;
    bool own_fd = (direct_fd < 0);
    off_t saved_off = (off_t)-1;
    size_t file_size = 0;
    int slot = -1;
    struct dl_object *obj;
    struct dl_fd_reader reader;
    void *mapped;

    if (resolved == NULL) {
        snprintf(err, err_cap, "out of memory");
        return -1;
    }

    /* Deduplicate bare soname against already-loaded objects' DT_SONAME before opening. */
    if (direct_fd < 0 && strchr(file, '/') == NULL) {
        for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
            if ((dl_objects[i].state == DL_OBJ_LOADED || dl_objects[i].state == DL_OBJ_LOADING)
                && dl_objects[i].dyn.has_soname) {
                const char *sn = plibc_dl_dyn_string(
                    dl_objects[i].map_base, &dl_objects[i].plan,
                    &dl_objects[i].dyn, dl_objects[i].dyn.soname_off
                );

                if (sn != NULL && strcmp(sn, file) == 0) {
                    free(resolved);
                    if (is_top_level && dl_objects[i].state == DL_OBJ_LOADED) {
                        ++dl_objects[i].refcount;
                        batch->bumped_slots[batch->bumped_count++] = i;
                    }
                    if (make_global) {
                        dl_promote_tree_global(i, batch);
                    }
                    return i;
                }
            }
        }
    }

    if (!own_fd) {
        fd = direct_fd;
        saved_off = lseek(fd, 0, SEEK_CUR);
        if (lseek(fd, 0, SEEK_SET) == (off_t)-1) {
            free(resolved);
            snprintf(err, err_cap, "cannot seek shared object descriptor");
            return -1;
        }
        snprintf(resolved, PLIBC_DL_PATH_MAX, "%s", file != NULL && file[0] != '\0' ? file : "<fd>");
    } else {
        fd = dl_open_library_file(file, loader_slot, resolved, PLIBC_DL_PATH_MAX);
        if (fd < 0) {
            free(resolved);
            snprintf(err, err_cap, "cannot open shared object: %s", file);
            return -1;
        }
    }
    if (fstat(fd, &st) != 0) {
        if (own_fd) {
            (void)close(fd);
        } else if (saved_off >= 0) {
            (void)lseek(fd, saved_off, SEEK_SET);
        }
        free(resolved);
        snprintf(err, err_cap, "cannot stat shared object");
        return -1;
    }

    /* Deduplicate by (st_dev, st_ino). */
    for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
        if (
            (dl_objects[i].state == DL_OBJ_LOADED || dl_objects[i].state == DL_OBJ_LOADING)
            && dl_objects[i].dev == st.st_dev
            && dl_objects[i].ino == st.st_ino
        ) {
            if (own_fd) {
                (void)close(fd);
            } else if (saved_off >= 0) {
                (void)lseek(fd, saved_off, SEEK_SET);
            }
            free(resolved);
            if (is_top_level && dl_objects[i].state == DL_OBJ_LOADED) {
                ++dl_objects[i].refcount;
                batch->bumped_slots[batch->bumped_count++] = i;
            }
            if (make_global) {
                dl_promote_tree_global(i, batch);
            }
            return i;
        }
    }

    for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
        if (dl_objects[i].state == DL_OBJ_FREE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (own_fd) {
            (void)close(fd);
        } else if (saved_off >= 0) {
            (void)lseek(fd, saved_off, SEEK_SET);
        }
        free(resolved);
        snprintf(err, err_cap, "maximum loaded shared object limit reached");
        return -1;
    }

    if (!S_ISREG(st.st_mode) || st.st_size <= 0) {
        if (own_fd) {
            (void)close(fd);
        } else if (saved_off >= 0) {
            (void)lseek(fd, saved_off, SEEK_SET);
        }
        free(resolved);
        snprintf(err, err_cap, "not a regular ELF file");
        return -1;
    }
    if ((uint64_t)st.st_size > (uint64_t)PLIBC_DL_MAX_IMAGE_SIZE) {
        if (own_fd) {
            (void)close(fd);
        } else if (saved_off >= 0) {
            (void)lseek(fd, saved_off, SEEK_SET);
        }
        free(resolved);
        snprintf(err, err_cap, "shared object file exceeds 32 MiB limit");
        return -1;
    }
    file_size = (size_t)st.st_size;

    obj = &dl_objects[slot];
    {
        uint32_t next_gen = obj->generation + 1U;

        if (next_gen == 0) {
            next_gen = 1U;
        }
        memset(obj, 0, sizeof(*obj));
        obj->generation = next_gen;
    }

    reader = (struct dl_fd_reader){.fd = fd, .cursor = 0U, .cursor_known = true};
    if (!plibc_dl_parse_elf_stream(file_size, dl_fd_read_at, &reader, &obj->plan, err, err_cap)) {
        if (own_fd) {
            (void)close(fd);
        } else if (saved_off >= 0) {
            (void)lseek(fd, saved_off, SEEK_SET);
        }
        free(resolved);
        return -1;
    }
    mapped = mmap(
        NULL, (size_t)obj->plan.map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
    );
    if (mapped == MAP_FAILED) {
        if (own_fd) {
            (void)close(fd);
        } else if (saved_off >= 0) {
            (void)lseek(fd, saved_off, SEEK_SET);
        }
        free(resolved);
        snprintf(err, err_cap, "mmap failed for shared object");
        return -1;
    }
    if (!dl_load_segments_shared(
            fd, file_size, &reader, &obj->plan,
            (uint8_t *)mapped, (size_t)obj->plan.map_size, err, err_cap
        )) {
        (void)munmap(mapped, (size_t)obj->plan.map_size);
        if (own_fd) {
            (void)close(fd);
        } else if (saved_off >= 0) {
            (void)lseek(fd, saved_off, SEEK_SET);
        }
        free(resolved);
        return -1;
    }
    if (own_fd) {
        (void)close(fd);
    } else if (saved_off >= 0) {
        (void)lseek(fd, saved_off, SEEK_SET);
    }

    if (!plibc_dl_parse_dynamic((const uint8_t *)mapped, &obj->plan, &obj->dyn, err, err_cap)) {
        (void)munmap(mapped, (size_t)obj->plan.map_size);
        free(resolved);
        return -1;
    }

    obj->state = DL_OBJ_LOADING;
    obj->refcount = is_top_level ? 1U : 0U;
    obj->global = make_global;
    obj->pinned = pin_loaded;
    obj->dev = st.st_dev;
    obj->ino = st.st_ino;
    obj->map_base = (uint8_t *)mapped;
    obj->map_size = (size_t)obj->plan.map_size;
    obj->load_bias = (uintptr_t)mapped - (uintptr_t)obj->plan.min_vaddr;
    {
        size_t rlen = strlen(resolved);

        if (rlen >= sizeof(obj->path)) {
            rlen = sizeof(obj->path) - 1U;
        }
        memcpy(obj->path, resolved, rlen);
        obj->path[rlen] = '\0';
    }
    dl_extract_dir(resolved, obj->dir, sizeof(obj->dir));
    free(resolved);

    /* Recursively load DT_NEEDED dependencies BEFORE appending self (dependency-first init order). */
    for (size_t i = 0; i < obj->dyn.needed_count; ++i) {
        const char *dep_name = plibc_dl_dyn_string(
            obj->map_base, &obj->plan, &obj->dyn, obj->dyn.needed_offs[i]
        );
        int dep_slot;

        if (dep_name == NULL || dep_name[0] == '\0') {
            snprintf(err, err_cap, "invalid DT_NEEDED string");
            goto fail_self;
        }
        if (dl_is_builtin_runtime_soname(dep_name)) {
            continue;
        }
        dep_slot = dl_load_recursive_ex(
            dep_name, -1, slot, make_global, false, pin_loaded, batch, err, err_cap
        );
        if (dep_slot < 0) {
            goto fail_self;
        }
        obj->deps[obj->dep_count++] = dep_slot;
    }

    batch->new_slots[batch->new_count++] = slot;
    return slot;

fail_self:
    (void)munmap(obj->map_base, obj->map_size);
    {
        uint32_t gen = obj->generation;

        memset(obj, 0, sizeof(*obj));
        obj->generation = gen;
    }
    return -1;
}

static void dl_rollback_batch(const struct dl_load_batch *batch)
{
    for (size_t i = 0; i < batch->bumped_count; ++i) {
        int s = batch->bumped_slots[i];

        if (dl_objects[s].refcount > 0) {
            --dl_objects[s].refcount;
        }
    }
    for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
        if (batch->had_prev_global[i]) {
            dl_objects[i].global = batch->prev_global[i];
        }
    }
    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];
        uint32_t gen = dl_objects[s].generation;

        if (dl_objects[s].map_base != NULL) {
            (void)munmap(dl_objects[s].map_base, dl_objects[s].map_size);
        }
        memset(&dl_objects[s], 0, sizeof(dl_objects[s]));
        dl_objects[s].generation = gen;
    }
}

static void dl_assign_bfs_search_order(int root_slot, const struct dl_load_batch *batch)
{
    bool in_batch[PLIBC_DL_MAX_OBJECTS];
    bool visited[PLIBC_DL_MAX_OBJECTS];
    int queue[PLIBC_DL_MAX_OBJECTS];
    size_t head = 0;
    size_t tail = 0;

    memset(in_batch, 0, sizeof(in_batch));
    memset(visited, 0, sizeof(visited));
    for (size_t i = 0; i < batch->new_count; ++i) {
        in_batch[batch->new_slots[i]] = true;
    }
    visited[root_slot] = true;
    queue[tail++] = root_slot;
    while (head < tail) {
        int cur = queue[head++];

        if (in_batch[cur]) {
            dl_objects[cur].search_order = ++dl_search_seq;
        }
        for (size_t i = 0; i < dl_objects[cur].dep_count; ++i) {
            int d = dl_objects[cur].deps[i];

            if (d >= 0 && d < PLIBC_DL_MAX_OBJECTS && !visited[d]) {
                visited[d] = true;
                queue[tail++] = d;
            }
        }
    }
    /* Assign any remaining batch slots defensively. */
    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];

        if (dl_objects[s].search_order == 0) {
            dl_objects[s].search_order = ++dl_search_seq;
        }
    }
}

static void dl_run_constructors(struct dl_object *obj)
{
    if (obj->ctors_ran) {
        return;
    }
    obj->ctors_ran = true;
    if (obj->dyn.has_init) {
        void (*fn)(void) = (void (*)(void))(obj->load_bias + (uintptr_t)obj->dyn.init_va);

        fn();
    }
    if (obj->dyn.has_init_array && obj->dyn.init_arraysz > 0) {
        size_t count = (size_t)(obj->dyn.init_arraysz / 8U);
        const uint8_t *arr = obj->map_base + (obj->dyn.init_array_va - obj->plan.min_vaddr);

        for (size_t i = 0; i < count; ++i) {
            uintptr_t addr = 0;

            memcpy(&addr, arr + i * 8U, sizeof(addr));
            if (addr != 0 && addr != ~(uintptr_t)0) {
                void (*fn)(void) = (void (*)(void))addr;

                fn();
            }
        }
    }
}

static void dl_run_destructors(struct dl_object *obj)
{
    if (!obj->ctors_ran) {
        return;
    }
    if (obj->dyn.has_fini_array && obj->dyn.fini_arraysz > 0) {
        size_t count = (size_t)(obj->dyn.fini_arraysz / 8U);
        const uint8_t *arr = obj->map_base + (obj->dyn.fini_array_va - obj->plan.min_vaddr);

        for (size_t i = count; i > 0; --i) {
            uintptr_t addr = 0;

            memcpy(&addr, arr + (i - 1U) * 8U, sizeof(addr));
            if (addr != 0 && addr != ~(uintptr_t)0) {
                void (*fn)(void) = (void (*)(void))addr;

                fn();
            }
        }
    }
    if (obj->dyn.has_fini) {
        void (*fn)(void) = (void (*)(void))(obj->load_bias + (uintptr_t)obj->dyn.fini_va);

        fn();
    }
}

static void dl_exit_fini_all(void)
{
    for (;;) {
        int victim = -1;
        uint32_t highest_init = 0;

        for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
            if (dl_objects[i].state == DL_OBJ_LOADED && dl_objects[i].init_order >= highest_init) {
                highest_init = dl_objects[i].init_order;
                victim = i;
            }
        }
        if (victim < 0) {
            break;
        }
        dl_objects[victim].state = DL_OBJ_UNLOADING;
        dl_run_destructors(&dl_objects[victim]);
        if (dl_objects[victim].map_base != NULL) {
            (void)munmap(dl_objects[victim].map_base, dl_objects[victim].map_size);
        }
        {
            uint32_t gen = dl_objects[victim].generation;

            memset(&dl_objects[victim], 0, sizeof(dl_objects[victim]));
            dl_objects[victim].generation = gen;
        }
    }
}

static bool dl_apply_protections(struct dl_object *obj, char *err, size_t err_cap)
{
    struct plibc_dl_protect_run *runs = (struct plibc_dl_protect_run *)malloc(
        sizeof(*runs) * PLIBC_DL_MAX_PROTECT_RUNS
    );
    size_t run_count = 0;

    if (runs == NULL) {
        snprintf(err, err_cap, "out of memory for protection plan");
        return false;
    }
    if (!plibc_dl_build_protect_plan(
            &obj->plan, runs, PLIBC_DL_MAX_PROTECT_RUNS, &run_count, err, err_cap
        )) {
        free(runs);
        return false;
    }
    for (size_t i = 0; i < run_count; ++i) {
        int mprot = dl_to_mman_prot(runs[i].prot);

        if (mprotect(obj->map_base + runs[i].offset, (size_t)runs[i].length, mprot) != 0) {
            free(runs);
            snprintf(err, err_cap, "mprotect failed applying W^X/RELRO permissions");
            return false;
        }
    }
    free(runs);
    return true;
}

void *dlopen(const char *file, int mode)
{
    int bind_bits = mode & (RTLD_LAZY | RTLD_NOW);
    int unknown_bits = mode & ~(RTLD_LAZY | RTLD_NOW | RTLD_GLOBAL | RTLD_LOCAL);
    bool make_global = (mode & RTLD_GLOBAL) != 0;
    struct dl_load_batch *batch;
    char err[PLIBC_DL_ERR_MAX];
    int root_slot;

    if (unknown_bits != 0 || bind_bits == 0 || bind_bits == (RTLD_LAZY | RTLD_NOW)) {
        dl_set_error("invalid dlopen mode");
        return NULL;
    }
    if (file == NULL || dl_is_builtin_runtime_soname(file)) {
        return DL_MAIN_HANDLE;
    }
    if (file[0] == '\0') {
        dl_set_error("empty shared object filename");
        return NULL;
    }

    batch = (struct dl_load_batch *)calloc(1, sizeof(*batch));
    if (batch == NULL) {
        dl_set_error("out of memory");
        return NULL;
    }
    err[0] = '\0';

    root_slot = dl_load_recursive_ex(file, -1, -1, make_global, true, false, batch, err, sizeof(err));
    if (root_slot < 0) {
        dl_rollback_batch(batch);
        free(batch);
        dl_set_error(err[0] != '\0' ? err : "dlopen failed");
        return NULL;
    }

    /* Phase 2: Relocate every newly loaded object in the batch. */
    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];
        struct dl_resolve_ctx rctx = {.root_slot = root_slot, .self_slot = s};

        if (!plibc_dl_apply_relocations(
                dl_objects[s].map_base,
                &dl_objects[s].plan,
                &dl_objects[s].dyn,
                dl_objects[s].load_bias,
                dl_reloc_resolver,
                &rctx,
                err,
                sizeof(err)
            )) {
            dl_rollback_batch(batch);
            free(batch);
            dl_set_error(err[0] != '\0' ? err : "relocation failed");
            return NULL;
        }
    }

    /* Phase 3: Apply W^X and RELRO page protections and synchronize I-cache. */
    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];

        if (!dl_apply_protections(&dl_objects[s], err, sizeof(err))) {
            dl_rollback_batch(batch);
            free(batch);
            dl_set_error(err[0] != '\0' ? err : "mprotect failed");
            return NULL;
        }
    }
    if (batch->new_count > 0) {
        __asm__ volatile("fence.i" ::: "memory");
        plibc_dlfcn_exit_hook = dl_exit_fini_all;
    }

    /* Phase 4: Commit objects (post-order init_order, BFS search_order) and run constructors. */
    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];

        dl_objects[s].state = DL_OBJ_LOADED;
        dl_objects[s].init_order = ++dl_init_seq;
    }
    if (batch->new_count > 0) {
        dl_assign_bfs_search_order(root_slot, batch);
    }
    for (size_t i = 0; i < batch->new_count; ++i) {
        dl_run_constructors(&dl_objects[batch->new_slots[i]]);
    }

    free(batch);
    return dl_encode_handle(root_slot);
}

void *dlsym(void *restrict handle, const char *restrict name)
{
    uintptr_t addr = 0;
    uint64_t sz = 0;
    bool found = false;

    if (name == NULL || name[0] == '\0') {
        dl_set_error("invalid symbol name");
        return NULL;
    }

    if (handle == RTLD_DEFAULT || handle == DL_MAIN_HANDLE) {
        if (dl_lookup_in_global(name, 0, -1, &addr, &sz)) {
            return (void *)addr;
        }
        addr = dl_lookup_libc_export(name, &found);
        if (found) {
            return (void *)addr;
        }
        dl_set_error("undefined symbol");
        return NULL;
    }

    if (handle == RTLD_NEXT) {
        uintptr_t caller = (uintptr_t)__builtin_return_address(0);
        uint32_t min_order = 0;

        for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
            if (dl_objects[i].state == DL_OBJ_LOADED) {
                uintptr_t base = (uintptr_t)dl_objects[i].map_base;

                if (caller >= base && caller < base + dl_objects[i].map_size) {
                    min_order = dl_objects[i].search_order;
                    break;
                }
            }
        }
        if (dl_lookup_in_global(name, min_order, -1, &addr, &sz)) {
            return (void *)addr;
        }
        addr = dl_lookup_libc_export(name, &found);
        if (found) {
            return (void *)addr;
        }
        dl_set_error("undefined symbol for RTLD_NEXT");
        return NULL;
    }

    {
        int slot = dl_decode_handle(handle);

        if (slot < 0) {
            dl_set_error("invalid handle in dlsym");
            return NULL;
        }
        if (dl_lookup_bfs_tree(slot, -1, name, &addr, &sz)) {
            return (void *)addr;
        }
        dl_set_error("symbol not found");
        return NULL;
    }
}

static void dl_mark_reachable(bool reachable[PLIBC_DL_MAX_OBJECTS])
{
    int queue[PLIBC_DL_MAX_OBJECTS];
    size_t head = 0;
    size_t tail = 0;

    memset(reachable, 0, sizeof(bool) * PLIBC_DL_MAX_OBJECTS);
    for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
        if (
            (dl_objects[i].state == DL_OBJ_LOADED && dl_objects[i].refcount > 0)
            || dl_objects[i].state == DL_OBJ_UNLOADING
            || dl_objects[i].state == DL_OBJ_LOADING
        ) {
            reachable[i] = true;
            queue[tail++] = i;
        }
    }
    while (head < tail) {
        int cur = queue[head++];

        for (size_t j = 0; j < dl_objects[cur].dep_count; ++j) {
            int dep = dl_objects[cur].deps[j];

            if (dep >= 0 && dep < PLIBC_DL_MAX_OBJECTS
                && (dl_objects[dep].state == DL_OBJ_LOADED
                    || dl_objects[dep].state == DL_OBJ_UNLOADING
                    || dl_objects[dep].state == DL_OBJ_LOADING)
                && !reachable[dep]) {
                reachable[dep] = true;
                queue[tail++] = dep;
            }
        }
    }
}

int dlclose(void *handle)
{
    int slot;

    if (handle == DL_MAIN_HANDLE) {
        return 0;
    }
    slot = dl_decode_handle(handle);
    if (slot < 0) {
        dl_set_error("invalid handle in dlclose");
        return -1;
    }
    if (dl_objects[slot].refcount > 0 && (!dl_objects[slot].pinned || dl_objects[slot].refcount > 1U)) {
        --dl_objects[slot].refcount;
    }

    /* Iteratively unload unreachable objects in reverse init_order (handles cycles & re-entrancy). */
    for (;;) {
        bool reachable[PLIBC_DL_MAX_OBJECTS];
        int victim = -1;
        uint32_t highest_init = 0;

        dl_mark_reachable(reachable);
        for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
            if (
                dl_objects[i].state == DL_OBJ_LOADED
                && !reachable[i]
                && dl_objects[i].init_order >= highest_init
            ) {
                highest_init = dl_objects[i].init_order;
                victim = i;
            }
        }
        if (victim < 0) {
            break;
        }
        dl_objects[victim].state = DL_OBJ_UNLOADING;
        dl_run_destructors(&dl_objects[victim]);
        if (dl_objects[victim].map_base != NULL) {
            (void)munmap(dl_objects[victim].map_base, dl_objects[victim].map_size);
        }
        {
            uint32_t gen = dl_objects[victim].generation;

            memset(&dl_objects[victim], 0, sizeof(dl_objects[victim]));
            dl_objects[victim].generation = gen;
        }
    }
    return 0;
}

char *dlerror(void)
{
    struct dl_err_slot *slot = dl_get_err_slot(false);

    if (slot == NULL || !slot->pending) {
        return NULL;
    }
    slot->pending = false;
    return slot->msg;
}

extern const uint8_t __micros_user_image_start[];
extern const uint8_t __micros_user_image_end[];

int dladdr(const void *restrict addr, Dl_info_t *restrict dlip)
{
    uintptr_t target = (uintptr_t)addr;

    if (dlip == NULL) {
        return 0;
    }
    memset(dlip, 0, sizeof(*dlip));
    if (addr == NULL) {
        return 0;
    }
    for (int i = 0; i < PLIBC_DL_MAX_OBJECTS; ++i) {
        if (dl_objects[i].state == DL_OBJ_LOADED || dl_objects[i].state == DL_OBJ_UNLOADING) {
            uintptr_t base = (uintptr_t)dl_objects[i].map_base;

            if (target >= base && target < base + dl_objects[i].map_size) {
                const char *sname = NULL;
                uintptr_t saddr = 0;

                dlip->dli_fname = dl_objects[i].path;
                dlip->dli_fbase = (void *)dl_objects[i].map_base;
                if (plibc_dl_lookup_addr(
                        dl_objects[i].map_base, &dl_objects[i].plan, &dl_objects[i].dyn,
                        dl_objects[i].load_bias, target, &sname, &saddr
                    )) {
                    dlip->dli_sname = sname;
                    dlip->dli_saddr = (void *)saddr;
                }
                return 1;
            }
        }
    }
    if (dl_host_exports != NULL) {
        for (size_t i = 0; i < dl_host_export_count; ++i) {
            if (dl_host_exports[i].addr == target) {
                dlip->dli_fname = "";
                dlip->dli_fbase = (void *)(uintptr_t)__micros_user_image_start;
                dlip->dli_sname = dl_host_exports[i].name;
                dlip->dli_saddr = (void *)dl_host_exports[i].addr;
                return 1;
            }
        }
    }
    for (size_t i = 0; i < sizeof(dl_libc_exports) / sizeof(dl_libc_exports[0]); ++i) {
        if (dl_libc_exports[i].addr == target) {
            dlip->dli_fname = "";
            dlip->dli_fbase = (void *)(uintptr_t)__micros_user_image_start;
            dlip->dli_sname = dl_libc_exports[i].name;
            dlip->dli_saddr = (void *)dl_libc_exports[i].addr;
            return 1;
        }
    }
    if (target >= (uintptr_t)__micros_user_image_start
        && target < (uintptr_t)__micros_user_image_end) {
        dlip->dli_fname = "";
        dlip->dli_fbase = (void *)(uintptr_t)__micros_user_image_start;
        return 1;
    }
    return 0;
}

/* SVR4/GDB-style debugger rendezvous called once PIE + DT_NEEDED objects are mapped and protected. */
__attribute__((noinline)) void _dl_debug_state(uintptr_t load_bias, uintptr_t entry_addr);
__attribute__((noinline)) void _dl_debug_state(uintptr_t load_bias, uintptr_t entry_addr)
{
#if defined(__riscv) || defined(__x86_64__) || defined(__aarch64__)
    __asm__ volatile("" : "+r"(load_bias), "+r"(entry_addr) :: "memory");
#else
    (void)load_bias;
    (void)entry_addr;
#endif
}

int micros_dl_exec_pie(
    const struct micros_dl_exec_opts *opts,
    int prog_argc,
    char **prog_argv
)
{
    struct dl_load_batch *batch;
    char err[PLIBC_DL_ERR_MAX];
    int root_slot;
    uintptr_t entry_addr;

    if (opts == NULL || (opts->target_path == NULL && opts->target_fd < 0)) {
        (void)fprintf(stderr, "ld.so: missing executable target\n");
        return 127;
    }

    dl_secure_mode = opts->secure_mode || getuid() != geteuid() || getgid() != getegid();
    dl_cli_library_path = dl_secure_mode ? NULL : opts->library_path;

    batch = (struct dl_load_batch *)calloc(1, sizeof(*batch));
    if (batch == NULL) {
        (void)fprintf(stderr, "ld.so: out of memory\n");
        return 127;
    }
    err[0] = '\0';

    root_slot = dl_load_recursive_ex(
        opts->target_path != NULL ? opts->target_path : "<fd>",
        opts->target_fd,
        -1,
        true,
        true,
        true,
        batch,
        err,
        sizeof(err)
    );
    if (root_slot < 0) {
        dl_rollback_batch(batch);
        free(batch);
        (void)fprintf(stderr, "ld.so: %s\n", err[0] != '\0' ? err : "failed to load executable");
        return 127;
    }

    if (!plibc_dl_validate_pie_entry(&dl_objects[root_slot].plan, err, sizeof(err))) {
        dl_rollback_batch(batch);
        free(batch);
        (void)fprintf(stderr, "ld.so: %s\n", err);
        return 126;
    }

    if (opts->verify_only) {
        dl_rollback_batch(batch);
        free(batch);
        return 0;
    }

    /* Relocate every loaded object (main PIE + all DT_NEEDED libraries). */
    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];
        struct dl_resolve_ctx rctx = {.root_slot = root_slot, .self_slot = s};

        if (!plibc_dl_apply_relocations(
                dl_objects[s].map_base,
                &dl_objects[s].plan,
                &dl_objects[s].dyn,
                dl_objects[s].load_bias,
                dl_reloc_resolver,
                &rctx,
                err,
                sizeof(err)
            )) {
            dl_rollback_batch(batch);
            free(batch);
            (void)fprintf(stderr, "ld.so: %s\n", err[0] != '\0' ? err : "relocation failed");
            return 127;
        }
    }

    /* Enforce strict W^X and Full RELRO (PT_GNU_RELRO) on every loaded object. */
    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];

        if (!dl_apply_protections(&dl_objects[s], err, sizeof(err))) {
            dl_rollback_batch(batch);
            free(batch);
            (void)fprintf(stderr, "ld.so: %s\n", err[0] != '\0' ? err : "mprotect failed");
            return 126;
        }
    }

    if (opts->list_only) {
        for (size_t i = 0; i < batch->new_count; ++i) {
            int s = batch->new_slots[i];
            const struct dl_object *o = &dl_objects[s];

            if (s == root_slot) {
                continue;
            }
            const char *label = o->path;
            if (o->dyn.has_soname) {
                const char *sn = plibc_dl_dyn_string(
                    o->map_base, &o->plan, &o->dyn, o->dyn.soname_off
                );
                if (sn != NULL && sn[0] != '\0') {
                    label = sn;
                }
            }
            (void)printf("\t%s => %s (0x%016lx)\n",
                         label, o->path, (unsigned long)o->load_bias);
        }
        (void)printf("\t/lib/ld.so (0x%016lx)\n",
                     (unsigned long)(uintptr_t)__micros_user_image_start);
        (void)printf("\t[pie] %s (0x%016lx)\n",
                     dl_objects[root_slot].path,
                     (unsigned long)dl_objects[root_slot].load_bias);
        dl_rollback_batch(batch);
        free(batch);
        return 0;
    }

#if defined(__riscv)
    __asm__ volatile("fence.i" ::: "memory");
#endif
    /* Irreversibly seal trusted /lib/ld.so bootstrap before any user constructor or main() runs. */
    {
        struct app_pm_result pm_seal_res = {0};
        struct app_vfs_result vfs_seal_res = {0};
        enum app_client_error pm_err = app_pm_sandbox(
            PM_SANDBOX_OP_SEAL_LDSO, 0U, 0U, 0U, NULL, NULL, NULL, &pm_seal_res
        );
        enum app_client_error vfs_err = app_vfs_unveil(
            NULL, NULL, 0U, SANDBOX_UNVEIL_FLAG_SEAL_LDSO, &vfs_seal_res
        );

        if (
            pm_err != APP_CLIENT_OK || pm_seal_res.result != PM_RESULT_OK
            || vfs_err != APP_CLIENT_OK || vfs_seal_res.result != VFS_RESULT_OK
        ) {
            dl_rollback_batch(batch);
            free(batch);
            _exit(126);
        }
    }
    entry_addr = dl_objects[root_slot].load_bias + (uintptr_t)dl_objects[root_slot].plan.entry_vaddr;
    _dl_debug_state(dl_objects[root_slot].load_bias, entry_addr);
    plibc_dlfcn_exit_hook = dl_exit_fini_all;

    for (size_t i = 0; i < batch->new_count; ++i) {
        int s = batch->new_slots[i];

        dl_objects[s].state = DL_OBJ_LOADED;
        dl_objects[s].init_order = ++dl_init_seq;
    }
    dl_assign_bfs_search_order(root_slot, batch);

    /* Run constructors in dependency-first order (leaves -> intermediate -> PIE main). */
    for (size_t i = 0; i < batch->new_count; ++i) {
        dl_run_constructors(&dl_objects[batch->new_slots[i]]);
    }

    free(batch);

    int (*pie_main)(int, char **) = (int (*)(int, char **))entry_addr;
    return pie_main(prog_argc, prog_argv);
}
