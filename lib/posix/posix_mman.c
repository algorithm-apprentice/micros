#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_ipc_core.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "lib/runtime/memory.h"

enum {
    MMN_TRACK_CAPACITY = 24,
};

struct mmn_shared_map {
    uintptr_t base;
    size_t length;
    int64_t file_offset;
    uint32_t pin_id;
    int prot;
    bool writable;
    bool in_use;
};

static struct mmn_shared_map mmn_maps[MMN_TRACK_CAPACITY];
static uint8_t mmn_pin_refs[MICROS_VFS_MAP_PIN_CAPACITY];
static bool mmn_mcl_future;

static void mmn_atfork_child(void)
{
    __atomic_store_n(&mmn_mcl_future, false, __ATOMIC_RELAXED);
}

static uint32_t mmn_translate_prot(int prot, bool *ok)
{
    uint32_t out = 0;

    if ((prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) != 0) {
        *ok = false;
        return 0;
    }
    if ((prot & PROT_READ) != 0) {
        out |= MICROS_VM_PROT_READ;
    }
    if ((prot & PROT_WRITE) != 0) {
        out |= MICROS_VM_PROT_WRITE;
    }
    if ((prot & PROT_EXEC) != 0) {
        out |= MICROS_VM_PROT_EXEC;
    }
    *ok = true;
    return out;
}

static size_t mmn_free_slot_count(void)
{
    size_t count = 0;

    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        if (!mmn_maps[i].in_use) {
            ++count;
        }
    }
    return count;
}

static size_t mmn_prune_splits_needed(uintptr_t start, uintptr_t end)
{
    size_t needed = 0;

    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        if (!mmn_maps[i].in_use) {
            continue;
        }
        uintptr_t e_base = mmn_maps[i].base;
        uintptr_t e_end = e_base + mmn_maps[i].length;

        if (e_base < start && end < e_end) {
            ++needed;
        }
    }
    return needed;
}

static size_t mmn_mprotect_splits_needed(uintptr_t start, uintptr_t end, int new_prot)
{
    size_t needed = 0;

    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        if (!mmn_maps[i].in_use || mmn_maps[i].prot == new_prot) {
            continue;
        }
        uintptr_t e_base = mmn_maps[i].base;
        uintptr_t e_end = e_base + mmn_maps[i].length;

        if (e_end <= start || e_base >= end) {
            continue;
        }
        if (e_base < start) {
            ++needed;
        }
        if (e_end > end) {
            ++needed;
        }
    }
    return needed;
}

static int mmn_alloc_slot(void)
{
    for (int i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        if (!mmn_maps[i].in_use) {
            return i;
        }
    }
    return -1;
}

static void mmn_release_pin(uint32_t pin_id)
{
    struct micros_application_vfs_result res = {0};

    if (pin_id >= MICROS_VFS_MAP_PIN_CAPACITY || mmn_pin_refs[pin_id] == 0) {
        return;
    }
    --mmn_pin_refs[pin_id];
    if (mmn_pin_refs[pin_id] == 0) {
        (void)micros_application_map_unpin(pin_id, &res);
    }
}

static int mmn_flush_entry_range(
    const struct mmn_shared_map *e,
    uintptr_t start,
    uintptr_t end,
    bool do_fsync
)
{
    struct micros_application_vfs_result wres = {0};
    enum micros_application_client_error err;
    uintptr_t e_end = e->base + e->length;
    uintptr_t ov_start = start > e->base ? start : e->base;
    uintptr_t ov_end = end < e_end ? end : e_end;

    if (ov_start >= ov_end || !e->writable) {
        return 0;
    }
    if ((e->prot & PROT_READ) == 0) {
        if (do_fsync) {
            err = micros_application_map_pwrite(
                NULL, e->pin_id, MICROS_VFS_MAP_IO_FSYNC, 0, NULL, 0, &wres
            );
            if (err != MICROS_APPLICATION_CLIENT_OK || wres.result != MICROS_VFS_RESULT_OK) {
                return micros_posix_fail_vfs(err, wres.result);
            }
        }
        return 0;
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    for (uintptr_t va = ov_start; va < ov_end; va += 4096U) {
        int64_t foff = e->file_offset + (int64_t)(va - e->base);
        bool last = (va + 4096U >= ov_end);
        uint32_t pflags = MICROS_VFS_MAP_IO_CLAMP_EOF
            | ((last && do_fsync) ? MICROS_VFS_MAP_IO_FSYNC : 0U);

        err = micros_application_map_pwrite(
            client, e->pin_id, pflags, foff, (const uint8_t *)va, 4096U, &wres
        );
        if (err != MICROS_APPLICATION_CLIENT_OK || wres.result != MICROS_VFS_RESULT_OK) {
            micros_posix_release_client(slot);
            return micros_posix_fail_vfs(err, wres.result);
        }
    }
    micros_posix_release_client(slot);
    return 0;
}

static int mmn_flush_range(uintptr_t start, uintptr_t end, bool do_fsync)
{
    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        if (!mmn_maps[i].in_use) {
            continue;
        }
        if (mmn_flush_entry_range(&mmn_maps[i], start, end, do_fsync) != 0) {
            return -1;
        }
    }
    return 0;
}

static void mmn_flush_all_at_exit(void)
{
    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        if (mmn_maps[i].in_use && mmn_maps[i].writable) {
            (void)mmn_flush_entry_range(
                &mmn_maps[i], mmn_maps[i].base, mmn_maps[i].base + mmn_maps[i].length, false
            );
        }
    }
}

static void mmn_prune_range(uintptr_t start, uintptr_t end)
{
    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        struct mmn_shared_map *e = &mmn_maps[i];

        if (!e->in_use) {
            continue;
        }
        uintptr_t e_base = e->base;
        uintptr_t e_end = e_base + e->length;

        if (e_end <= start || e_base >= end) {
            continue;
        }
        if (e_base < start && end < e_end) {
            int rslot = mmn_alloc_slot();
            if (rslot >= 0) {
                mmn_maps[rslot] = (struct mmn_shared_map){
                    .base = end,
                    .length = e_end - end,
                    .file_offset = e->file_offset + (int64_t)(end - e_base),
                    .pin_id = e->pin_id,
                    .prot = e->prot,
                    .writable = e->writable,
                    .in_use = true,
                };
                ++mmn_pin_refs[e->pin_id];
            }
            e->length = start - e_base;
        } else if (e_base < start) {
            e->length = start - e_base;
        } else if (e_end > end) {
            e->file_offset += (int64_t)(end - e_base);
            e->base = end;
            e->length = e_end - end;
        } else {
            uint32_t pin = e->pin_id;
            e->in_use = false;
            mmn_release_pin(pin);
        }
    }
}

static void mmn_update_prot_range(uintptr_t start, uintptr_t end, int new_prot)
{
    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        struct mmn_shared_map *e = &mmn_maps[i];

        if (!e->in_use || e->prot == new_prot) {
            continue;
        }
        uintptr_t e_base = e->base;
        uintptr_t e_end = e_base + e->length;

        if (e_end <= start || e_base >= end) {
            continue;
        }
        if (e_base < start) {
            int mid = mmn_alloc_slot();
            if (mid < 0) {
                e->prot = new_prot;
                continue;
            }
            mmn_maps[mid] = *e;
            mmn_maps[mid].base = start;
            mmn_maps[mid].length = e_end - start;
            mmn_maps[mid].file_offset = e->file_offset + (int64_t)(start - e_base);
            ++mmn_pin_refs[e->pin_id];
            e->length = start - e_base;
            e = &mmn_maps[mid];
            e_base = start;
        }
        if (e_end > end) {
            int right = mmn_alloc_slot();
            if (right >= 0) {
                mmn_maps[right] = *e;
                mmn_maps[right].base = end;
                mmn_maps[right].length = e_end - end;
                mmn_maps[right].file_offset = e->file_offset + (int64_t)(end - e_base);
                ++mmn_pin_refs[e->pin_id];
                e->length = end - e_base;
            }
        }
        e->prot = new_prot;
    }
}

static int mmn_invalidate_range(uintptr_t start, uintptr_t end)
{
    for (size_t i = 0; i < MMN_TRACK_CAPACITY; ++i) {
        const struct mmn_shared_map *e = &mmn_maps[i];

        if (!e->in_use) {
            continue;
        }
        uintptr_t e_end = e->base + e->length;
        uintptr_t ov_start = start > e->base ? start : e->base;
        uintptr_t ov_end = end < e_end ? end : e_end;

        if (ov_start >= ov_end) {
            continue;
        }
        for (uintptr_t va = ov_start; va < ov_end; va += 4096U) {
            struct micros_application_vfs_result pres = {0};
            enum micros_application_client_error err;
            int64_t foff = e->file_offset + (int64_t)(va - e->base);

            err = micros_application_map_populate(
                e->pin_id, MICROS_VFS_MAP_IO_POPULATE_OVERWRITE, foff, (uint64_t)va, &pres
            );
            if (err != MICROS_APPLICATION_CLIENT_OK || pres.result != MICROS_VFS_RESULT_OK) {
                return micros_posix_fail_vfs(err, pres.result);
            }
        }
    }
    return 0;
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
    bool prot_ok = false;
    uint32_t vm_prot = mmn_translate_prot(prot, &prot_ok);
    bool is_priv;
    bool is_shared;
    bool is_anon;
    bool is_fixed;
    uint32_t vm_flags = 0;
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    size_t aligned;
    size_t fixed_splits = 0;

    if (!prot_ok || length == 0 || offset < 0 || ((uint64_t)offset % 4096U) != 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if ((flags & ~(MAP_PRIVATE | MAP_SHARED | MAP_FIXED | MAP_ANONYMOUS)) != 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    is_priv = (flags & MAP_PRIVATE) != 0;
    is_shared = (flags & MAP_SHARED) != 0;
    is_anon = (flags & MAP_ANONYMOUS) != 0;
    is_fixed = (flags & MAP_FIXED) != 0;
    if (is_priv == is_shared) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (length > SIZE_MAX - 4095U) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    aligned = (length + 4095U) & ~(size_t)4095U;
    if (is_fixed && (addr == NULL || ((uintptr_t)addr % 4096U) != 0)) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (is_fixed) {
        uintptr_t fstart = (uintptr_t)addr;
        if (fstart < MICROS_VM_DYNAMIC_BASE || fstart >= MICROS_VM_DYNAMIC_LIMIT
            || aligned > MICROS_VM_DYNAMIC_LIMIT - fstart) {
            errno = EINVAL;
            return MAP_FAILED;
        }
        fixed_splits = mmn_prune_splits_needed(fstart, fstart + aligned);
        if (mmn_free_slot_count() < fixed_splits + ((!is_anon && is_shared) ? 1U : 0U)) {
            errno = ENOMEM;
            return MAP_FAILED;
        }
    }

    if (is_anon) {
        if (fd != -1 || offset != 0) {
            errno = EINVAL;
            return MAP_FAILED;
        }
        vm_flags = (is_shared ? MICROS_VM_MAP_SHARED : MICROS_VM_MAP_PRIVATE)
            | MICROS_VM_MAP_ANONYMOUS;
        if (is_fixed) {
            vm_flags |= MICROS_VM_MAP_FIXED | MICROS_VM_MAP_FIXED_REPLACE;
            if (mmn_flush_range((uintptr_t)addr, (uintptr_t)addr + aligned, false) != 0) {
                return MAP_FAILED;
            }
        }
        err = micros_application_mmap_backing(
            (uint64_t)(uintptr_t)addr, aligned, vm_prot, vm_flags, 0, 0, &res
        );
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
            (void)micros_posix_fail_vm(err, res.result);
            return MAP_FAILED;
        }
        if (is_fixed) {
            mmn_prune_range((uintptr_t)addr, (uintptr_t)addr + aligned);
        }
        return (void *)(uintptr_t)res.address;
    }

    /* File-backed MAP_PRIVATE or MAP_SHARED. */
    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        errno = EBADF;
        return MAP_FAILED;
    }
    if ((uint64_t)offset > (uint64_t)INT64_MAX - aligned
        || ((uint64_t)offset / 4096U) > UINT32_MAX) {
        errno = EOVERFLOW;
        return MAP_FAILED;
    }
    if (is_shared && mmn_free_slot_count() < fixed_splits + 1U) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    struct micros_application_vfs_result auth_res = {0};
    uint32_t auth_flags = (is_shared ? MICROS_VFS_MAP_IO_AUTH_SHARED : 0U)
        | ((prot & PROT_WRITE) != 0 ? MICROS_VFS_MAP_IO_AUTH_WRITE : 0U)
        | ((prot & PROT_EXEC) != 0 ? MICROS_VFS_MAP_IO_AUTH_EXEC : 0U);

    err = micros_application_map_auth_pin((uint32_t)fd, auth_flags, &auth_res);
    if (err != MICROS_APPLICATION_CLIENT_OK || auth_res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK && auth_res.result == MICROS_VFS_RESULT_NO_SPACE) {
            errno = ENOMEM;
        } else {
            (void)micros_posix_fail_vfs(err, auth_res.result);
        }
        return MAP_FAILED;
    }
    uint32_t pin_id = auth_res.descriptor;
    uint32_t access = auth_res.mode;
    uint64_t file_size = auth_res.count;
    uint64_t backing_key = auth_res.position;

    vm_flags = is_shared ? MICROS_VM_MAP_SHARED : MICROS_VM_MAP_PRIVATE;
    if (is_fixed) {
        vm_flags |= MICROS_VM_MAP_FIXED | MICROS_VM_MAP_FIXED_REPLACE;
        if (mmn_flush_range((uintptr_t)addr, (uintptr_t)addr + aligned, false) != 0) {
            struct micros_application_vfs_result ures = {0};
            (void)micros_application_map_unpin(pin_id, &ures);
            return MAP_FAILED;
        }
    }
    err = micros_application_mmap_backing(
        (uint64_t)(uintptr_t)addr, aligned, vm_prot, vm_flags,
        is_shared ? backing_key : 0, is_shared ? ((uint64_t)offset / 4096U) : 0, &res
    );
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        struct micros_application_vfs_result ures = {0};
        (void)micros_application_map_unpin(pin_id, &ures);
        (void)micros_posix_fail_vm(err, res.result);
        return MAP_FAILED;
    }
    uintptr_t mapped_base = (uintptr_t)res.address;

    if (is_fixed) {
        mmn_prune_range(mapped_base, mapped_base + aligned);
    }

    /* Populate file pages overlapping [offset, file_size) without disturbing fd seek offset.
     * MAP_SHARED pages are populated directly by VFS -> VM (VFS-authenticated authentic bytes). */
    if ((uint64_t)offset < file_size) {
        bool pop_ok = true;
        int pop_errno = ENOMEM;

        if (is_shared) {
            for (size_t off_in_map = 0; off_in_map < aligned; off_in_map += 4096U) {
                uint64_t page_foff = (uint64_t)offset + off_in_map;
                struct micros_application_vfs_result pres = {0};

                if (page_foff >= file_size) {
                    break;
                }
                err = micros_application_map_populate(
                    pin_id, 0, (int64_t)page_foff, (uint64_t)(mapped_base + off_in_map), &pres
                );
                if (err != MICROS_APPLICATION_CLIENT_OK || pres.result != MICROS_VFS_RESULT_OK) {
                    if (err == MICROS_APPLICATION_CLIENT_OK && pres.result == MICROS_VFS_RESULT_NO_SPACE) {
                        pop_errno = ENOMEM;
                    } else {
                        (void)micros_posix_fail_vfs(err, pres.result);
                        pop_errno = errno;
                    }
                    pop_ok = false;
                    break;
                }
            }
        } else {
            int cslot = -1;
            struct micros_application_client *client = micros_posix_acquire_client(&cslot);
            pop_ok = client != NULL;

            for (size_t off_in_map = 0; pop_ok && off_in_map < aligned; off_in_map += 4096U) {
                uint64_t page_foff = (uint64_t)offset + off_in_map;
                struct micros_application_vfs_result rres = {0};
                struct micros_application_vm_result pres = {0};

                if (page_foff >= file_size) {
                    break;
                }
                (void)micros_runtime_memset(client->page, 0, sizeof(client->page));
                err = micros_application_map_pread(client, pin_id, 0, (int64_t)page_foff, 4096U, &rres);
                if (err != MICROS_APPLICATION_CLIENT_OK || rres.result != MICROS_VFS_RESULT_OK) {
                    (void)micros_posix_fail_vfs(err, rres.result);
                    pop_errno = errno;
                    pop_ok = false;
                    break;
                }
                err = micros_application_vm_populate_page(
                    client, (uint64_t)(mapped_base + off_in_map), 0, &pres
                );
                if (err != MICROS_APPLICATION_CLIENT_OK || pres.result != MICROS_VM_USER_RESULT_OK) {
                    (void)micros_posix_fail_vm(err, pres.result);
                    pop_errno = errno;
                    pop_ok = false;
                    break;
                }
            }
            if (client != NULL) {
                (void)micros_runtime_memset(client->page, 0, sizeof(client->page));
                micros_posix_release_client(cslot);
            }
        }
        if (!pop_ok) {
            struct micros_application_vm_result unmap_res = {0};
            struct micros_application_vfs_result ures = {0};
            (void)micros_application_munmap((uint64_t)mapped_base, aligned, &unmap_res);
            (void)micros_application_map_unpin(pin_id, &ures);
            errno = pop_errno;
            return MAP_FAILED;
        }
    }

    if (__atomic_load_n(&mmn_mcl_future, __ATOMIC_ACQUIRE) && prot != PROT_NONE) {
        struct micros_application_vm_result lres = {0};

        err = micros_application_vm_mlock((uint64_t)mapped_base, aligned, &lres);
        if (err != MICROS_APPLICATION_CLIENT_OK || lres.result != MICROS_VM_USER_RESULT_OK) {
            struct micros_application_vm_result unmap_res = {0};
            struct micros_application_vfs_result ures = {0};
            (void)micros_application_munmap((uint64_t)mapped_base, aligned, &unmap_res);
            (void)micros_application_map_unpin(pin_id, &ures);
            if (err == MICROS_APPLICATION_CLIENT_OK
                && (lres.result == MICROS_VM_USER_RESULT_NO_SPACE
                    || lres.result == MICROS_VM_USER_RESULT_NOT_MAPPED)) {
                errno = ENOMEM;
            } else {
                (void)micros_posix_fail_vm(err, lres.result);
            }
            return MAP_FAILED;
        }
    }

    if (is_shared) {
        int mslot = mmn_alloc_slot();
        if (mslot >= 0) {
            mmn_maps[mslot] = (struct mmn_shared_map){
                .base = mapped_base,
                .length = aligned,
                .file_offset = offset,
                .pin_id = pin_id,
                .prot = prot,
                .writable = (access & MICROS_VFS_ACCESS_WRITE) != 0,
                .in_use = true,
            };
            ++mmn_pin_refs[pin_id];
            micros_posix_mman_exit_hook = mmn_flush_all_at_exit;
        } else {
            struct micros_application_vfs_result ures = {0};
            (void)micros_application_map_unpin(pin_id, &ures);
        }
    } else {
        struct micros_application_vfs_result ures = {0};
        (void)micros_application_map_unpin(pin_id, &ures);
    }
    return (void *)mapped_base;
}

int munmap(void *addr, size_t length)
{
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    size_t aligned;
    uintptr_t start;

    if (addr == NULL || ((uintptr_t)addr % 4096U) != 0 || length == 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (length > SIZE_MAX - 4095U) {
        return micros_posix_set_errno(EINVAL);
    }
    aligned = (length + 4095U) & ~(size_t)4095U;
    start = (uintptr_t)addr;
    if (mmn_free_slot_count() < mmn_prune_splits_needed(start, start + aligned)) {
        return micros_posix_set_errno(ENOMEM);
    }
    if (mmn_flush_range(start, start + aligned, false) != 0) {
        return -1;
    }
    err = micros_application_munmap((uint64_t)start, aligned, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        return micros_posix_fail_vm(err, res.result);
    }
    mmn_prune_range(start, start + aligned);
    return 0;
}

int mprotect(void *addr, size_t length, int prot)
{
    bool prot_ok = false;
    uint32_t vm_prot = mmn_translate_prot(prot, &prot_ok);
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    size_t aligned;
    uintptr_t start;

    if (!prot_ok || addr == NULL || ((uintptr_t)addr % 4096U) != 0 || length == 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (length > SIZE_MAX - 4095U) {
        return micros_posix_set_errno(EINVAL);
    }
    aligned = (length + 4095U) & ~(size_t)4095U;
    start = (uintptr_t)addr;
    if (mmn_free_slot_count() < mmn_mprotect_splits_needed(start, start + aligned, prot)) {
        return micros_posix_set_errno(ENOMEM);
    }
    if ((prot & PROT_READ) == 0) {
        if (mmn_flush_range(start, start + aligned, false) != 0) {
            return -1;
        }
    }
    err = micros_application_mprotect((uint64_t)start, aligned, vm_prot, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        return micros_posix_fail_vm(err, res.result);
    }
    mmn_update_prot_range(start, start + aligned, prot);
    if ((prot & PROT_EXEC) != 0) {
        __asm__ volatile("fence.i" ::: "memory");
    }
    return 0;
}

int msync(void *addr, size_t length, int flags)
{
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    size_t aligned;
    uintptr_t start;

    if (addr == NULL || ((uintptr_t)addr % 4096U) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if ((flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) != 0
        || (flags & (MS_ASYNC | MS_SYNC)) == (MS_ASYNC | MS_SYNC)) {
        return micros_posix_set_errno(EINVAL);
    }
    if (length == 0) {
        return 0;
    }
    if (length > SIZE_MAX - 4095U) {
        return micros_posix_set_errno(ENOMEM);
    }
    aligned = (length + 4095U) & ~(size_t)4095U;
    start = (uintptr_t)addr;
    err = micros_application_vm_msync_check((uint64_t)start, aligned, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        return micros_posix_fail_vm(err, res.result);
    }
    if ((flags & (MS_SYNC | MS_ASYNC)) != 0) {
        if (mmn_flush_range(start, start + aligned, (flags & MS_SYNC) != 0) != 0) {
            return -1;
        }
    }
    if ((flags & MS_INVALIDATE) != 0) {
        return mmn_invalidate_range(start, start + aligned);
    }
    return 0;
}

static int mmn_lock_range_common(const void *addr, size_t len, bool do_lock)
{
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    uintptr_t raw;
    uintptr_t start;
    uintptr_t end_raw;
    uintptr_t end;

    if (len == 0U) {
        return 0;
    }
    raw = (uintptr_t)addr;
    if (raw > UINTPTR_MAX - len) {
        return micros_posix_set_errno(ENOMEM);
    }
    start = raw & ~(uintptr_t)4095U;
    end_raw = raw + len;
    if (end_raw > UINTPTR_MAX - 4095U) {
        return micros_posix_set_errno(ENOMEM);
    }
    end = (end_raw + 4095U) & ~(uintptr_t)4095U;
    err = do_lock
        ? micros_application_vm_mlock((uint64_t)start, (uint64_t)(end - start), &res)
        : micros_application_vm_munlock((uint64_t)start, (uint64_t)(end - start), &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        if (
            err == MICROS_APPLICATION_CLIENT_OK
            && (res.result == MICROS_VM_USER_RESULT_NOT_MAPPED
                || res.result == MICROS_VM_USER_RESULT_NO_SPACE
                || res.result == MICROS_VM_USER_RESULT_RANGE)
        ) {
            return micros_posix_set_errno(ENOMEM);
        }
        return micros_posix_fail_vm(err, res.result);
    }
    return 0;
}

int mlock(const void *addr, size_t len)
{
    return mmn_lock_range_common(addr, len, true);
}

int munlock(const void *addr, size_t len)
{
    return mmn_lock_range_common(addr, len, false);
}

int mlockall(int flags)
{
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    uint32_t vm_flags = 0U;

    if (flags == 0 || (flags & ~(MCL_CURRENT | MCL_FUTURE)) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if ((flags & MCL_CURRENT) != 0) {
        vm_flags |= MICROS_VM_MCL_CURRENT;
    }
    if ((flags & MCL_FUTURE) != 0) {
        vm_flags |= MICROS_VM_MCL_FUTURE;
    }
    err = micros_application_vm_mlockall(vm_flags, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VM_USER_RESULT_NO_SPACE) {
            return micros_posix_set_errno(ENOMEM);
        }
        return micros_posix_fail_vm(err, res.result);
    }
    __atomic_store_n(&mmn_mcl_future, (flags & MCL_FUTURE) != 0, __ATOMIC_RELEASE);
    micros_posix_mman_atfork_child_hook = mmn_atfork_child;
    return 0;
}

int munlockall(void)
{
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err = micros_application_vm_munlockall(&res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        return micros_posix_fail_vm(err, res.result);
    }
    __atomic_store_n(&mmn_mcl_future, false, __ATOMIC_RELEASE);
    return 0;
}

int shm_open(const char *name, int oflag, mode_t mode)
{
    char path[64];
    int acc = oflag & O_ACCMODE;
    int rc = micros_posix_ipc_format_path(name, "/.shm_", path, sizeof(path));

    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    if ((oflag & ~(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC)) != 0
        || (acc != O_RDONLY && acc != O_RDWR)) {
        return micros_posix_set_errno(EINVAL);
    }
    return open(path, oflag | O_CLOEXEC | O_NOFOLLOW, mode & (mode_t)0777);
}

int shm_unlink(const char *name)
{
    char path[64];
    int rc = micros_posix_ipc_format_path(name, "/.shm_", path, sizeof(path));

    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    return unlink(path);
}
