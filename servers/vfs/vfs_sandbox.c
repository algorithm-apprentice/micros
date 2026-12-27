#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

static bool sb_mem_eq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static size_t sb_strnlen(const char *s, size_t max)
{
    size_t n = 0;

    while (n < max && s[n] != '\0') {
        ++n;
    }
    return n;
}

void vfs_sandbox_init_process(struct vfs_state *state, size_t process_slot)
{
    if (state == NULL || process_slot >= VFS_PROCESS_CAPACITY) {
        return;
    }
    vfs_sandbox_clear_process(state, process_slot);
}

static void clear_process_unveil_entries(struct vfs_state *state, size_t process_slot)
{
    for (size_t i = 0; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        if (state->unveil_pool[i].in_use != 0U && state->unveil_pool[i].owner_slot == (uint16_t)process_slot) {
            vfs_zero_bytes(&state->unveil_pool[i], sizeof(state->unveil_pool[i]));
            if (state->unveil_used_count > 0U) {
                --state->unveil_used_count;
            }
        }
    }
    state->sandbox[process_slot].unveil_count = 0U;
}

void vfs_sandbox_clear_process(struct vfs_state *state, size_t process_slot)
{
    if (state == NULL || process_slot >= VFS_PROCESS_CAPACITY) {
        return;
    }
    clear_process_unveil_entries(state, process_slot);
    vfs_zero_bytes(&state->sandbox[process_slot], sizeof(state->sandbox[process_slot]));
}

bool vfs_sandbox_can_fork(const struct vfs_state *state, size_t parent_slot)
{
    uint16_t need;

    if (state == NULL || parent_slot >= VFS_PROCESS_CAPACITY) {
        return false;
    }
    need = state->sandbox[parent_slot].unveil_count;
    return (uint32_t)state->unveil_used_count + (uint32_t)need <= VFS_UNVEIL_ENTRY_CAPACITY;
}

static bool clone_unveil_entries(
    struct vfs_state *state,
    size_t dst_slot,
    size_t src_slot
)
{
    uint16_t copied = 0U;

    if (!vfs_sandbox_can_fork(state, src_slot)) {
        return false;
    }
    for (size_t i = 0; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        if (state->unveil_pool[i].in_use == 0U || state->unveil_pool[i].owner_slot != (uint16_t)src_slot) {
            continue;
        }
        size_t free_idx = VFS_UNVEIL_ENTRY_CAPACITY;
        for (size_t j = 0; j < VFS_UNVEIL_ENTRY_CAPACITY; ++j) {
            if (state->unveil_pool[j].in_use == 0U) {
                free_idx = j;
                break;
            }
        }
        if (free_idx >= VFS_UNVEIL_ENTRY_CAPACITY) {
            clear_process_unveil_entries(state, dst_slot);
            return false;
        }
        vfs_copy_bytes(
            &state->unveil_pool[free_idx], &state->unveil_pool[i], sizeof(state->unveil_pool[free_idx])
        );
        state->unveil_pool[free_idx].owner_slot = (uint16_t)dst_slot;
        ++state->unveil_used_count;
        ++copied;
    }
    state->sandbox[dst_slot].unveil_count = copied;
    return true;
}

void vfs_sandbox_fork_process(
    struct vfs_state *state,
    size_t child_slot,
    size_t parent_slot
)
{
    if (state == NULL || child_slot >= VFS_PROCESS_CAPACITY
        || parent_slot >= VFS_PROCESS_CAPACITY) {
        return;
    }
    vfs_sandbox_clear_process(state, child_slot);
    state->sandbox[child_slot] = state->sandbox[parent_slot];
    state->sandbox[child_slot].flags &= ~SANDBOX_FLAG_LDSO_BOOTSTRAP;
    state->sandbox[child_slot].kill_pending = 0U;
    state->sandbox[child_slot].killed = 0U;
    state->sandbox[child_slot].unveil_count = 0U;
    (void)clone_unveil_entries(state, child_slot, parent_slot);
}

void vfs_sandbox_on_exec(
    struct vfs_state *state,
    size_t process_slot,
    bool ldso_bootstrap
)
{
    struct vfs_sandbox_state *sb;

    if (state == NULL || process_slot >= VFS_PROCESS_CAPACITY) {
        return;
    }
    sb = &state->sandbox[process_slot];
    sb->kill_pending = 0U;
    sb->killed = 0U;
    sb->flags &= ~SANDBOX_FLAG_LDSO_BOOTSTRAP;
    if ((sb->flags & SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U) {
        sb->flags |= SANDBOX_FLAG_PLEDGE_ACTIVE;
        sb->promises = sb->exec_promises;
    }
    if ((sb->flags & SANDBOX_FLAG_UNVEIL_PERSIST_EXEC) == 0U) {
        clear_process_unveil_entries(state, process_slot);
        sb->flags &= ~(SANDBOX_FLAG_UNVEIL_ACTIVE | SANDBOX_FLAG_UNVEIL_LOCKED);
    }
    if (
        ldso_bootstrap
        && (sb->flags & (SANDBOX_FLAG_PLEDGE_ACTIVE | SANDBOX_FLAG_UNVEIL_ACTIVE)) != 0U
    ) {
        sb->flags |= SANDBOX_FLAG_LDSO_BOOTSTRAP;
    }
}

bool vfs_sandbox_copy_for_spawn(
    struct vfs_state *state,
    size_t child_slot,
    size_t parent_slot,
    bool ldso_bootstrap
)
{
    const struct vfs_sandbox_state *psb;
    struct vfs_sandbox_state *csb;

    if (state == NULL || child_slot >= VFS_PROCESS_CAPACITY
        || parent_slot >= VFS_PROCESS_CAPACITY) {
        return false;
    }
    vfs_sandbox_clear_process(state, child_slot);
    psb = &state->sandbox[parent_slot];
    csb = &state->sandbox[child_slot];
    csb->flags = psb->flags & (SANDBOX_FLAG_NO_NEW_PRIVS
                               | SANDBOX_FLAG_PLEDGE_ACTIVE
                               | SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE);
    csb->promises = psb->promises;
    csb->exec_promises = psb->exec_promises;
    if ((csb->flags & SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U) {
        csb->flags |= SANDBOX_FLAG_PLEDGE_ACTIVE;
        csb->promises = csb->exec_promises;
    }
    if ((psb->flags & SANDBOX_FLAG_UNVEIL_PERSIST_EXEC) != 0U) {
        if (!clone_unveil_entries(state, child_slot, parent_slot)) {
            vfs_sandbox_clear_process(state, child_slot);
            return false;
        }
        csb->flags |= psb->flags & (SANDBOX_FLAG_UNVEIL_ACTIVE
                                    | SANDBOX_FLAG_UNVEIL_LOCKED
                                    | SANDBOX_FLAG_UNVEIL_PERSIST_EXEC);
    }
    if (
        ldso_bootstrap
        && (csb->flags & (SANDBOX_FLAG_PLEDGE_ACTIVE | SANDBOX_FLAG_UNVEIL_ACTIVE)) != 0U
    ) {
        csb->flags |= SANDBOX_FLAG_LDSO_BOOTSTRAP;
    }
    return true;
}

bool vfs_sandbox_blocks_setid(const struct vfs_state *state, size_t process_slot)
{
    uint32_t f;

    if (state == NULL || process_slot >= VFS_PROCESS_CAPACITY) {
        return false;
    }
    f = state->sandbox[process_slot].flags;
    return (f & (SANDBOX_FLAG_NO_NEW_PRIVS
                 | SANDBOX_FLAG_PLEDGE_ACTIVE
                 | SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE
                 | SANDBOX_FLAG_UNVEIL_PERSIST_EXEC)) != 0U;
}

bool vfs_sandbox_unveil_is_active(const struct vfs_state *state, size_t process_slot)
{
    if (state == NULL || process_slot >= VFS_PROCESS_CAPACITY) {
        return false;
    }
    return (state->sandbox[process_slot].flags & SANDBOX_FLAG_UNVEIL_ACTIVE) != 0U;
}

bool vfs_sandbox_validate_state(const struct vfs_state *state)
{
    uint16_t counted_per_proc[VFS_PROCESS_CAPACITY];
    uint16_t total = 0U;

    vfs_zero_bytes(counted_per_proc, sizeof(counted_per_proc));
    for (size_t i = 0; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        const struct vfs_unveil_entry *e = &state->unveil_pool[i];

        if (e->in_use == 0U) {
            if (!vfs_bytes_are_zero(e, sizeof(*e))) {
                return false;
            }
            continue;
        }
        if (
            e->in_use != 1U
            || e->owner_slot >= VFS_PROCESS_CAPACITY
            || state->processes[e->owner_slot].state != VFS_PROCESS_ACTIVE
            || e->kind < VFS_UNVEIL_KIND_DIR_NODE
            || e->kind > VFS_UNVEIL_KIND_VIRTUAL_PREFIX
            || (e->perms & ~SANDBOX_UNVEIL_MASK) != 0U
            || e->name_len >= VFS_UNVEIL_NAME_CAP
        ) {
            return false;
        }
        ++counted_per_proc[e->owner_slot];
        ++total;
    }
    if (total != state->unveil_used_count) {
        return false;
    }
    for (size_t p = 0; p < VFS_PROCESS_CAPACITY; ++p) {
        const struct vfs_sandbox_state *sb = &state->sandbox[p];

        if (state->processes[p].state == VFS_PROCESS_FREE) {
            if (!vfs_bytes_are_zero(sb, sizeof(*sb)) || counted_per_proc[p] != 0U) {
                return false;
            }
            continue;
        }
        if (
            (sb->flags & ~SANDBOX_FLAG_DEFINED_MASK) != 0U
            || (sb->promises & ~SANDBOX_PLEDGE_DEFINED_MASK) != 0U
            || (sb->exec_promises & ~SANDBOX_PLEDGE_DEFINED_MASK) != 0U
            || sb->kill_pending > 1U
            || sb->killed > 1U
            || sb->unveil_count != counted_per_proc[p]
            || sb->unveil_count > VFS_UNVEIL_PER_PROC_MAX
        ) {
            return false;
        }
    }
    return true;
}

enum vfs_result vfs_sandbox_trigger_pledge_violation(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io
)
{
    struct vfs_sandbox_state *sb = &state->sandbox[process_slot];

    if ((sb->promises & SANDBOX_PLEDGE_ERROR) != 0U) {
        return VFS_RESULT_PERM;
    }
    sb->killed = 1U;
    sb->kill_pending = 1U;
    if (io != NULL && io->notify_pm != NULL) {
        (void)io->notify_pm(io->context, VFS_PM_EVENT_SANDBOX);
    }
    return VFS_RESULT_SANDBOX;
}

static bool socket_domain_for_fd(
    const struct vfs_state *state,
    size_t process_slot,
    uint32_t fd,
    uint8_t *domain_out
)
{
    uint16_t file_ref;
    const struct vfs_open_file *of;

    if (fd >= VFS_DESCRIPTOR_CAPACITY) {
        return false;
    }
    file_ref = state->processes[process_slot].descriptors[fd];
    if (file_ref == 0U || file_ref > VFS_OPEN_FILE_CAPACITY) {
        return false;
    }
    of = &state->open_files[file_ref - 1U];
    if (of->state != VFS_OPEN_FILE_ACTIVE || of->kind != VFS_OBJECT_SOCKET
        || of->socket == 0U || of->socket > VFS_SOCKET_CAPACITY) {
        return false;
    }
    *domain_out = state->sockets[of->socket - 1U].domain;
    return true;
}

bool vfs_sandbox_check_request(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_sandbox_state *sb = &state->sandbox[process_slot];
    uint32_t need = 0U;
    bool tmppath_fallback = false;
    bool vminfo_fallback = false;
    uint8_t unveil_req = 0U;

    state->active_unveil_req = 0U;
    state->active_sandbox_flags = 0U;

    if (sb->killed != 0U) {
        vfs_prepare_result(request, VFS_RESULT_SANDBOX, action);
        return false;
    }

    switch (request->type) {
    case VFS_MESSAGE_OPEN:
        if ((request->open_flags & VFS_OPEN_CREATE) != 0U) {
            need |= SANDBOX_PLEDGE_CPATH;
            unveil_req |= SANDBOX_UNVEIL_CREATE;
        }
        if ((request->open_flags & (VFS_OPEN_WRITE | VFS_OPEN_TRUNC)) != 0U) {
            need |= SANDBOX_PLEDGE_WPATH;
            unveil_req |= SANDBOX_UNVEIL_WRITE;
        }
        if ((request->open_flags & VFS_OPEN_EXEC) != 0U) {
            need |= SANDBOX_PLEDGE_RPATH;
            unveil_req |= SANDBOX_UNVEIL_EXEC;
        }
        if ((request->open_flags & VFS_OPEN_READ) != 0U || unveil_req == 0U) {
            need |= SANDBOX_PLEDGE_RPATH;
            unveil_req |= SANDBOX_UNVEIL_READ;
        }
        tmppath_fallback = true;
        if (need == SANDBOX_PLEDGE_RPATH && unveil_req == SANDBOX_UNVEIL_READ) {
            vminfo_fallback = true;
        }
        break;
    case VFS_MESSAGE_STAT:
    case VFS_MESSAGE_ACCESS:
    case VFS_MESSAGE_READLINK:
        need = SANDBOX_PLEDGE_RPATH;
        tmppath_fallback = true;
        unveil_req = SANDBOX_UNVEIL_READ;
        break;
    case VFS_MESSAGE_CHDIR:
    case VFS_MESSAGE_STATVFS:
        need = SANDBOX_PLEDGE_RPATH;
        unveil_req = SANDBOX_UNVEIL_READ;
        break;
    case VFS_MESSAGE_MKDIR:
    case VFS_MESSAGE_UNLINK:
    case VFS_MESSAGE_RMDIR:
    case VFS_MESSAGE_RENAME:
        need = SANDBOX_PLEDGE_CPATH;
        tmppath_fallback = true;
        unveil_req = SANDBOX_UNVEIL_CREATE;
        break;
    case VFS_MESSAGE_LINK:
    case VFS_MESSAGE_SYMLINK:
        need = SANDBOX_PLEDGE_CPATH;
        unveil_req = SANDBOX_UNVEIL_CREATE;
        break;
    case VFS_MESSAGE_MKFIFO:
        need = SANDBOX_PLEDGE_DPATH;
        unveil_req = SANDBOX_UNVEIL_CREATE;
        break;
    case VFS_MESSAGE_TRUNCATE:
        need = SANDBOX_PLEDGE_WPATH;
        tmppath_fallback = true;
        unveil_req = SANDBOX_UNVEIL_WRITE;
        break;
    case VFS_MESSAGE_CHMOD:
    case VFS_MESSAGE_CHOWN:
    case VFS_MESSAGE_UTIMENS:
        need = SANDBOX_PLEDGE_FATTR;
        unveil_req = SANDBOX_UNVEIL_WRITE;
        break;
    case VFS_MESSAGE_FCHMOD:
    case VFS_MESSAGE_FCHOWN:
    case VFS_MESSAGE_FUTIMENS:
        need = SANDBOX_PLEDGE_FATTR;
        break;
    case VFS_MESSAGE_FLOCK:
        need = SANDBOX_PLEDGE_FLOCK;
        break;
    case VFS_MESSAGE_FCNTL:
        need = SANDBOX_PLEDGE_STDIO;
        break;
    case VFS_MESSAGE_TTY_IOCTL:
        if (request->command == VFS_TTY_IOCTL_VT_ACTIVATE
            || request->command == VFS_TTY_IOCTL_FB_PUT_VAR) {
            need = SANDBOX_PLEDGE_ADMIN;
        } else {
            need = SANDBOX_PLEDGE_TTY;
        }
        break;
    case VFS_MESSAGE_CHROOT:
    case VFS_MESSAGE_MOUNT:
    case VFS_MESSAGE_UMOUNT:
    case VFS_MESSAGE_SWAPON:
    case VFS_MESSAGE_SWAPOFF:
    case VFS_MESSAGE_BLKCTL:
        need = SANDBOX_PLEDGE_ADMIN;
        unveil_req = SANDBOX_UNVEIL_READ;
        break;
    case VFS_MESSAGE_SYNC:
        need = SANDBOX_PLEDGE_ADMIN;
        break;
    case VFS_MESSAGE_SOCKET:
        if (request->command == VFS_SOCKET_CREATE) {
            uint32_t stype = request->argument & VFS_SOCK_TYPE_MASK;

            if (stype == VFS_SOCK_RAW) {
                need = SANDBOX_PLEDGE_ADMIN;
            } else if (request->descriptor == VFS_AF_UNIX) {
                need = SANDBOX_PLEDGE_UNIX;
            } else {
                need = SANDBOX_PLEDGE_INET;
            }
        } else if (request->command == VFS_SOCKET_PAIR) {
            need = request->descriptor == VFS_AF_UNIX
                ? SANDBOX_PLEDGE_STDIO : SANDBOX_PLEDGE_INET;
        } else if (
            request->command == VFS_SOCKET_BIND
            || request->command == VFS_SOCKET_LISTEN
            || request->command == VFS_SOCKET_ACCEPT
            || request->command == VFS_SOCKET_CONNECT
            || request->command == VFS_SOCKET_SETSOCKOPT
        ) {
            uint8_t dom = 0U;

            if (socket_domain_for_fd(state, process_slot, request->descriptor, &dom)) {
                need = dom == VFS_AF_UNIX ? SANDBOX_PLEDGE_UNIX : SANDBOX_PLEDGE_INET;
                if (dom == VFS_AF_UNIX) {
                    if (request->command == VFS_SOCKET_BIND) {
                        unveil_req = SANDBOX_UNVEIL_CREATE | SANDBOX_UNVEIL_WRITE;
                    } else if (request->command == VFS_SOCKET_CONNECT) {
                        unveil_req = SANDBOX_UNVEIL_READ | SANDBOX_UNVEIL_WRITE;
                    }
                }
            } else {
                need = SANDBOX_PLEDGE_STDIO;
            }
        } else {
            uint8_t dom = 0U;

            need = SANDBOX_PLEDGE_STDIO;
            if (request->command == VFS_SOCKET_SEND
                && socket_domain_for_fd(state, process_slot, request->descriptor, &dom)
                && dom == VFS_AF_UNIX) {
                unveil_req = SANDBOX_UNVEIL_READ | SANDBOX_UNVEIL_WRITE;
            }
        }
        break;
    case VFS_MESSAGE_UNVEIL:
        if (request->command == SANDBOX_UNVEIL_FLAG_SEAL_LDSO) {
            return true;
        }
        need = SANDBOX_PLEDGE_STDIO;
        break;
    default:
        need = SANDBOX_PLEDGE_STDIO;
        break;
    }

    state->active_unveil_req = unveil_req;

    /* Trusted /lib/ld.so bootstrap before user constructors/entry: allow pure
     * read-only open/stat of the PIE executable and its DT_NEEDED libraries
     * until ld.so irreversibly seals via SANDBOX_UNVEIL_FLAG_SEAL_LDSO. */
    if (
        (sb->flags & SANDBOX_FLAG_LDSO_BOOTSTRAP) != 0U
        && need == SANDBOX_PLEDGE_RPATH
        && unveil_req == SANDBOX_UNVEIL_READ
        && (request->type == VFS_MESSAGE_OPEN || request->type == VFS_MESSAGE_STAT)
    ) {
        state->active_sandbox_flags |= VFS_ACTIVE_SB_SKIP_UNVEIL;
        return true;
    }

    if ((sb->flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U) {
        if ((sb->promises & need) != need) {
            bool allowed_fallback = false;

            if (tmppath_fallback && (sb->promises & SANDBOX_PLEDGE_TMPPATH) != 0U) {
                state->active_sandbox_flags |= VFS_ACTIVE_SB_REQUIRE_TMPPATH;
                allowed_fallback = true;
            }
            if (vminfo_fallback && (sb->promises & SANDBOX_PLEDGE_VMINFO) != 0U) {
                state->active_sandbox_flags |= VFS_ACTIVE_SB_REQUIRE_VMINFO;
                allowed_fallback = true;
            }
            if (!allowed_fallback) {
                enum vfs_result vres =
                    vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
                vfs_prepare_result(request, vres, action);
                return false;
            }
        }
    }
    return true;
}

static bool path_has_prefix(const char *path, size_t plen, const char *pref, size_t preflen)
{
    if (preflen == 0U || plen < preflen) {
        return false;
    }
    if (!sb_mem_eq(path, pref, preflen)) {
        return false;
    }
    if (preflen == 1U && pref[0] == '/') {
        return true;
    }
    return plen == preflen || path[preflen] == '/';
}

bool vfs_sandbox_check_sendto(
    struct vfs_state *state,
    size_t process_slot,
    uint8_t domain,
    uint8_t sock_type,
    uint16_t dest_family,
    const struct vfs_io *io,
    enum vfs_result *result_out
)
{
    const struct vfs_sandbox_state *sb = &state->sandbox[process_slot];
    uint32_t need = 0U;

    *result_out = VFS_RESULT_OK;
    if ((sb->flags & SANDBOX_FLAG_PLEDGE_ACTIVE) == 0U) {
        return true;
    }
    if (sock_type == VFS_SOCK_RAW) {
        need = SANDBOX_PLEDGE_INET | SANDBOX_PLEDGE_ADMIN;
    } else if (dest_family != VFS_AF_UNSPEC) {
        need = (domain == VFS_AF_UNIX) ? SANDBOX_PLEDGE_UNIX : SANDBOX_PLEDGE_INET;
    } else {
        return true;
    }
    if ((sb->promises & need) != need) {
        *result_out = vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
        return false;
    }
    return true;
}

bool vfs_sandbox_check_virtual_path(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const uint8_t *path,
    uint32_t path_length,
    uint8_t required_perms,
    const struct vfs_io *io,
    enum vfs_result *result_out
)
{
    const struct vfs_sandbox_state *sb = &state->sandbox[process_slot];
    char norm[VFS_UNVEIL_NAME_CAP];
    size_t nlen = 0U;
    bool is_proc = false;
    bool canon_ok;

    if ((state->active_sandbox_flags & VFS_ACTIVE_SB_SKIP_UNVEIL) != 0U) {
        return true;
    }
    canon_ok = vfs_virtual_canonicalize_path(
        state, process_slot, request, path, path_length, norm, sizeof(norm), &nlen, &is_proc
    );
    /* Allow read-only /proc/meminfo under pledge("vminfo") for sysinfo(2) swap telemetry. */
    if ((state->active_sandbox_flags & VFS_ACTIVE_SB_REQUIRE_VMINFO) != 0U) {
        if (
            canon_ok && is_proc
            && nlen == 13U && sb_mem_eq(norm, "/proc/meminfo", 13U)
            && (required_perms & (uint8_t)~SANDBOX_UNVEIL_READ) == 0U
        ) {
            return true;
        }
        *result_out = vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
        return false;
    }
    /* Virtual paths (/dev, /proc) are never under /tmp. */
    if ((state->active_sandbox_flags & VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U) {
        *result_out = vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
        return false;
    }
    /* Under pledge, writes to /proc control/sysctl files require ADMIN. */
    if ((sb->flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U
        && (required_perms & SANDBOX_UNVEIL_WRITE) != 0U
        && canon_ok && is_proc
        && (sb->promises & SANDBOX_PLEDGE_ADMIN) == 0U) {
        *result_out = vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
        return false;
    }
    if ((sb->flags & SANDBOX_FLAG_UNVEIL_ACTIVE) == 0U) {
        return true;
    }
    if (!canon_ok || nlen == 0U) {
        *result_out = VFS_RESULT_NOT_FOUND;
        return false;
    }

    size_t best_len = 0U;
    uint8_t best_perms = 0U;
    bool matched = false;

    for (size_t i = 0; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        const struct vfs_unveil_entry *e = &state->unveil_pool[i];

        if (e->in_use == 0U || e->owner_slot != (uint16_t)process_slot
            || e->kind != VFS_UNVEIL_KIND_VIRTUAL_PREFIX) {
            continue;
        }
        if (path_has_prefix(norm, nlen, e->name, e->name_len) && e->name_len >= best_len) {
            best_len = e->name_len;
            best_perms = e->perms;
            matched = true;
        }
    }
    /* Fall back to root '/' DIR_NODE unveil entry if present. */
    if (!matched) {
        const struct vfs_process_record *proc = &state->processes[process_slot];
        const struct vfs_vnode *root = &state->vnodes[proc->root_vnode - 1U];

        if (vfs_sandbox_lookup_dir_entry(state, process_slot, proc->root_mount_id, root->node, &best_perms)) {
            matched = true;
        }
    }
    if (!matched) {
        *result_out = VFS_RESULT_NOT_FOUND;
        return false;
    }
    if ((best_perms & required_perms) != required_perms) {
        *result_out = VFS_RESULT_ACCESS;
        return false;
    }
    return true;
}

bool vfs_sandbox_lookup_virtual_prefix(
    const struct vfs_state *state,
    size_t process_slot,
    const char *norm,
    size_t nlen,
    uint8_t *perms_out
)
{
    size_t best_len = 0U;
    uint8_t best_perms = 0U;
    bool matched = false;

    if (norm == NULL || nlen == 0U) {
        return false;
    }
    for (size_t i = 0U; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        const struct vfs_unveil_entry *e = &state->unveil_pool[i];

        if (e->in_use == 0U || e->owner_slot != (uint16_t)process_slot
            || e->kind != VFS_UNVEIL_KIND_VIRTUAL_PREFIX) {
            continue;
        }
        if (path_has_prefix(norm, nlen, e->name, e->name_len) && e->name_len >= best_len) {
            best_len = e->name_len;
            best_perms = e->perms;
            matched = true;
        }
    }
    if (matched && perms_out != NULL) {
        *perms_out = best_perms;
    }
    return matched;
}

bool vfs_sandbox_lookup_dir_entry(
    const struct vfs_state *state,
    size_t process_slot,
    uint8_t mount_id,
    uint64_t node,
    uint8_t *perms_out
)
{
    for (size_t i = 0; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        const struct vfs_unveil_entry *e = &state->unveil_pool[i];

        if (
            e->in_use != 0U
            && e->owner_slot == (uint16_t)process_slot
            && e->kind == VFS_UNVEIL_KIND_DIR_NODE
            && e->mount_id == mount_id
            && e->node == node
        ) {
            *perms_out = e->perms;
            return true;
        }
    }
    return false;
}

bool vfs_sandbox_lookup_parent_name_entry(
    const struct vfs_state *state,
    size_t process_slot,
    uint8_t parent_mount_id,
    uint64_t parent_node,
    const char *name,
    size_t name_len,
    uint8_t *perms_out
)
{
    if (name == NULL || name_len == 0U || name_len >= VFS_UNVEIL_NAME_CAP) {
        return false;
    }
    for (size_t i = 0; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        const struct vfs_unveil_entry *e = &state->unveil_pool[i];

        if (
            e->in_use != 0U
            && e->owner_slot == (uint16_t)process_slot
            && e->kind == VFS_UNVEIL_KIND_PARENT_NAME
            && e->mount_id == parent_mount_id
            && e->node == parent_node
            && e->name_len == (uint16_t)name_len
            && sb_mem_eq(e->name, name, name_len)
        ) {
            *perms_out = e->perms;
            return true;
        }
    }
    return false;
}

static enum vfs_result upsert_unveil_entry(
    struct vfs_state *state,
    size_t process_slot,
    uint8_t kind,
    uint8_t mount_id,
    uint64_t node,
    const char *name,
    size_t name_len,
    uint8_t perms
)
{
    struct vfs_sandbox_state *sb = &state->sandbox[process_slot];
    size_t free_idx = VFS_UNVEIL_ENTRY_CAPACITY;

    if (name_len >= VFS_UNVEIL_NAME_CAP) {
        return VFS_RESULT_RANGE;
    }
    for (size_t i = 0; i < VFS_UNVEIL_ENTRY_CAPACITY; ++i) {
        struct vfs_unveil_entry *e = &state->unveil_pool[i];

        if (e->in_use == 0U) {
            if (free_idx == VFS_UNVEIL_ENTRY_CAPACITY) {
                free_idx = i;
            }
            continue;
        }
        if (e->owner_slot != (uint16_t)process_slot || e->kind != kind) {
            continue;
        }
        bool match = false;
        if (kind == VFS_UNVEIL_KIND_DIR_NODE) {
            match = (e->mount_id == mount_id && e->node == node);
        } else if (kind == VFS_UNVEIL_KIND_PARENT_NAME) {
            match = (e->mount_id == mount_id && e->node == node
                     && e->name_len == (uint16_t)name_len
                     && sb_mem_eq(e->name, name, name_len));
        } else if (kind == VFS_UNVEIL_KIND_VIRTUAL_PREFIX) {
            match = (e->name_len == (uint16_t)name_len && sb_mem_eq(e->name, name, name_len));
        }
        if (match) {
            /* Monotonicity: cannot widen an existing unveil entry! */
            if ((perms & ~e->perms) != 0U) {
                return VFS_RESULT_PERM;
            }
            e->perms = perms;
            sb->flags |= SANDBOX_FLAG_UNVEIL_ACTIVE;
            return VFS_RESULT_OK;
        }
    }
    if (sb->unveil_count >= VFS_UNVEIL_PER_PROC_MAX
        || free_idx >= VFS_UNVEIL_ENTRY_CAPACITY) {
        return VFS_RESULT_NO_SPACE;
    }
    struct vfs_unveil_entry *dst = &state->unveil_pool[free_idx];
    vfs_zero_bytes(dst, sizeof(*dst));
    dst->in_use = 1U;
    dst->kind = kind;
    dst->mount_id = mount_id;
    dst->node = node;
    dst->perms = perms;
    dst->owner_slot = (uint16_t)process_slot;
    dst->name_len = (uint16_t)name_len;
    if (name_len > 0U && name != NULL) {
        vfs_copy_bytes(dst->name, name, name_len);
        dst->name[name_len] = '\0';
    }
    ++sb->unveil_count;
    ++state->unveil_used_count;
    sb->flags |= SANDBOX_FLAG_UNVEIL_ACTIVE;
    return VFS_RESULT_OK;
}

static bool split_parent_and_leaf_in_place(
    uint8_t *path,
    uint32_t path_length,
    uint32_t *parent_len_out,
    char *leaf_out,
    size_t *leaf_len_out
)
{
    size_t end = path_length > 0U ? (size_t)(path_length - 1U) : 0U;

    if (end == 0U || path[end] != 0U) {
        return false;
    }
    while (end > 1U && path[end - 1U] == '/') {
        --end;
    }
    if (end == 1U && path[0] == '/') {
        return false;
    }
    size_t slash = end;
    while (slash > 0U && path[slash - 1U] != '/') {
        --slash;
    }
    size_t llen = end - slash;
    if (llen == 0U || llen >= VFS_UNVEIL_NAME_CAP
        || (llen == 1U && path[slash] == '.')
        || (llen == 2U && path[slash] == '.' && path[slash + 1U] == '.')) {
        return false;
    }
    vfs_copy_bytes(leaf_out, &path[slash], llen);
    leaf_out[llen] = '\0';
    *leaf_len_out = llen;

    if (slash == 0U) {
        path[0] = '.';
        path[1] = '\0';
        *parent_len_out = 2U;
    } else if (slash == 1U) {
        path[0] = '/';
        path[1] = '\0';
        *parent_len_out = 2U;
    } else {
        size_t plen = slash - 1U;
        while (plen > 1U && path[plen - 1U] == '/') {
            --plen;
        }
        path[plen] = '\0';
        *parent_len_out = (uint32_t)(plen + 1U);
    }
    return true;
}

enum vfs_core_error vfs_sandbox_handle_unveil(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_sandbox_state *sb = &state->sandbox[process_slot];
    const struct vfs_process_record *proc = &state->processes[process_slot];
    uint32_t perms = request->mode;
    uint32_t uflags = request->command;

    if ((perms & ~(uint32_t)SANDBOX_UNVEIL_MASK) != 0U
        || (uflags & ~SANDBOX_UNVEIL_FLAG_DEFINED_MASK) != 0U) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }

    /* Irreversible /lib/ld.so bootstrap seal (must not combine with other flags). */
    if ((uflags & SANDBOX_UNVEIL_FLAG_SEAL_LDSO) != 0U) {
        if (
            uflags != SANDBOX_UNVEIL_FLAG_SEAL_LDSO
            || request->path_length != 0U
            || request->grant != 0U
            || request->grant_offset != 0U
            || perms != 0U
        ) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        sb->flags &= ~SANDBOX_FLAG_LDSO_BOOTSTRAP;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }

    /* unveil(NULL, NULL): path_length == 0 locks table irreversibly. */
    if (request->path_length == 0U) {
        if (request->grant != 0U || request->grant_offset != 0U || perms != 0U) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        sb->flags |= SANDBOX_FLAG_UNVEIL_ACTIVE | SANDBOX_FLAG_UNVEIL_LOCKED;
        if ((uflags & SANDBOX_UNVEIL_FLAG_PERSIST_EXEC) != 0U) {
            sb->flags |= SANDBOX_FLAG_UNVEIL_PERSIST_EXEC | SANDBOX_FLAG_NO_NEW_PRIVS;
        }
        if (proc->euid != PM_CRED_UID_ROOT) {
            sb->flags |= SANDBOX_FLAG_NO_NEW_PRIVS;
        }
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }

    if ((sb->flags & SANDBOX_FLAG_UNVEIL_LOCKED) != 0U) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }

    enum vfs_result res = VFS_RESULT_OK;
    enum vfs_core_error err = vfs_copy_application_path(state, request, io, &res);

    if (err != VFS_CORE_OK) {
        return err;
    }
    if (res != VFS_RESULT_OK) {
        vfs_prepare_result(request, res, action);
        return VFS_CORE_OK;
    }

    uint32_t plen = request->path_length;
    uint8_t saved_sb_flags = state->active_sandbox_flags;
    struct vfs_request vreq;

    vfs_zero_bytes(&vreq, sizeof(vreq));

    state->active_sandbox_flags |= VFS_ACTIVE_SB_SKIP_UNVEIL;

    /* 1. Check virtual paths under /dev and /proc. */
    if (
        vfs_console_path_selected_for(state, process_slot, state->client_page, plen)
        || vfs_pty_path_selected_for(state, process_slot, state->client_page, plen)
        || vfs_ctty_path_selected_for(state, process_slot, state->client_page, plen)
        || vfs_virtual_path_is_selected(state, process_slot, &vreq, state->client_page, plen)
    ) {
        char norm[VFS_UNVEIL_NAME_CAP];
        size_t nlen = 0U;

        if (!vfs_virtual_canonicalize_path(
                state, process_slot, &vreq, state->client_page, plen,
                norm, sizeof(norm), &nlen, NULL
            ) || nlen == 0U) {
            res = VFS_RESULT_NOT_FOUND;
        } else {
            res = upsert_unveil_entry(
                state, process_slot, VFS_UNVEIL_KIND_VIRTUAL_PREFIX,
                0U, 0U, norm, nlen, (uint8_t)perms
            );
        }
        goto out;
    }

    /* 1b. Check paths under mounted USERFS subtrees (store canonical prefix). */
    if (state->userfs_mount_mask != 0U) {
        char norm[VFS_UNVEIL_NAME_CAP];
        size_t nlen = 0U;

        if (vfs_userfs_canonicalize_for_unveil(
                state, process_slot, state->client_page, plen, norm, sizeof(norm), &nlen
            )) {
            res = upsert_unveil_entry(
                state, process_slot, VFS_UNVEIL_KIND_VIRTUAL_PREFIX,
                0U, 0U, norm, nlen, (uint8_t)perms
            );
            goto out;
        }
    }

    /* 2. Try looking up target directly in real VFS (following symlinks). */
    struct vfs_ramfs_response resp;
    struct vfs_unveil_lookup_target resolved_target;
    uint8_t mid = 0U;

    vfs_zero_bytes(&resp, sizeof(resp));
    vfs_zero_bytes(&resolved_target, sizeof(resolved_target));

    err = vfs_namespace_lookup_for_unveil(
        state, proc, state->client_page, plen, io, &resp, &res, &mid, &resolved_target
    );
    if (err != VFS_CORE_OK) {
        state->active_sandbox_flags = saved_sb_flags;
        state->client_page_owner = VFS_PAGE_FREE;
        return err;
    }
    if (res == VFS_RESULT_OK) {
        bool is_dir = vfs_mode_is_directory(resp.mode);
        uint64_t node = resp.node;

        err = vfs_putnode(state, io, node, 1);
        if (err != VFS_CORE_OK) {
            state->active_sandbox_flags = saved_sb_flags;
            state->client_page_owner = VFS_PAGE_FREE;
            return err;
        }
        if (is_dir) {
            res = upsert_unveil_entry(
                state, process_slot, VFS_UNVEIL_KIND_DIR_NODE,
                mid, node, NULL, 0U, (uint8_t)perms
            );
            goto out;
        }
        if (resolved_target.has_parent && resolved_target.leaf_len > 0U) {
            res = upsert_unveil_entry(
                state, process_slot, VFS_UNVEIL_KIND_PARENT_NAME,
                resolved_target.parent_mount_id, resolved_target.parent_node,
                resolved_target.leaf, resolved_target.leaf_len, (uint8_t)perms
            );
            goto out;
        }
    } else if (res != VFS_RESULT_NOT_FOUND) {
        goto out;
    }

    /* 3. Non-directory file (existing or not-yet-created): resolve parent dir + leaf name. */
    uint32_t parent_len = 0U;
    char leaf[VFS_UNVEIL_NAME_CAP];
    size_t leaf_len = 0U;

    if (!split_parent_and_leaf_in_place(state->client_page, plen, &parent_len, leaf, &leaf_len)) {
        res = VFS_RESULT_NOT_FOUND;
        goto out;
    }
    vfs_zero_bytes(&resp, sizeof(resp));
    mid = 0U;
    err = vfs_namespace_lookup_path_ex(
        state, proc, state->client_page, parent_len, false, 0U, false, false, NULL, io, &resp, &res, &mid
    );
    if (err != VFS_CORE_OK) {
        state->active_sandbox_flags = saved_sb_flags;
        state->client_page_owner = VFS_PAGE_FREE;
        return err;
    }
    if (res != VFS_RESULT_OK) {
        goto out;
    }
    bool parent_is_dir = vfs_mode_is_directory(resp.mode);
    uint64_t parent_node = resp.node;
    err = vfs_putnode(state, io, parent_node, 1);
    if (err != VFS_CORE_OK) {
        state->active_sandbox_flags = saved_sb_flags;
        state->client_page_owner = VFS_PAGE_FREE;
        return err;
    }
    if (!parent_is_dir) {
        res = VFS_RESULT_NOT_DIRECTORY;
        goto out;
    }
    res = upsert_unveil_entry(
        state, process_slot, VFS_UNVEIL_KIND_PARENT_NAME,
        mid, parent_node, leaf, leaf_len, (uint8_t)perms
    );

out:
    state->active_sandbox_flags = saved_sb_flags;
    state->client_page_owner = VFS_PAGE_FREE;
    if (res == VFS_RESULT_OK) {
        if ((uflags & SANDBOX_UNVEIL_FLAG_PERSIST_EXEC) != 0U) {
            sb->flags |= SANDBOX_FLAG_UNVEIL_PERSIST_EXEC | SANDBOX_FLAG_NO_NEW_PRIVS;
        }
        if ((uflags & SANDBOX_UNVEIL_FLAG_LOCK) != 0U) {
            sb->flags |= SANDBOX_FLAG_UNVEIL_LOCKED;
        }
        if (proc->euid != PM_CRED_UID_ROOT) {
            sb->flags |= SANDBOX_FLAG_NO_NEW_PRIVS;
        }
    }
    vfs_prepare_result(request, res, action);
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_sandbox_handle_sync(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
)
{
    uint32_t op = (uint32_t)(request->lifecycle_token & UINT64_C(0xffffffff));
    endpoint_t target = (endpoint_t)(request->lifecycle_token >> 32);

    if (request->source != state->pm_endpoint) {
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_CALLER, action);
        return VFS_CORE_OK;
    }
    if (op == VFS_SYNC_SANDBOX_POP_KILL) {
        uint64_t victim = 0U;

        if (target != 0U || request->semantic_pid != 0U || request->image_token != 0U) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        for (size_t i = 0; i < VFS_PROCESS_CAPACITY; ++i) {
            if (state->processes[i].state == VFS_PROCESS_ACTIVE
                && state->sandbox[i].kill_pending != 0U) {
                state->sandbox[i].kill_pending = 0U;
                victim = (uint64_t)state->processes[i].endpoint;
                break;
            }
        }
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        action->descriptor_token = victim;
        return VFS_CORE_OK;
    }
    if (op == VFS_SYNC_SANDBOX_SET) {
        size_t slot = 0U;
        uint32_t pm_flags = (uint32_t)(request->semantic_pid & UINT64_C(0xffffffff));
        uint32_t pm_promises = (uint32_t)(request->semantic_pid >> 32);
        uint32_t pm_exec_promises = (uint32_t)(request->image_token & UINT64_C(0xffffffff));

        if (
            !vfs_endpoint_is_canonical(target)
            || (request->image_token >> 32) != 0U
            || (pm_flags & ~SANDBOX_FLAG_PM_MASK) != 0U
            || (pm_promises & ~SANDBOX_PLEDGE_DEFINED_MASK) != 0U
            || (pm_exec_promises & ~SANDBOX_PLEDGE_DEFINED_MASK) != 0U
        ) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (!vfs_find_process(state, target, &slot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        {
            struct vfs_sandbox_state *sb = &state->sandbox[slot];
            uint32_t keep = sb->flags & (SANDBOX_FLAG_UNVEIL_ACTIVE
                                         | SANDBOX_FLAG_UNVEIL_LOCKED
                                         | SANDBOX_FLAG_UNVEIL_PERSIST_EXEC
                                         | SANDBOX_FLAG_NO_NEW_PRIVS
                                         | SANDBOX_FLAG_LDSO_BOOTSTRAP);

            sb->flags = keep | (pm_flags & ~SANDBOX_FLAG_LDSO_BOOTSTRAP);
            sb->promises = pm_promises;
            sb->exec_promises = pm_exec_promises;
        }
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        return VFS_CORE_OK;
    }
    (void)sb_strnlen;
    vfs_prepare_control_result(request, VFS_CONTROL_RESULT_MALFORMED, action);
    return VFS_CORE_OK;
}
