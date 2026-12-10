#include "lib/posix/posix_dlfcn_core.h"
#include "lib/posix/posix_internal.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    MICROS_DL_MAX_OBJECTS = 16,
    MICROS_DL_MAX_ERR_SLOTS = PTHREAD_THREADS_MAX,
    MICROS_DL_PATH_MAX = 256,
    MICROS_DL_ERR_MAX = 128,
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
    bool ctors_ran;
    dev_t dev;
    ino_t ino;
    uint8_t *map_base;
    size_t map_size;
    uintptr_t load_bias;
    struct micros_dl_image_plan plan;
    struct micros_dl_dynamic_info dyn;
    int deps[MICROS_DL_MAX_NEEDED];
    size_t dep_count;
    char dir[MICROS_DL_PATH_MAX];
    char path[MICROS_DL_PATH_MAX];
};

struct dl_err_slot {
    uint64_t thread_key;
    bool used;
    bool pending;
    char msg[MICROS_DL_ERR_MAX];
};

struct dl_load_batch {
    int new_slots[MICROS_DL_MAX_OBJECTS];
    size_t new_count;
    int bumped_slots[MICROS_DL_MAX_OBJECTS];
    size_t bumped_count;
    bool prev_global[MICROS_DL_MAX_OBJECTS];
    bool had_prev_global[MICROS_DL_MAX_OBJECTS];
};

struct dl_resolve_ctx {
    int root_slot;
    int self_slot;
};

#define DL_MAIN_HANDLE ((void *)(uintptr_t)0x20U)

static struct dl_object dl_objects[MICROS_DL_MAX_OBJECTS];
static struct dl_err_slot *dl_err_slots;
static uint32_t dl_init_seq = 0;
static uint32_t dl_search_seq = 0;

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
    {"dlclose", (uintptr_t)dlclose},
    {"dlerror", (uintptr_t)dlerror},
    {"dladdr", (uintptr_t)dladdr},
};

static uintptr_t dl_lookup_libc_export(const char *name, bool *found_out)
{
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
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->thread_key_hook != NULL) {
        return micros_posix_pthread_hooks->thread_key_hook();
    }
    return 0;
}

static struct dl_err_slot *dl_get_err_slot(bool create)
{
    uint64_t key = dl_thread_key();
    struct dl_err_slot *free_slot = NULL;
    struct dl_err_slot *reclaim_slot = NULL;

    struct dl_err_slot *slots = __atomic_load_n(&dl_err_slots, __ATOMIC_ACQUIRE);

    if (slots == NULL) {
        struct dl_err_slot *fresh;
        struct dl_err_slot *expected = NULL;

        if (!create) {
            return NULL;
        }
        fresh = (struct dl_err_slot *)calloc(
            MICROS_DL_MAX_ERR_SLOTS, sizeof(*fresh)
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
    for (size_t i = 0; i < MICROS_DL_MAX_ERR_SLOTS; ++i) {
        if (slots[i].used && slots[i].thread_key == key) {
            return &slots[i];
        }
        if (!slots[i].used && free_slot == NULL) {
            free_slot = &slots[i];
        } else if (slots[i].used && !slots[i].pending && reclaim_slot == NULL) {
            reclaim_slot = &slots[i];
        }
    }
    if (!create) {
        return NULL;
    }
    if (free_slot == NULL) {
        free_slot = reclaim_slot != NULL ? reclaim_slot : &slots[0];
    }
    free_slot->used = true;
    free_slot->thread_key = key;
    free_slot->pending = false;
    free_slot->msg[0] = '\0';
    return free_slot;
}

static void dl_set_error(const char *msg)
{
    struct dl_err_slot *slot = dl_get_err_slot(true);
    size_t len;

    if (slot == NULL || msg == NULL) {
        return;
    }
    len = strlen(msg);
    if (len >= MICROS_DL_ERR_MAX) {
        len = MICROS_DL_ERR_MAX - 1U;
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
    if (slot < 0 || slot >= MICROS_DL_MAX_OBJECTS) {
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

    if ((prot & MICROS_DL_PROT_READ) != 0) {
        out |= PROT_READ;
    }
    if ((prot & MICROS_DL_PROT_WRITE) != 0) {
        out |= PROT_WRITE;
    }
    if ((prot & MICROS_DL_PROT_EXEC) != 0) {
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

static int dl_try_open_colon_list(const char *list, const char *name, char *resolved, size_t cap)
{
    const char *p = list;

    if (p == NULL || *p == '\0') {
        return -1;
    }
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t len = colon != NULL ? (size_t)(colon - p) : strlen(p);
        int fd = dl_try_open_in_dir(p, len, name, resolved, cap);

        if (fd >= 0) {
            return fd;
        }
        if (colon == NULL) {
            return -1;
        }
        p = colon + 1;
    }
}

static int dl_open_library_file(const char *file, int loader_slot, char *resolved, size_t cap)
{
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
            const char *rp = micros_dl_dyn_string(
                loader->map_base, &loader->plan, &loader->dyn, loader->dyn.rpath_off
            );
            int fd = dl_try_open_colon_list(rp, file, resolved, cap);

            if (fd >= 0) {
                return fd;
            }
        }
    }

    {
        int fd = dl_try_open_colon_list(getenv("LD_LIBRARY_PATH"), file, resolved, cap);

        if (fd >= 0) {
            return fd;
        }
    }

    if (loader_slot >= 0) {
        const struct dl_object *loader = &dl_objects[loader_slot];

        if (loader->dyn.has_runpath) {
            const char *rp = micros_dl_dyn_string(
                loader->map_base, &loader->plan, &loader->dyn, loader->dyn.runpath_off
            );
            int fd = dl_try_open_colon_list(rp, file, resolved, cap);

            if (fd >= 0) {
                return fd;
            }
        }
        if (loader->dir[0] != '\0') {
            int fd = dl_try_open_in_dir(loader->dir, strlen(loader->dir), file, resolved, cap);

            if (fd >= 0) {
                return fd;
            }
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
    int order_slots[MICROS_DL_MAX_OBJECTS];
    size_t count = 0;

    for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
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

        if (micros_dl_lookup_symbol(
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
    int queue[MICROS_DL_MAX_OBJECTS];
    bool visited[MICROS_DL_MAX_OBJECTS];
    size_t head = 0;
    size_t tail = 0;

    if (root_slot < 0 || root_slot >= MICROS_DL_MAX_OBJECTS) {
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
            if (micros_dl_lookup_symbol(
                    o->map_base, &o->plan, &o->dyn, o->load_bias, name, addr_out, size_out, NULL
                )) {
                return true;
            }
        }
        for (size_t i = 0; i < o->dep_count; ++i) {
            int d = o->deps[i];

            if (d >= 0 && d < MICROS_DL_MAX_OBJECTS && !visited[d]) {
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
    int queue[MICROS_DL_MAX_OBJECTS];
    bool visited[MICROS_DL_MAX_OBJECTS];
    size_t head = 0;
    size_t tail = 0;

    if (root_slot < 0 || root_slot >= MICROS_DL_MAX_OBJECTS) {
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

            if (d >= 0 && d < MICROS_DL_MAX_OBJECTS && !visited[d]) {
                visited[d] = true;
                queue[tail++] = d;
            }
        }
    }
}

/* Read entire regular file directly via VFS client to avoid POSIX read() cancellation points. */
static uint8_t *dl_read_entire_fd(int fd, size_t *size_out, char *err, size_t err_cap)
{
    struct stat st;
    uint8_t *buf;
    size_t total = 0;
    size_t fsz;

    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        snprintf(err, err_cap, "not a regular ELF file");
        return NULL;
    }
    if ((uint64_t)st.st_size > (uint64_t)MICROS_DL_MAX_IMAGE_SIZE) {
        snprintf(err, err_cap, "shared object file exceeds 4 MiB limit");
        return NULL;
    }
    fsz = (size_t)st.st_size;
    buf = (uint8_t *)malloc(fsz);
    if (buf == NULL) {
        snprintf(err, err_cap, "out of memory reading shared object");
        return NULL;
    }
    while (total < fsz) {
        struct micros_application_vfs_result res = {0};
        struct micros_application_client *client;
        enum micros_application_client_error cerr;
        size_t chunk = fsz - total;
        int cslot = -1;

        if (chunk > MICROS_VFS_TRANSFER_MAX) {
            chunk = MICROS_VFS_TRANSFER_MAX;
        }
        client = micros_posix_acquire_client(&cslot);
        if (client == NULL) {
            free(buf);
            snprintf(err, err_cap, "VFS client unavailable reading shared object");
            return NULL;
        }
        cerr = micros_application_read(client, (uint32_t)fd, chunk, &res);
        if (cerr == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_OK) {
            if (res.count > 0) {
                memcpy(buf + total, client->page, res.count);
                total += (size_t)res.count;
            }
            micros_posix_release_client(cslot);
            if (res.count == 0) {
                break;
            }
            continue;
        }
        micros_posix_release_client(cslot);
        if (cerr == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_INTERRUPTED) {
            continue;
        }
        free(buf);
        snprintf(err, err_cap, "I/O error reading shared object");
        return NULL;
    }
    if (total != fsz) {
        free(buf);
        snprintf(err, err_cap, "short read on shared object");
        return NULL;
    }
    *size_out = fsz;
    return buf;
}

static int dl_load_recursive(
    const char *file,
    int loader_slot,
    bool make_global,
    bool is_top_level,
    struct dl_load_batch *batch,
    char *err,
    size_t err_cap
)
{
    char *resolved = (char *)malloc(MICROS_DL_PATH_MAX);
    struct stat st;
    int fd;
    uint8_t *file_bytes = NULL;
    size_t file_size = 0;
    int slot = -1;
    struct dl_object *obj;
    void *mapped;

    if (resolved == NULL) {
        snprintf(err, err_cap, "out of memory");
        return -1;
    }
    fd = dl_open_library_file(file, loader_slot, resolved, MICROS_DL_PATH_MAX);
    if (fd < 0) {
        free(resolved);
        snprintf(err, err_cap, "cannot open shared object: %s", file);
        return -1;
    }
    if (fstat(fd, &st) != 0) {
        (void)close(fd);
        free(resolved);
        snprintf(err, err_cap, "cannot stat shared object");
        return -1;
    }

    /* Deduplicate by (st_dev, st_ino). */
    for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
        if (
            (dl_objects[i].state == DL_OBJ_LOADED || dl_objects[i].state == DL_OBJ_LOADING)
            && dl_objects[i].dev == st.st_dev
            && dl_objects[i].ino == st.st_ino
        ) {
            (void)close(fd);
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

    for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
        if (dl_objects[i].state == DL_OBJ_FREE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        (void)close(fd);
        free(resolved);
        snprintf(err, err_cap, "maximum loaded shared object limit reached");
        return -1;
    }

    file_bytes = dl_read_entire_fd(fd, &file_size, err, err_cap);
    (void)close(fd);
    if (file_bytes == NULL) {
        free(resolved);
        return -1;
    }

    obj = &dl_objects[slot];
    {
        uint32_t next_gen = obj->generation + 1U;

        if (next_gen == 0) {
            next_gen = 1U;
        }
        memset(obj, 0, sizeof(*obj));
        obj->generation = next_gen;
    }

    if (!micros_dl_parse_elf(file_bytes, file_size, &obj->plan, err, err_cap)) {
        free(file_bytes);
        free(resolved);
        return -1;
    }
    mapped = mmap(
        NULL, (size_t)obj->plan.map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
    );
    if (mapped == MAP_FAILED) {
        free(file_bytes);
        free(resolved);
        snprintf(err, err_cap, "mmap failed for shared object");
        return -1;
    }
    if (!micros_dl_load_segments(
            file_bytes, file_size, &obj->plan, (uint8_t *)mapped, (size_t)obj->plan.map_size, err, err_cap
        )) {
        (void)munmap(mapped, (size_t)obj->plan.map_size);
        free(file_bytes);
        free(resolved);
        return -1;
    }
    free(file_bytes);

    if (!micros_dl_parse_dynamic((const uint8_t *)mapped, &obj->plan, &obj->dyn, err, err_cap)) {
        (void)munmap(mapped, (size_t)obj->plan.map_size);
        free(resolved);
        return -1;
    }

    obj->state = DL_OBJ_LOADING;
    obj->refcount = is_top_level ? 1U : 0U;
    obj->global = make_global;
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
        const char *dep_name = micros_dl_dyn_string(
            obj->map_base, &obj->plan, &obj->dyn, obj->dyn.needed_offs[i]
        );
        int dep_slot;

        if (dep_name == NULL || dep_name[0] == '\0') {
            snprintf(err, err_cap, "invalid DT_NEEDED string");
            goto fail_self;
        }
        dep_slot = dl_load_recursive(dep_name, slot, make_global, false, batch, err, err_cap);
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
    for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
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
    bool in_batch[MICROS_DL_MAX_OBJECTS];
    bool visited[MICROS_DL_MAX_OBJECTS];
    int queue[MICROS_DL_MAX_OBJECTS];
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

            if (d >= 0 && d < MICROS_DL_MAX_OBJECTS && !visited[d]) {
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

        for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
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
    struct micros_dl_protect_run *runs = (struct micros_dl_protect_run *)malloc(
        sizeof(*runs) * MICROS_DL_MAX_PROTECT_RUNS
    );
    size_t run_count = 0;

    if (runs == NULL) {
        snprintf(err, err_cap, "out of memory for protection plan");
        return false;
    }
    if (!micros_dl_build_protect_plan(
            &obj->plan, runs, MICROS_DL_MAX_PROTECT_RUNS, &run_count, err, err_cap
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
    char err[MICROS_DL_ERR_MAX];
    int root_slot;

    if (unknown_bits != 0 || bind_bits == 0 || bind_bits == (RTLD_LAZY | RTLD_NOW)) {
        dl_set_error("invalid dlopen mode");
        return NULL;
    }
    if (file == NULL) {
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

    root_slot = dl_load_recursive(file, -1, make_global, true, batch, err, sizeof(err));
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

        if (!micros_dl_apply_relocations(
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
        micros_posix_dlfcn_exit_hook = dl_exit_fini_all;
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

        for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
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

static void dl_mark_reachable(bool reachable[MICROS_DL_MAX_OBJECTS])
{
    int queue[MICROS_DL_MAX_OBJECTS];
    size_t head = 0;
    size_t tail = 0;

    memset(reachable, 0, sizeof(bool) * MICROS_DL_MAX_OBJECTS);
    for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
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

            if (dep >= 0 && dep < MICROS_DL_MAX_OBJECTS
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
    if (dl_objects[slot].refcount > 0) {
        --dl_objects[slot].refcount;
    }

    /* Iteratively unload unreachable objects in reverse init_order (handles cycles & re-entrancy). */
    for (;;) {
        bool reachable[MICROS_DL_MAX_OBJECTS];
        int victim = -1;
        uint32_t highest_init = 0;

        dl_mark_reachable(reachable);
        for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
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
    for (int i = 0; i < MICROS_DL_MAX_OBJECTS; ++i) {
        if (dl_objects[i].state == DL_OBJ_LOADED || dl_objects[i].state == DL_OBJ_UNLOADING) {
            uintptr_t base = (uintptr_t)dl_objects[i].map_base;

            if (target >= base && target < base + dl_objects[i].map_size) {
                const char *sname = NULL;
                uintptr_t saddr = 0;

                dlip->dli_fname = dl_objects[i].path;
                dlip->dli_fbase = (void *)dl_objects[i].map_base;
                if (micros_dl_lookup_addr(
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
