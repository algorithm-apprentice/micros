#include "servers/vfs/vfs_internal.h"

union vfs_fs_scratch vfs_fs_scratch_arena;

static bool mount_str_eq(const char *a, const char *b)
{
    size_t i = 0U;

    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return false;
        }
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static void mount_copy_str(char *dst, size_t cap, const char *src)
{
    size_t i = 0U;

    if (cap == 0U) {
        return;
    }
    while (src != NULL && src[i] != '\0' && i + 1U < cap) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static size_t mount_append_str(char *buf, size_t cap, size_t pos, const char *s)
{
    while (*s != '\0' && pos < cap) {
        buf[pos++] = *s++;
    }
    return pos;
}

static size_t mount_append_u64(char *buf, size_t cap, size_t pos, uint64_t val)
{
    char tmp[24];
    size_t n = 0U;

    if (val == 0U) {
        if (pos < cap) {
            buf[pos++] = '0';
        }
        return pos;
    }
    while (val != 0U && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    while (n > 0U && pos < cap) {
        buf[pos++] = tmp[--n];
    }
    return pos;
}

enum vfs_backend_status vfs_backend_call(
    struct vfs_state *state,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *req,
    struct vfs_ramfs_response *resp
)
{
    if (state == NULL || req == NULL || resp == NULL) {
        return VFS_BACKEND_INVARIANT;
    }
    bool is_tmpfs = false;
    uint64_t routed_node = 0U;

    if (req->operation == VFS_RAMFS_MOUNT || req->operation == VFS_RAMFS_UNMOUNT) {
        is_tmpfs = false;
    } else if (req->operation == VFS_RAMFS_LOOKUP) {
        routed_node = req->start;
        is_tmpfs = vfs_node_is_tmpfs(req->start);
    } else if (req->operation == VFS_RAMFS_RENAME) {
        bool a = vfs_node_is_tmpfs(req->start);
        bool b = vfs_node_is_tmpfs(req->root);

        if (a != b || (a && vfs_tmpfs_node_mount_id(req->start) != vfs_tmpfs_node_mount_id(req->root))) {
            return VFS_BACKEND_INVARIANT;
        }
        routed_node = req->start;
        is_tmpfs = a;
    } else if (req->operation == VFS_RAMFS_LINK) {
        bool a = vfs_node_is_tmpfs(req->node);
        bool b = vfs_node_is_tmpfs(req->start);

        if (a != b || (a && vfs_tmpfs_node_mount_id(req->node) != vfs_tmpfs_node_mount_id(req->start))) {
            return VFS_BACKEND_INVARIANT;
        }
        routed_node = req->node;
        is_tmpfs = a;
    } else {
        routed_node = req->node;
        is_tmpfs = vfs_node_is_tmpfs(req->node);
    }
    if (is_tmpfs) {
        uint8_t mid = vfs_tmpfs_node_mount_id(routed_node);

        if (mid > 0U && mid < VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_MFS_BLK) {
                return vfs_mfs_blk_call(state, io, req, resp);
            }
#if MICROS_VFS_BUILTIN_SECONDARY_FS
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_9P) {
                return vfs_9p_call(state, io, req, resp);
            }
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_VFAT) {
                return vfs_vfat_call(state, io, req, resp);
            }
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_EXT2) {
                return vfs_ext2_call(state, io, req, resp);
            }
#endif
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_USERFS) {
                vfs_zero_bytes(resp, sizeof(*resp));
                if (req->operation == VFS_RAMFS_PUTNODE) {
                    resp->result = RAMFS_RESULT_OK;
                } else if (
                    req->operation == VFS_RAMFS_LOOKUP
                    && req->start == state->mounts[mid].root_node
                    && req->length == 2U
                    && req->path != NULL
                    && req->path[0] == '.'
                    && req->path[1] == '\0'
                ) {
                    resp->result = RAMFS_RESULT_OK;
                    resp->node = state->mounts[mid].root_node;
                    resp->mode = RAMFS_MODE_DIRECTORY
                        | (vfs_mount_is_readonly(state, mid) ? UINT32_C(0555) : UINT32_C(0755));
                } else {
                    resp->result = RAMFS_RESULT_NOT_FOUND;
                }
                return VFS_BACKEND_OK;
            }
        }
        return vfs_tmpfs_call(state, req, resp);
    }
    if (!state->mfs_root) {
        bool ramfs_name_too_long = false;

        switch (req->operation) {
        case VFS_RAMFS_CREATE:
        case VFS_RAMFS_MKDIR:
        case VFS_RAMFS_MKFIFO:
        case VFS_RAMFS_MKSOCK:
        case VFS_RAMFS_UNLINK:
        case VFS_RAMFS_RMDIR:
        case VFS_RAMFS_LINK:
        case VFS_RAMFS_SYMLINK:
            ramfs_name_too_long = req->length > RAMFS_NAME_MAX + 1U;
            break;
        case VFS_RAMFS_RENAME:
            ramfs_name_too_long = req->length > RAMFS_NAME_MAX + 1U
                || req->count > RAMFS_NAME_MAX + 1U;
            break;
        default:
            break;
        }
        if (ramfs_name_too_long) {
            vfs_zero_bytes(resp, sizeof(*resp));
            resp->result = RAMFS_RESULT_RANGE;
            return VFS_BACKEND_OK;
        }
    }
    if (io == NULL || io->ramfs_call == NULL) {
        return VFS_BACKEND_INVARIANT;
    }
    return io->ramfs_call(io->context, req, resp);
}

void vfs_mount_init_root(struct vfs_state *state, uint64_t root_node)
{
    vfs_zero_bytes(state->mounts, sizeof(state->mounts));
    vfs_zero_bytes(&state->tmpfs, sizeof(state->tmpfs));
    vfs_zero_bytes(state->loops, sizeof(state->loops));
    vfs_zero_bytes(state->crypts, sizeof(state->crypts));
    vfs_zero_bytes(state->vdisks, sizeof(state->vdisks));
    vfs_zero_bytes(state->parts, sizeof(state->parts));
    vfs_zero_bytes(state->mfs_vols, sizeof(state->mfs_vols));
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    vfs_zero_bytes(state->p9_vols, sizeof(state->p9_vols));
    vfs_zero_bytes(state->vfat_vols, sizeof(state->vfat_vols));
    vfs_zero_bytes(state->ext2_vols, sizeof(state->ext2_vols));
#endif
    state->userfs_mount_mask = 0U;
    vfs_zero_bytes(state->userfs_slots, sizeof(state->userfs_slots));
    vfs_zero_bytes(state->userfs_txns, sizeof(state->userfs_txns));
    vfs_zero_bytes(state->userfs_handles, sizeof(state->userfs_handles));
    vfs_zero_bytes(state->userfs_cwds, sizeof(state->userfs_cwds));
    vfs_zero_bytes(state->container, sizeof(state->container));
    vfs_zero_bytes(state->uts_hostnames, sizeof(state->uts_hostnames));
    vfs_zero_bytes(state->cgroups, sizeof(state->cgroups));
    state->dynamic_mount_count = 0U;
    state->indirect_mount_mask = 0U;
    state->mnt_ns_used_mask = UINT8_C(0x01);
    state->net_ns_used_mask = UINT8_C(0x01);
    state->mounts[0].kind = VFS_MOUNT_KIND_ROOT;
    state->mounts[0].parent_mount_id = 0U;
    state->mounts[0].root_node = root_node;
    state->mounts[0].root_vnode = 1U;
    state->mounts[0].ns_mask = UINT8_C(0xff);
    mount_copy_str(
        state->mounts[0].source, sizeof(state->mounts[0].source),
        state->ext2_root ? "ext2" : (state->mfs_root ? "mfs" : "ramfs")
    );
    mount_copy_str(state->mounts[0].target, sizeof(state->mounts[0].target), "/");
    mount_copy_str(state->uts_hostnames[0], sizeof(state->uts_hostnames[0]), "micros");
    state->cgroups[0].in_use = 1U;
    state->cgroups[0].cpu_weight = CGROUP_CPU_WEIGHT_DEFAULT;
    mount_copy_str(state->cgroups[0].name, sizeof(state->cgroups[0].name), "/");
}

static bool mount_backed_by(
    const struct vfs_state *state, uint8_t mount_id, uint8_t target_mid
)
{
    uint8_t cur = mount_id;

    for (uint8_t hops = 0U; hops < VFS_MOUNT_CAPACITY; ++hops) {
        if (cur >= VFS_MOUNT_CAPACITY
            || state->mounts[cur].kind == VFS_MOUNT_KIND_FREE) {
            return false;
        }
        if (cur == target_mid) {
            return true;
        }
        if (state->mounts[cur].kind != VFS_MOUNT_KIND_BIND) {
            return false;
        }
        cur = state->mounts[cur].source_mount_id;
    }
    return false;
}

uint32_t vfs_mount_flags(const struct vfs_state *state, uint8_t mount_id)
{
    uint32_t eff = 0U;
    uint8_t cur = mount_id;

    if (state == NULL) {
        return 0U;
    }
    for (uint8_t hops = 0U; hops < VFS_MOUNT_CAPACITY; ++hops) {
        if (cur >= VFS_MOUNT_CAPACITY
            || state->mounts[cur].kind == VFS_MOUNT_KIND_FREE) {
            break;
        }
        eff |= state->mounts[cur].flags;
        if (state->mounts[cur].kind != VFS_MOUNT_KIND_BIND) {
            break;
        }
        cur = state->mounts[cur].source_mount_id;
    }
    return eff;
}

bool vfs_mount_is_readonly(const struct vfs_state *state, uint8_t mount_id)
{
    if ((state->shutdown_flags & VFS_SHUTDOWN_QUIESCING) != 0U) {
        return true;
    }
    return (vfs_mount_flags(state, mount_id) & VFS_MOUNT_RDONLY) != 0U;
}

bool vfs_mount_is_noexec(const struct vfs_state *state, uint8_t mount_id)
{
    return (vfs_mount_flags(state, mount_id) & VFS_MOUNT_NOEXEC) != 0U;
}

bool vfs_mount_is_nosuid(const struct vfs_state *state, uint8_t mount_id)
{
    return (vfs_mount_flags(state, mount_id) & VFS_MOUNT_NOSUID) != 0U;
}

bool vfs_mount_is_nodev(const struct vfs_state *state, uint8_t mount_id)
{
    return (vfs_mount_flags(state, mount_id) & VFS_MOUNT_NODEV) != 0U;
}

bool vfs_mount_find_by_mountpoint(
    const struct vfs_state *state,
    uint8_t mnt_ns,
    uint8_t parent_mount_id,
    uint64_t node,
    uint8_t *child_mount_out
)
{
    if (state == NULL || state->dynamic_mount_count == 0U || mnt_ns >= MNT_NS_CAPACITY) {
        return false;
    }
    uint8_t bit = (uint8_t)(UINT8_C(1) << mnt_ns);

    for (uint8_t i = 1U; i < VFS_MOUNT_CAPACITY; ++i) {
        const struct vfs_mount *m = &state->mounts[i];

        if (m->kind != VFS_MOUNT_KIND_FREE
            && (m->ns_mask & bit) != 0U
            && m->parent_mount_id == parent_mount_id
            && m->mountpoint_node == node) {
            if (child_mount_out != NULL) {
                *child_mount_out = i;
            }
            return true;
        }
    }
    return false;
}

bool vfs_mount_is_mountpoint(
    const struct vfs_state *state,
    uint8_t parent_mount_id,
    uint64_t node
)
{
    (void)parent_mount_id;
    if (state == NULL || state->dynamic_mount_count == 0U) {
        return false;
    }
    for (uint8_t i = 1U; i < VFS_MOUNT_CAPACITY; ++i) {
        const struct vfs_mount *m = &state->mounts[i];

        if (m->kind != VFS_MOUNT_KIND_FREE && m->mountpoint_node == node) {
            return true;
        }
    }
    return false;
}

bool vfs_mount_path_may_cross_dynamic(
    const struct vfs_state *state,
    const uint8_t *path,
    uint32_t path_length
)
{
    if (state == NULL || state->dynamic_mount_count == 0U) {
        return false;
    }
    if (state->indirect_mount_mask != 0U || path == NULL || path_length < 2U
        || path[0] != '/' || path[path_length - 1U] != 0) {
        return true;
    }
    size_t len = (size_t)(path_length - 1U);

    for (size_t i = 0U; i < len; ++i) {
        if (path[i] == 0) {
            return true;
        }
        if (path[i] == '/' && i + 1U < len && (path[i + 1U] == '/' || path[i + 1U] == '.')) {
            return true;
        }
    }
    for (uint8_t mid = 1U; mid < VFS_MOUNT_CAPACITY; ++mid) {
        const struct vfs_mount *m = &state->mounts[mid];

        if (m->kind == VFS_MOUNT_KIND_FREE) {
            continue;
        }
        size_t tlen = 0U;

        while (tlen < sizeof(m->target) && m->target[tlen] != '\0') {
            ++tlen;
        }
        if (tlen <= 1U) {
            return true;
        }
        if (len >= tlen && (len == tlen || path[tlen] == '/')) {
            bool eq = true;

            for (size_t k = 0U; k < tlen; ++k) {
                if (path[k] != (uint8_t)m->target[k]) {
                    eq = false;
                    break;
                }
            }
            if (eq) {
                return true;
            }
        }
    }
    return false;
}

void vfs_mount_note_root_rename(struct vfs_state *state)
{
    if (state == NULL || state->dynamic_mount_count == 0U) {
        return;
    }
    for (uint8_t mid = 1U; mid < VFS_MOUNT_CAPACITY; ++mid) {
        const struct vfs_mount *m = &state->mounts[mid];

        if (m->kind == VFS_MOUNT_KIND_FREE || m->parent_mount_id != 0U) {
            continue;
        }
        for (size_t i = 1U; i < sizeof(m->target) && m->target[i] != '\0'; ++i) {
            if (m->target[i] == '/') {
                state->indirect_mount_mask |= UINT16_C(1);
                return;
            }
        }
    }
}

static bool mount_vnode_belongs_to_tmpfs(
    const struct vfs_state *state,
    uint16_t vref,
    uint8_t mount_id
)
{
    if (vref == 0U || vref > VFS_VNODE_CAPACITY) {
        return false;
    }
    const struct vfs_vnode *vn = &state->vnodes[vref - 1U];

    return vn->state == VFS_VNODE_ACTIVE
        && vfs_node_is_tmpfs(vn->node)
        && vfs_tmpfs_node_mount_id(vn->node) == mount_id;
}

static bool mount_is_busy(const struct vfs_state *state, uint8_t mount_id)
{
    for (uint8_t i = 1U; i < VFS_MOUNT_CAPACITY; ++i) {
        const struct vfs_mount *m = &state->mounts[i];

        if (m->kind == VFS_MOUNT_KIND_FREE || i == mount_id) {
            continue;
        }
        if (m->parent_mount_id == mount_id
            || (m->kind == VFS_MOUNT_KIND_BIND && m->source_mount_id == mount_id)) {
            return true;
        }
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        const struct vfs_process_record *proc = &state->processes[p];

        if (proc->state != VFS_PROCESS_ACTIVE) {
            continue;
        }
        if (proc->root_mount_id == mount_id || proc->cwd_mount_id == mount_id
            || mount_vnode_belongs_to_tmpfs(state, proc->root_vnode, mount_id)
            || mount_vnode_belongs_to_tmpfs(state, proc->working_directory_vnode, mount_id)) {
            return true;
        }
        for (size_t pin = 0U; pin < VFS_MAP_PIN_CAPACITY; ++pin) {
            uint16_t raw = proc->map_pins[pin];

            if (raw == 0U) {
                continue;
            }
            uint8_t pmid = (uint8_t)((raw & VFS_MAP_PIN_MOUNT_MASK)
                                     >> VFS_MAP_PIN_MOUNT_SHIFT);
            uint16_t vref = (uint16_t)(raw & VFS_MAP_PIN_VNODE_MASK);

            if (pmid == mount_id || mount_vnode_belongs_to_tmpfs(state, vref, mount_id)) {
                return true;
            }
        }
    }
    for (size_t f = 0U; f < VFS_OPEN_FILE_CAPACITY; ++f) {
        const struct vfs_open_file *of = &state->open_files[f];

        if (of->state != VFS_OPEN_FILE_ACTIVE) {
            continue;
        }
        if (of->kind == VFS_OBJECT_RAMFS) {
            if (of->mount_id == mount_id || mount_vnode_belongs_to_tmpfs(state, of->vnode, mount_id)) {
                return true;
            }
        } else if (of->kind == VFS_OBJECT_PIPE && of->pipe_mount_id == mount_id) {
            return true;
        }
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        if (state->processes[p].state == VFS_PROCESS_ACTIVE
            && state->processes[p].waiter_kind == VFS_WAITER_PIPE
            && state->waiters[p].pipe.type == VFS_MESSAGE_OPEN
            && state->waiters[p].pipe.descriptor == mount_id) {
            return true;
        }
    }
    for (size_t pi = 0U; pi < VFS_PIPE_CAPACITY; ++pi) {
        if (mount_vnode_belongs_to_tmpfs(state, state->pipes[pi].vnode, mount_id)) {
            return true;
        }
    }
    for (size_t s = 0U; s < VFS_SOCKET_CAPACITY; ++s) {
        uint64_t bn = state->sockets[s].bound_node;

        if (state->sockets[s].state != VFS_SOCK_FREE
            && bn != 0U
            && vfs_node_is_tmpfs(bn)
            && vfs_tmpfs_node_mount_id(bn) == mount_id) {
            return true;
        }
    }
    if (state->spawn.phase != VFS_SPAWN_IDLE) {
        if (mount_vnode_belongs_to_tmpfs(state, state->spawn.executable_vnode, mount_id)
            || state->spawn.exec_mount_id == mount_id
            || state->spawn.child_root_mount_id == mount_id
            || state->spawn.child_cwd_mount_id == mount_id) {
            return true;
        }
    }
    if (vfs_blk_mount_has_pinned(state, mount_id)
        || vfs_userfs_mount_is_busy(state, mount_id)) {
        return true;
    }
    return false;
}

static bool mount_has_active_writers(const struct vfs_state *state, uint8_t mount_id)
{
    if (mount_id == 0U && state->swap_active) {
        return true;
    }
    for (size_t i = 0U; i < VFS_LOOP_CAPACITY; ++i) {
        if (state->loops[i].in_use != 0U && state->loops[i].readonly == 0U
            && mount_backed_by(state, state->loops[i].backing_mount_id, mount_id)) {
            return true;
        }
    }
    for (size_t i = 0U; i < VFS_CRYPT_CAPACITY; ++i) {
        if (state->crypts[i].in_use != 0U && state->crypts[i].readonly == 0U
            && state->crypts[i].backing_is_loop == 0U
            && mount_backed_by(state, state->crypts[i].backing_mount_id, mount_id)) {
            return true;
        }
    }
    for (size_t f = 0U; f < VFS_OPEN_FILE_CAPACITY; ++f) {
        const struct vfs_open_file *of = &state->open_files[f];

        if (of->state != VFS_OPEN_FILE_ACTIVE || of->kind != VFS_OBJECT_RAMFS) {
            continue;
        }
        if ((of->access & VFS_ACCESS_WRITE) != 0U
            && mount_backed_by(state, (uint8_t)of->mount_id, mount_id)) {
            return true;
        }
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        const struct vfs_process_record *proc = &state->processes[p];

        if (proc->state != VFS_PROCESS_ACTIVE) {
            continue;
        }
        for (size_t pin = 0U; pin < VFS_MAP_PIN_CAPACITY; ++pin) {
            uint16_t raw = proc->map_pins[pin];

            if ((raw & VFS_MAP_PIN_WRITABLE) == 0U) {
                continue;
            }
            uint8_t pmid = (uint8_t)((raw & VFS_MAP_PIN_MOUNT_MASK)
                                     >> VFS_MAP_PIN_MOUNT_SHIFT);

            if (mount_backed_by(state, pmid, mount_id)) {
                return true;
            }
        }
    }
    if (vfs_userfs_mount_has_writers(state, mount_id)) {
        return true;
    }
    return false;
}

bool vfs_mount_state_is_valid(const struct vfs_state *state)
{
    uint8_t dyn_count = 0U;

    if (state->phase != VFS_PHASE_MOUNTED) {
        return state->dynamic_mount_count == 0U;
    }
    if (
        state->mounts[0].kind != VFS_MOUNT_KIND_ROOT
        || state->mounts[0].root_vnode != 1U
        || state->mounts[0].mountpoint_vnode != 0U
        || state->mounts[0].ns_mask != UINT8_C(0xff)
        || (state->mnt_ns_used_mask & UINT8_C(0x01)) == 0U
        || (state->net_ns_used_mask & UINT8_C(0x01)) == 0U
        || (state->net_ns_used_mask & (uint8_t)~((UINT8_C(1) << NET_NS_CAPACITY) - 1U)) != 0U
        || (state->mounts[0].flags & ~VFS_MOUNT_SECURITY_MASK) != 0U
    ) {
        return false;
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        if (state->processes[p].state != VFS_PROCESS_ACTIVE) {
            continue;
        }
        const struct vfs_container_proc *cp = &state->container[p];

        if (cp->mnt_ns >= MNT_NS_CAPACITY
            || (state->mnt_ns_used_mask & (uint8_t)(UINT8_C(1) << cp->mnt_ns)) == 0U
            || cp->net_ns >= NET_NS_CAPACITY
            || (state->net_ns_used_mask & (uint8_t)(UINT8_C(1) << cp->net_ns)) == 0U
            || cp->pid_ns >= PID_NS_CAPACITY
            || cp->uts_ns >= UTS_NS_CAPACITY
            || cp->cgroup_id >= CGROUP_CAPACITY) {
            return false;
        }
    }
    for (size_t s = 0U; s < VFS_SOCKET_CAPACITY; ++s) {
        if (state->sockets[s].state != VFS_SOCK_FREE && state->sockets[s].net_handle != 0U) {
            uint8_t sns = state->sockets[s].net_ns;

            if (sns >= NET_NS_CAPACITY
                || (state->net_ns_used_mask & (uint8_t)(UINT8_C(1) << sns)) == 0U) {
                return false;
            }
        }
    }
    for (uint8_t i = 1U; i < VFS_MOUNT_CAPACITY; ++i) {
        const struct vfs_mount *m = &state->mounts[i];

        if (m->kind == VFS_MOUNT_KIND_FREE) {
            continue;
        }
        if (
            (m->kind != VFS_MOUNT_KIND_TMPFS
             && m->kind != VFS_MOUNT_KIND_BIND
             && m->kind != VFS_MOUNT_KIND_MFS_BLK
#if MICROS_VFS_BUILTIN_SECONDARY_FS
             && m->kind != VFS_MOUNT_KIND_9P
             && m->kind != VFS_MOUNT_KIND_VFAT
             && m->kind != VFS_MOUNT_KIND_EXT2
#endif
             && m->kind != VFS_MOUNT_KIND_USERFS)
            || m->parent_mount_id >= VFS_MOUNT_CAPACITY
            || state->mounts[m->parent_mount_id].kind == VFS_MOUNT_KIND_FREE
            || (m->ns_mask & (uint8_t)~state->mnt_ns_used_mask) != 0U
            || (m->flags & ~VFS_MOUNT_SECURITY_MASK) != 0U
            || !vfs_reference_is_valid(m->mountpoint_vnode, VFS_VNODE_CAPACITY)
            || !vfs_reference_is_valid(m->root_vnode, VFS_VNODE_CAPACITY)
            || state->vnodes[m->mountpoint_vnode - 1U].state != VFS_VNODE_ACTIVE
            || state->vnodes[m->root_vnode - 1U].state != VFS_VNODE_ACTIVE
            || state->vnodes[m->mountpoint_vnode - 1U].node != m->mountpoint_node
            || state->vnodes[m->root_vnode - 1U].node != m->root_node
        ) {
            return false;
        }
        if (m->kind == VFS_MOUNT_KIND_TMPFS) {
            if (
                m->tmpfs_slot >= VFS_TMPFS_CAPACITY
                || !state->tmpfs.instances[m->tmpfs_slot].in_use
                || state->tmpfs.instances[m->tmpfs_slot].mount_id != i
            ) {
                return false;
            }
        } else if (m->kind == VFS_MOUNT_KIND_MFS_BLK) {
            if (
                m->tmpfs_slot >= VFS_MFS_BLK_CAPACITY
                || state->mfs_vols[m->tmpfs_slot].in_use == 0U
                || state->mfs_vols[m->tmpfs_slot].mount_id != i
            ) {
                return false;
            }
#if MICROS_VFS_BUILTIN_SECONDARY_FS
        } else if (m->kind == VFS_MOUNT_KIND_9P) {
            if (
                m->tmpfs_slot >= VFS_9P_CAPACITY
                || state->p9_vols[m->tmpfs_slot].in_use == 0U
                || state->p9_vols[m->tmpfs_slot].mount_id != i
            ) {
                return false;
            }
        } else if (m->kind == VFS_MOUNT_KIND_VFAT) {
            if (
                m->tmpfs_slot >= VFS_VFAT_CAPACITY
                || state->vfat_vols[m->tmpfs_slot].in_use == 0U
                || state->vfat_vols[m->tmpfs_slot].mount_id != i
            ) {
                return false;
            }
        } else if (m->kind == VFS_MOUNT_KIND_EXT2) {
            if (
                m->tmpfs_slot >= VFS_EXT2_CAPACITY
                || state->ext2_vols[m->tmpfs_slot].in_use == 0U
                || state->ext2_vols[m->tmpfs_slot].mount_id != i
            ) {
                return false;
            }
#endif
        } else if (m->kind == VFS_MOUNT_KIND_USERFS) {
            if (
                m->tmpfs_slot >= USERFS_SLOT_MAX
                || state->userfs_slots[m->tmpfs_slot].in_use == 0U
                || state->userfs_slots[m->tmpfs_slot].mount_id != i
            ) {
                return false;
            }
        } else {
            uint8_t cur = m->source_mount_id;
            bool acyclic = false;

            for (uint8_t hops = 0U; hops < VFS_MOUNT_CAPACITY; ++hops) {
                if (cur >= VFS_MOUNT_CAPACITY
                    || cur == i
                    || state->mounts[cur].kind == VFS_MOUNT_KIND_FREE) {
                    break;
                }
                if (state->mounts[cur].kind != VFS_MOUNT_KIND_BIND) {
                    acyclic = true;
                    break;
                }
                cur = state->mounts[cur].source_mount_id;
            }
            if (!acyclic) {
                return false;
            }
        }
        ++dyn_count;
    }
    if (dyn_count != state->dynamic_mount_count) {
        return false;
    }
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    for (uint8_t s = 0U; s < VFS_9P_CAPACITY; ++s) {
        if (state->p9_vols[s].in_use != 0U) {
            uint8_t mid = state->p9_vols[s].mount_id;

            if (mid == 0U || mid >= VFS_MOUNT_CAPACITY
                || state->mounts[mid].kind != VFS_MOUNT_KIND_9P
                || state->mounts[mid].tmpfs_slot != s) {
                return false;
            }
        }
    }
#endif
    return true;
}

static size_t format_mount_opts(
    const struct vfs_state *state,
    uint8_t mount_id,
    char *buf,
    size_t cap,
    size_t pos
)
{
    const struct vfs_mount *m = &state->mounts[mount_id];
    uint32_t eff = vfs_mount_flags(state, mount_id);

    pos = mount_append_str(
        buf, cap, pos,
        ((eff & VFS_MOUNT_RDONLY) != 0U
         || (state->shutdown_flags & VFS_SHUTDOWN_QUIESCING) != 0U)
            ? "ro" : "rw"
    );
    if ((eff & VFS_MOUNT_NOSUID) != 0U) {
        pos = mount_append_str(buf, cap, pos, ",nosuid");
    }
    if ((eff & VFS_MOUNT_NODEV) != 0U) {
        pos = mount_append_str(buf, cap, pos, ",nodev");
    }
    if ((eff & VFS_MOUNT_NOEXEC) != 0U) {
        pos = mount_append_str(buf, cap, pos, ",noexec");
    }
    if (m->kind == VFS_MOUNT_KIND_TMPFS && m->max_bytes != 0U) {
        pos = mount_append_str(buf, cap, pos, ",size=");
        pos = mount_append_u64(buf, cap, pos, m->max_bytes / 1024U);
        pos = mount_append_str(buf, cap, pos, "k");
    }
    if (m->kind == VFS_MOUNT_KIND_BIND) {
        pos = mount_append_str(buf, cap, pos, ",bind");
    }
    return pos;
}

size_t vfs_mount_format_proc_mounts(
    const struct vfs_state *state,
    uint8_t mnt_ns,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    const char *root_fs = state->ext2_root ? "ext2" : (state->mfs_root ? "mfs" : "ramfs");
    uint8_t ns_bit = mnt_ns < MNT_NS_CAPACITY ? (uint8_t)(UINT8_C(1) << mnt_ns) : UINT8_C(1);

    pos = mount_append_str(buf, cap, pos, root_fs);
    pos = mount_append_str(buf, cap, pos, " / ");
    pos = mount_append_str(buf, cap, pos, root_fs);
    pos = mount_append_str(buf, cap, pos, " ");
    pos = format_mount_opts(state, 0U, buf, cap, pos);
    pos = mount_append_str(buf, cap, pos, " 0 0\n");

    pos = mount_append_str(buf, cap, pos, "devfs /dev devfs rw 0 0\n");
    pos = mount_append_str(buf, cap, pos, "proc /proc proc ro 0 0\n");

    for (uint8_t i = 1U; i < VFS_MOUNT_CAPACITY; ++i) {
        const struct vfs_mount *m = &state->mounts[i];

        if (m->kind == VFS_MOUNT_KIND_FREE || (m->ns_mask & ns_bit) == 0U) {
            continue;
        }
        const char *fstype;
        if (m->kind == VFS_MOUNT_KIND_MFS_BLK) {
            fstype = "mfs";
        } else if (m->kind == VFS_MOUNT_KIND_9P) {
            fstype = "9p";
        } else if (m->kind == VFS_MOUNT_KIND_VFAT) {
            fstype = "vfat";
        } else if (m->kind == VFS_MOUNT_KIND_EXT2) {
            fstype = "ext2";
        } else if (m->kind == VFS_MOUNT_KIND_USERFS && m->tmpfs_slot < USERFS_SLOT_MAX) {
            fstype = state->userfs_slots[m->tmpfs_slot].fs_type[0] != '\0'
                ? state->userfs_slots[m->tmpfs_slot].fs_type : "userfs";
        } else if (vfs_node_is_tmpfs(m->root_node)) {
            uint8_t rmid = vfs_tmpfs_node_mount_id(m->root_node);
            if (rmid < VFS_MOUNT_CAPACITY
                && state->mounts[rmid].kind == VFS_MOUNT_KIND_MFS_BLK) {
                fstype = "mfs";
            } else if (rmid < VFS_MOUNT_CAPACITY
                       && state->mounts[rmid].kind == VFS_MOUNT_KIND_9P) {
                fstype = "9p";
            } else if (rmid < VFS_MOUNT_CAPACITY
                       && state->mounts[rmid].kind == VFS_MOUNT_KIND_VFAT) {
                fstype = "vfat";
            } else if (rmid < VFS_MOUNT_CAPACITY
                       && state->mounts[rmid].kind == VFS_MOUNT_KIND_EXT2) {
                fstype = "ext2";
            } else {
                fstype = "tmpfs";
            }
        } else {
            fstype = state->ext2_root ? "ext2" : (state->mfs_root ? "mfs" : "ramfs");
        }

        pos = mount_append_str(buf, cap, pos, m->source[0] != '\0' ? m->source : fstype);
        pos = mount_append_str(buf, cap, pos, " ");
        pos = mount_append_str(buf, cap, pos, m->target);
        pos = mount_append_str(buf, cap, pos, " ");
        pos = mount_append_str(buf, cap, pos, fstype);
        pos = mount_append_str(buf, cap, pos, " ");
        pos = format_mount_opts(state, i, buf, cap, pos);
        pos = mount_append_str(buf, cap, pos, " 0 0\n");
    }
    return pos;
}

static bool canonicalize_abs_path(const char *src, char *dst, size_t cap)
{
    size_t out = 0U;
    size_t i = 0U;

    if (src == NULL || src[0] != '/' || cap < 2U) {
        return false;
    }
    while (src[i] != '\0') {
        while (src[i] == '/') {
            ++i;
        }
        if (src[i] == '\0') {
            break;
        }
        size_t cs = i;

        while (src[i] != '\0' && src[i] != '/') {
            ++i;
        }
        size_t clen = i - cs;

        if ((clen == 1U && src[cs] == '.') || (clen == 2U && src[cs] == '.' && src[cs + 1U] == '.')) {
            return false;
        }
        if (out + 1U + clen >= cap) {
            return false;
        }
        dst[out++] = '/';
        for (size_t k = 0U; k < clen; ++k) {
            dst[out++] = src[cs + k];
        }
    }
    if (out == 0U) {
        dst[out++] = '/';
    }
    dst[out] = '\0';
    return true;
}

static bool parse_tmpfs_options(
    const char *opts,
    uint32_t *size_bytes_out,
    uint32_t *mode_out,
    bool *has_size_out,
    bool *has_mode_out
)
{
    size_t i = 0U;

    *size_bytes_out = VFS_TMPFS_DEFAULT_BYTES;
    *mode_out = UINT32_C(01777);
    *has_size_out = false;
    *has_mode_out = false;
    if (opts == NULL || opts[0] == '\0') {
        return true;
    }
    while (opts[i] != '\0') {
        size_t start = i;

        while (opts[i] != '\0' && opts[i] != ',') {
            ++i;
        }
        size_t len = i - start;

        if (len > 0U) {
            const char *tok = opts + start;

            if (len > 5U && tok[0] == 's' && tok[1] == 'i' && tok[2] == 'z'
                && tok[3] == 'e' && tok[4] == '=') {
                uint64_t val = 0U;
                size_t k = 5U;

                if (k >= len || tok[k] < '0' || tok[k] > '9') {
                    return false;
                }
                while (k < len && tok[k] >= '0' && tok[k] <= '9') {
                    val = val * 10U + (uint64_t)(tok[k] - '0');
                    if (val > UINT64_C(1048576)) {
                        return false;
                    }
                    ++k;
                }
                if (k < len) {
                    if (k + 1U != len) {
                        return false;
                    }
                    if (tok[k] == 'k' || tok[k] == 'K') {
                        val *= 1024U;
                    } else if (tok[k] == 'm' || tok[k] == 'M') {
                        val *= UINT64_C(1048576);
                    } else {
                        return false;
                    }
                }
                if (val == 0U || val > (uint64_t)VFS_TMPFS_BLOCK_CAPACITY * VFS_TRANSFER_MAX) {
                    return false;
                }
                *size_bytes_out = (uint32_t)val;
                *has_size_out = true;
            } else if (len > 5U && tok[0] == 'm' && tok[1] == 'o' && tok[2] == 'd'
                       && tok[3] == 'e' && tok[4] == '=') {
                uint32_t m = 0U;

                for (size_t k = 5U; k < len; ++k) {
                    if (tok[k] < '0' || tok[k] > '7') {
                        return false;
                    }
                    m = (m << 3) | (uint32_t)(tok[k] - '0');
                    if (m > VFS_MODE_PERMISSIONS) {
                        return false;
                    }
                }
                *mode_out = m;
                *has_mode_out = true;
            } else {
                return false;
            }
        }
        if (opts[i] == ',') {
            ++i;
        }
    }
    return true;
}

static bool wire_str_valid(const char *s, uint32_t len, size_t cap)
{
    if (len >= cap || s[len] != '\0') {
        return false;
    }
    for (uint32_t i = 0U; i < len; ++i) {
        if (s[i] == '\0') {
            return false;
        }
    }
    return true;
}

static bool mount_find_free_slot(const struct vfs_state *state, uint8_t *slot_out)
{
    for (uint8_t i = 1U; i < VFS_MOUNT_CAPACITY; ++i) {
        if (state->mounts[i].kind == VFS_MOUNT_KIND_FREE) {
            *slot_out = i;
            return true;
        }
    }
    return false;
}

static bool mount_reserve_two_vnodes(
    const struct vfs_state *state,
    size_t *slot_a,
    size_t *slot_b
)
{
    size_t found = 0U;

    for (size_t i = 0U; i < VFS_VNODE_CAPACITY && found < 2U; ++i) {
        if (state->vnodes[i].state == VFS_VNODE_FREE) {
            if (found == 0U) {
                *slot_a = i;
            } else {
                *slot_b = i;
            }
            ++found;
        }
    }
    return found == 2U;
}

static struct vfs_mount_wire vfs_mount_wire_scratch;
static char vfs_mount_canon_target[64];
static uint8_t vfs_mount_path_buf[128];

enum vfs_core_error vfs_mount_handle_mount(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    const struct vfs_process_record *proc = &state->processes[process_slot];
    struct vfs_mount_wire *wire_ptr = &vfs_mount_wire_scratch;
    #define wire (*wire_ptr)
    struct vfs_ramfs_response target_resp;
    struct vfs_ramfs_response source_resp;
    uint8_t target_mid = 0U;
    uint8_t source_mid = 0U;
    char *canon_target = vfs_mount_canon_target;
    enum vfs_result result = VFS_RESULT_OK;
    enum vfs_core_error error;

    vfs_zero_bytes(&target_resp, sizeof(target_resp));
    vfs_zero_bytes(&source_resp, sizeof(source_resp));

    if (
        request->descriptor != 0U || request->open_flags != 0U || request->mode != 0U
        || request->target_descriptor != 0U || request->command != 0U || request->argument != 0U
        || request->seek_offset != 0 || request->flags != 0U
        || request->path_length != sizeof(wire)
        || request->grant == 0U || request->grant == GRANT_NONE
        || UINT64_MAX - request->grant_offset < sizeof(wire)
    ) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (vfs_endpoint_has_tty_pending(state, request->source)) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    if (proc->euid != PM_CRED_UID_ROOT || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    vfs_zero_bytes(&wire, sizeof(wire));
    enum vfs_client_result cpy = io->client_copy(
        io->context, VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset,
        (uint8_t *)&wire, sizeof(wire)
    );
    if (cpy == VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    if (cpy != VFS_CLIENT_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (
        wire.reserved != 0U
        || (wire.flags & ~VFS_MOUNT_DEFINED_MASK) != 0U
        || !wire_str_valid(wire.fstype, wire.fstype_len, sizeof(wire.fstype))
        || !wire_str_valid(wire.source, wire.source_len, sizeof(wire.source))
        || !wire_str_valid(wire.target, wire.target_len, sizeof(wire.target))
        || !wire_str_valid(wire.options, wire.options_len, sizeof(wire.options))
        || wire.target_len == 0U
        || !canonicalize_abs_path(wire.target, canon_target, sizeof(vfs_mount_canon_target))
    ) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }

    bool is_remount = (wire.flags & VFS_MOUNT_REMOUNT) != 0U;
    bool is_bind = (wire.flags & VFS_MOUNT_BIND) != 0U;
    uint32_t sec_flags = wire.flags & VFS_MOUNT_SECURITY_MASK;
    uint32_t target_len_nul = wire.target_len + 1U;
    bool target_crossed_symlink = false;

    vfs_copy_bytes(vfs_mount_path_buf, wire.target, target_len_nul);
    error = vfs_namespace_lookup_mount_target(
        state, proc, vfs_mount_path_buf, target_len_nul,
        io, &target_resp, &result, &target_mid, &target_crossed_symlink
    );
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        if (error == VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (!vfs_mode_is_directory(target_resp.mode)) {
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_NOT_DIRECTORY, action);
        return VFS_CORE_OK;
    }

    if (is_remount) {
        struct vfs_mount *m = &state->mounts[target_mid];
        uint8_t caller_ns = state->container[process_slot].mnt_ns;
        uint32_t new_size = 0U;
        uint32_t ignored_mode = 0U;
        bool has_size = false;
        bool has_mode = false;

        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (m->kind == VFS_MOUNT_KIND_FREE || m->root_node != target_resp.node) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (caller_ns != 0U && (m->ns_mask & (uint8_t)~(UINT8_C(1) << caller_ns)) != 0U) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            return VFS_CORE_OK;
        }
        if (m->kind == VFS_MOUNT_KIND_BIND) {
            uint32_t backing = vfs_mount_flags(state, m->source_mount_id);

            if ((backing & ~sec_flags) != 0U) {
                vfs_prepare_result(
                    request,
                    ((backing & VFS_MOUNT_RDONLY) != 0U
                     && (sec_flags & VFS_MOUNT_RDONLY) == 0U)
                        ? VFS_RESULT_READ_ONLY
                        : VFS_RESULT_PERM,
                    action
                );
                return VFS_CORE_OK;
            }
        }
        if ((sec_flags & VFS_MOUNT_RDONLY) != 0U
            && !vfs_mount_is_readonly(state, target_mid)
            && mount_has_active_writers(state, target_mid)) {
            vfs_prepare_result(request, VFS_RESULT_BUSY, action);
            return VFS_CORE_OK;
        }
        if (wire.options_len > 0U) {
            if (m->kind != VFS_MOUNT_KIND_TMPFS
                || !parse_tmpfs_options(wire.options, &new_size, &ignored_mode, &has_size, &has_mode)) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (has_size) {
                if (!vfs_tmpfs_resize_instance(state, m->tmpfs_slot, new_size)) {
                    vfs_prepare_result(request, VFS_RESULT_BUSY, action);
                    return VFS_CORE_OK;
                }
                m->max_bytes = new_size;
            }
        }
        if (m->kind == VFS_MOUNT_KIND_MFS_BLK) {
            struct vfs_mfs_blk_vol *vol = &state->mfs_vols[m->tmpfs_slot];
            bool want_ro = (sec_flags & VFS_MOUNT_RDONLY) != 0U;

            if (!want_ro && vfs_blk_dev_is_readonly_ex(
                    state, (enum vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
                )) {
                vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
                return VFS_CORE_OK;
            }
            enum vfs_result rres = vfs_mfs_blk_set_readonly(
                state, io, m->tmpfs_slot, want_ro
            );
            if (rres != VFS_RESULT_OK) {
                vfs_prepare_result(request, rres, action);
                return VFS_CORE_OK;
            }
#if MICROS_VFS_BUILTIN_SECONDARY_FS
        } else if (m->kind == VFS_MOUNT_KIND_VFAT) {
            bool want_ro = (sec_flags & VFS_MOUNT_RDONLY) != 0U;
            enum vfs_result rres = vfs_vfat_set_readonly(
                state, io, m->tmpfs_slot, want_ro
            );
            if (rres != VFS_RESULT_OK) {
                vfs_prepare_result(request, rres, action);
                return VFS_CORE_OK;
            }
        } else if (m->kind == VFS_MOUNT_KIND_EXT2) {
            bool want_ro = (sec_flags & VFS_MOUNT_RDONLY) != 0U;
            enum vfs_result rres = vfs_ext2_set_readonly(
                state, io, m->tmpfs_slot, want_ro
            );
            if (rres != VFS_RESULT_OK) {
                vfs_prepare_result(request, rres, action);
                return VFS_CORE_OK;
            }
        } else if (m->kind == VFS_MOUNT_KIND_9P) {
            enum vfs_result rres = vfs_9p_set_readonly(
                state, m->tmpfs_slot, (sec_flags & VFS_MOUNT_RDONLY) != 0U
            );
            if (rres != VFS_RESULT_OK) {
                vfs_prepare_result(request, rres, action);
                return VFS_CORE_OK;
            }
#endif
        } else if (m->kind == VFS_MOUNT_KIND_USERFS) {
            if ((sec_flags & VFS_MOUNT_RDONLY) == 0U
                && m->tmpfs_slot < USERFS_SLOT_MAX
                && state->userfs_slots[m->tmpfs_slot].readonly != 0U) {
                vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
                return VFS_CORE_OK;
            }
        }
        m->flags = sec_flags;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }

    if (state->mounts[target_mid].kind == VFS_MOUNT_KIND_USERFS) {
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
        return VFS_CORE_OK;
    }

    /* Non-remount: disallow mounting over an already-mounted root! */
    if (target_resp.node == state->mounts[target_mid].root_node) {
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }

    uint8_t new_mid = 0U;
    size_t vslot_mp = 0U;
    size_t vslot_rt = 0U;

    if (!mount_find_free_slot(state, &new_mid)
        || !mount_reserve_two_vnodes(state, &vslot_mp, &vslot_rt)) {
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_NO_SPACE, action);
        return VFS_CORE_OK;
    }

    if (is_bind) {
        if (wire.source_len == 0U || wire.options_len != 0U) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        uint32_t src_len_nul = wire.source_len + 1U;

        vfs_copy_bytes(vfs_mount_path_buf, wire.source, src_len_nul);
        error = vfs_namespace_lookup_path_ex(
            state, proc, vfs_mount_path_buf, src_len_nul,
            false, 0U, false, false, NULL, io, &source_resp, &result, &source_mid
        );
        if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            if (error == VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        if (!vfs_mode_is_directory(source_resp.mode)
            || state->mounts[source_mid].kind == VFS_MOUNT_KIND_USERFS) {
            if (vfs_putnode(state, io, source_resp.node, 1U) != VFS_CORE_OK
                || vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(
                request,
                !vfs_mode_is_directory(source_resp.mode)
                    ? VFS_RESULT_NOT_DIRECTORY : VFS_RESULT_NOT_SUPPORTED,
                action
            );
            return VFS_CORE_OK;
        }
        size_t mp_vslot = 0U;
        size_t rt_vslot = 0U;

        if (vfs_namespace_integrate_vnode(state, &target_resp, vslot_mp, io, &mp_vslot)
                != VFS_CORE_OK
            || vfs_namespace_integrate_vnode(state, &source_resp, vslot_rt, io, &rt_vslot)
                != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        struct vfs_mount *m = &state->mounts[new_mid];

        vfs_zero_bytes(m, sizeof(*m));
        m->kind = VFS_MOUNT_KIND_BIND;
        m->parent_mount_id = target_mid;
        m->source_mount_id = source_mid;
        m->flags = vfs_mount_flags(state, source_mid) | sec_flags;
        m->mountpoint_node = target_resp.node;
        m->root_node = source_resp.node;
        m->mountpoint_vnode = (uint16_t)(mp_vslot + 1U);
        m->root_vnode = (uint16_t)(rt_vslot + 1U);
        m->ns_mask = (uint8_t)(UINT8_C(1) << state->container[process_slot].mnt_ns);
        mount_copy_str(m->source, sizeof(m->source), wire.source);
        mount_copy_str(m->target, sizeof(m->target), canon_target);
        if (target_crossed_symlink || target_mid != 0U) {
            state->indirect_mount_mask |= (uint16_t)(UINT16_C(1) << new_mid);
        }
        ++state->dynamic_mount_count;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }

    /* Check registered dynamic user-space filesystem servers first (ADR-0273)
     * so RS-supervised servers like /sbin/ext2fsd can serve -t ext2 <tag>
     * while unregistered block paths fall through to built-in mounts. */
    {
        uint8_t ufs_slot = 0U;
        bool ufs_ro = false;

        if (wire.source_len > 0U
            && vfs_userfs_find_registered_for_mount(state, wire.fstype, wire.source, &ufs_slot, &ufs_ro)) {
            uint64_t root_node = VFS_TMPFS_NODE_TAG
                | ((uint64_t)(new_mid & 0xfU) << 48)
                | (state->userfs_slots[ufs_slot].root_node_id & UINT64_C(0x0000ffffffffffff));
            struct vfs_mount *m = &state->mounts[new_mid];
            struct vfs_ramfs_response rt_resp;
            size_t mp_vslot = 0U;
            size_t rt_vslot = 0U;

            if (ufs_ro && (sec_flags & VFS_MOUNT_RDONLY) == 0U) {
                sec_flags |= VFS_MOUNT_RDONLY;
            }
            vfs_zero_bytes(m, sizeof(*m));
            m->kind = VFS_MOUNT_KIND_USERFS;
            m->parent_mount_id = target_mid;
            m->tmpfs_slot = ufs_slot;
            m->flags = sec_flags;
            m->mountpoint_node = target_resp.node;
            m->root_node = root_node;
            mount_copy_str(m->source, sizeof(m->source), wire.source);
            mount_copy_str(m->target, sizeof(m->target), canon_target);
            vfs_userfs_bind_mount(state, ufs_slot, new_mid);

            vfs_zero_bytes(&rt_resp, sizeof(rt_resp));
            rt_resp.result = RAMFS_RESULT_OK;
            rt_resp.node = root_node;
            rt_resp.mode = RAMFS_MODE_DIRECTORY | (ufs_ro ? UINT32_C(0555) : UINT32_C(0755));
            if (vfs_namespace_integrate_vnode(state, &target_resp, vslot_mp, io, &mp_vslot) != VFS_CORE_OK
                || vfs_namespace_integrate_vnode(state, &rt_resp, vslot_rt, io, &rt_vslot) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            m->mountpoint_vnode = (uint16_t)(mp_vslot + 1U);
            m->root_vnode = (uint16_t)(rt_vslot + 1U);
            m->ns_mask = (uint8_t)(UINT8_C(1) << state->container[process_slot].mnt_ns);
            if (target_crossed_symlink || target_mid != 0U) {
                state->indirect_mount_mask |= (uint16_t)(UINT16_C(1) << new_mid);
            }
            ++state->dynamic_mount_count;
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            return VFS_CORE_OK;
        }
    }

    if (mount_str_eq(wire.fstype, "tmpfs")) {
        uint32_t max_bytes = VFS_TMPFS_DEFAULT_BYTES;
        uint32_t root_mode = UINT32_C(01777);
        bool has_size = false;
        bool has_mode = false;

        if (!parse_tmpfs_options(wire.options, &max_bytes, &root_mode, &has_size, &has_mode)) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        uint8_t fs_slot = 0U;
        uint64_t root_node = 0U;
        uint32_t actual_mode = 0U;

        if (!vfs_tmpfs_create_instance(
                state, new_mid, max_bytes, root_mode, &fs_slot, &root_node, &actual_mode
            )) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_NO_SPACE, action);
            return VFS_CORE_OK;
        }
        struct vfs_mount *m = &state->mounts[new_mid];

        /* Publish mount slot first so integrate_vnode/tmpfs validation sees it live. */
        vfs_zero_bytes(m, sizeof(*m));
        m->kind = VFS_MOUNT_KIND_TMPFS;
        m->parent_mount_id = target_mid;
        m->tmpfs_slot = fs_slot;
        m->flags = sec_flags;
        m->mountpoint_node = target_resp.node;
        m->root_node = root_node;
        m->max_bytes = max_bytes;
        mount_copy_str(
            m->source, sizeof(m->source),
            wire.source_len > 0U ? wire.source : "tmpfs"
        );
        mount_copy_str(m->target, sizeof(m->target), canon_target);

        struct vfs_ramfs_response rt_resp = {
            .result = RAMFS_RESULT_OK,
            .node = root_node,
            .mode = actual_mode,
            .file_size = 0U,
            .position = 0U,
        };
        size_t mp_vslot = 0U;
        size_t rt_vslot = 0U;

        if (vfs_namespace_integrate_vnode(state, &target_resp, vslot_mp, io, &mp_vslot)
                != VFS_CORE_OK
            || vfs_namespace_integrate_vnode(state, &rt_resp, vslot_rt, io, &rt_vslot)
                != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        m->mountpoint_vnode = (uint16_t)(mp_vslot + 1U);
        m->root_vnode = (uint16_t)(rt_vslot + 1U);
        m->ns_mask = (uint8_t)(UINT8_C(1) << state->container[process_slot].mnt_ns);
        if (target_crossed_symlink || target_mid != 0U) {
            state->indirect_mount_mask |= (uint16_t)(UINT16_C(1) << new_mid);
        }
        ++state->dynamic_mount_count;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }

    if (mount_str_eq(wire.fstype, "mfs")
#if MICROS_VFS_BUILTIN_SECONDARY_FS
        || mount_str_eq(wire.fstype, "vfat")
        || mount_str_eq(wire.fstype, "ext2")
#endif
    ) {
        uint8_t blk_mkind =
#if MICROS_VFS_BUILTIN_SECONDARY_FS
            mount_str_eq(wire.fstype, "vfat") ? VFS_MOUNT_KIND_VFAT
            : mount_str_eq(wire.fstype, "ext2") ? VFS_MOUNT_KIND_EXT2
            :
#endif
            VFS_MOUNT_KIND_MFS_BLK;
        enum vfs_blk_dev_kind dev_kind = VFS_BLK_DEV_NONE;
        uint8_t dev_slot = 0U;
        bool want_ro = (sec_flags & VFS_MOUNT_RDONLY) != 0U;

        if (wire.source_len == 0U || wire.options_len != 0U) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (!vfs_blk_resolve_dev_path_ex(state, wire.source, &dev_kind, &dev_slot)) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_NO_DEVICE, action);
            return VFS_CORE_OK;
        }
        {
            enum vfs_result uv_res = VFS_RESULT_OK;
            uint8_t uv_req = SANDBOX_UNVEIL_READ | (want_ro ? 0U : SANDBOX_UNVEIL_WRITE);

            if (!vfs_sandbox_check_virtual_path(
                    state, process_slot, request,
                    (const uint8_t *)wire.source, wire.source_len + 1U, uv_req, io, &uv_res
                )) {
                if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                vfs_prepare_result(request, uv_res, action);
                return VFS_CORE_OK;
            }
        }
        if (vfs_blk_dev_is_busy_for_mount(state, dev_kind, dev_slot)) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_BUSY, action);
            return VFS_CORE_OK;
        }
        if (!want_ro && vfs_blk_dev_is_readonly_ex(state, dev_kind, dev_slot)) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            return VFS_CORE_OK;
        }
        uint8_t vol_slot = 0U;
        uint64_t root_node = 0U;
        uint32_t root_mode = 0U;
        uint64_t root_owner = 0U;
        enum vfs_result mres;

#if MICROS_VFS_BUILTIN_SECONDARY_FS
        if (blk_mkind == VFS_MOUNT_KIND_VFAT) {
            mres = vfs_vfat_mount(
                state, io, new_mid, dev_kind, dev_slot, want_ro,
                &vol_slot, &root_node, &root_mode, &root_owner
            );
        } else if (blk_mkind == VFS_MOUNT_KIND_EXT2) {
            mres = vfs_ext2_mount(
                state, io, new_mid, dev_kind, dev_slot, want_ro,
                &vol_slot, &root_node, &root_mode, &root_owner
            );
        } else
#endif
        {
            mres = vfs_mfs_blk_mount(
                state, io, new_mid, dev_kind, dev_slot, want_ro,
                &vol_slot, &root_node, &root_mode, &root_owner
            );
        }
        if (mres != VFS_RESULT_OK) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, mres, action);
            return VFS_CORE_OK;
        }
        struct vfs_mount *m = &state->mounts[new_mid];

        vfs_zero_bytes(m, sizeof(*m));
        m->kind = blk_mkind;
        m->parent_mount_id = target_mid;
        m->tmpfs_slot = vol_slot;
        m->flags = sec_flags;
        m->mountpoint_node = target_resp.node;
        m->root_node = root_node;
        mount_copy_str(m->source, sizeof(m->source), wire.source);
        mount_copy_str(m->target, sizeof(m->target), canon_target);

        struct vfs_ramfs_response rt_resp = {
            .result = RAMFS_RESULT_OK,
            .node = root_node,
            .mode = root_mode,
            .file_size = 0U,
            .position = root_owner,
        };
        size_t mp_vslot = 0U;
        size_t rt_vslot = 0U;

        if (vfs_namespace_integrate_vnode(state, &target_resp, vslot_mp, io, &mp_vslot)
                != VFS_CORE_OK
            || vfs_namespace_integrate_vnode(state, &rt_resp, vslot_rt, io, &rt_vslot)
                != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        m->mountpoint_vnode = (uint16_t)(mp_vslot + 1U);
        m->root_vnode = (uint16_t)(rt_vslot + 1U);
        m->ns_mask = (uint8_t)(UINT8_C(1) << state->container[process_slot].mnt_ns);
        if (target_crossed_symlink || target_mid != 0U) {
            state->indirect_mount_mask |= (uint16_t)(UINT16_C(1) << new_mid);
        }
        ++state->dynamic_mount_count;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }

#if MICROS_VFS_BUILTIN_SECONDARY_FS
    if (mount_str_eq(wire.fstype, "9p")) {
        bool want_ro = (sec_flags & VFS_MOUNT_RDONLY) != 0U;
        bool opts_ok = true;

        if (wire.source_len == 0U || wire.source_len > P9_MOUNT_TAG_MAX) {
            opts_ok = false;
        }
        if (opts_ok && wire.options_len != 0U) {
            const char *p = wire.options;

            while (*p != '\0') {
                size_t len = 0U;

                while (p[len] != '\0' && p[len] != ',') {
                    ++len;
                }
                if (len != 0U) {
                    char tok[32];

                    if (len >= sizeof(tok)) {
                        opts_ok = false;
                        break;
                    }
                    for (size_t k = 0U; k < len; ++k) {
                        tok[k] = p[k];
                    }
                    tok[len] = '\0';
                    if (!mount_str_eq(tok, "trans=virtio")
                        && !mount_str_eq(tok, "version=9p2000.L")) {
                        opts_ok = false;
                        break;
                    }
                }
                p += len;
                if (*p == ',') {
                    ++p;
                }
            }
        }
        if (!opts_ok) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        uint8_t vol_slot = 0U;
        uint64_t root_node = 0U;
        uint32_t root_mode = 0U;
        uint64_t root_owner = 0U;
        enum vfs_result mres = vfs_9p_mount(
            state, io, new_mid, wire.source, want_ro,
            &vol_slot, &root_node, &root_mode, &root_owner
        );

        if (mres != VFS_RESULT_OK) {
            if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, mres, action);
            return VFS_CORE_OK;
        }
        struct vfs_mount *m = &state->mounts[new_mid];

        vfs_zero_bytes(m, sizeof(*m));
        m->kind = VFS_MOUNT_KIND_9P;
        m->parent_mount_id = target_mid;
        m->tmpfs_slot = vol_slot;
        m->flags = sec_flags;
        m->mountpoint_node = target_resp.node;
        m->root_node = root_node;
        mount_copy_str(m->source, sizeof(m->source), wire.source);
        mount_copy_str(m->target, sizeof(m->target), canon_target);

        struct vfs_ramfs_response rt_resp = {
            .result = RAMFS_RESULT_OK,
            .node = root_node,
            .mode = root_mode,
            .file_size = 0U,
            .position = root_owner,
        };
        size_t mp_vslot = 0U;
        size_t rt_vslot = 0U;

        if (vfs_namespace_integrate_vnode(state, &target_resp, vslot_mp, io, &mp_vslot)
                != VFS_CORE_OK
            || vfs_namespace_integrate_vnode(state, &rt_resp, vslot_rt, io, &rt_vslot)
                != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        m->mountpoint_vnode = (uint16_t)(mp_vslot + 1U);
        m->root_vnode = (uint16_t)(rt_vslot + 1U);
        m->ns_mask = (uint8_t)(UINT8_C(1) << state->container[process_slot].mnt_ns);
        if (target_crossed_symlink || target_mid != 0U) {
            state->indirect_mount_mask |= (uint16_t)(UINT16_C(1) << new_mid);
        }
        ++state->dynamic_mount_count;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }
#endif

    if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
    return VFS_CORE_OK;
    #undef wire
}

enum vfs_core_error vfs_mount_handle_umount(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    const struct vfs_process_record *proc = &state->processes[process_slot];
    struct vfs_ramfs_response target_resp;
    uint8_t target_mid = 0U;
    enum vfs_result result = VFS_RESULT_OK;
    enum vfs_core_error error;

    vfs_zero_bytes(&target_resp, sizeof(target_resp));

    if (
        request->descriptor != 0U || request->open_flags != 0U || request->mode != 0U
        || request->target_descriptor != 0U || request->command != 0U || request->argument != 0U
        || request->seek_offset != 0 || request->count != 0U || request->flags != 0U
        || request->path_length < 2U || request->path_length > VFS_PATH_MAX
        || request->grant == 0U || request->grant == GRANT_NONE
    ) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (vfs_endpoint_has_tty_pending(state, request->source)) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    if (proc->euid != PM_CRED_UID_ROOT || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        if (error == VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    error = vfs_namespace_lookup_path_ex(
        state, proc, state->client_page, request->path_length,
        false, 0U, false, false, NULL, io, &target_resp, &result, &target_mid
    );
    state->client_page_owner = VFS_PAGE_FREE;
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        if (error == VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (target_mid == 0U) {
        vfs_prepare_result(
            request,
            target_resp.node == state->mounts[0].root_node
                ? VFS_RESULT_BUSY : VFS_RESULT_MALFORMED,
            action
        );
        return VFS_CORE_OK;
    }
    struct vfs_mount *m = &state->mounts[target_mid];
    uint8_t caller_ns = state->container[process_slot].mnt_ns;
    uint8_t ns_bit = (uint8_t)(UINT8_C(1) << caller_ns);

    if (m->kind == VFS_MOUNT_KIND_FREE || target_resp.node != m->root_node
        || (m->ns_mask & ns_bit) == 0U) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if ((m->ns_mask & (uint8_t)~ns_bit) != 0U) {
        for (uint8_t i = 1U; i < VFS_MOUNT_CAPACITY; ++i) {
            const struct vfs_mount *other = &state->mounts[i];

            if (other->kind != VFS_MOUNT_KIND_FREE && i != target_mid
                && (other->ns_mask & ns_bit) != 0U
                && (other->parent_mount_id == target_mid
                    || (other->kind == VFS_MOUNT_KIND_BIND
                        && other->source_mount_id == target_mid))) {
                vfs_prepare_result(request, VFS_RESULT_BUSY, action);
                return VFS_CORE_OK;
            }
        }
        for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
            const struct vfs_process_record *pr = &state->processes[p];

            if (pr->state != VFS_PROCESS_ACTIVE
                || state->container[p].mnt_ns != caller_ns) {
                continue;
            }
            if (pr->root_mount_id == target_mid || pr->cwd_mount_id == target_mid) {
                vfs_prepare_result(request, VFS_RESULT_BUSY, action);
                return VFS_CORE_OK;
            }
            for (size_t pin = 0U; pin < VFS_MAP_PIN_CAPACITY; ++pin) {
                uint16_t raw = pr->map_pins[pin];

                if (raw == 0U) {
                    continue;
                }
                uint8_t pmid = (uint8_t)((raw & VFS_MAP_PIN_MOUNT_MASK)
                                         >> VFS_MAP_PIN_MOUNT_SHIFT);
                uint16_t vref = (uint16_t)(raw & VFS_MAP_PIN_VNODE_MASK);

                if (pmid == target_mid || mount_vnode_belongs_to_tmpfs(state, vref, target_mid)) {
                    vfs_prepare_result(request, VFS_RESULT_BUSY, action);
                    return VFS_CORE_OK;
                }
            }
            for (size_t fd = 0U; fd < VFS_DESCRIPTOR_CAPACITY; ++fd) {
                uint16_t fref = pr->descriptors[fd];

                if (fref != 0U && fref <= VFS_OPEN_FILE_CAPACITY) {
                    const struct vfs_open_file *of = &state->open_files[fref - 1U];

                    if (of->state == VFS_OPEN_FILE_ACTIVE
                        && ((of->kind == VFS_OBJECT_RAMFS && of->mount_id == target_mid)
                            || (of->kind == VFS_OBJECT_PIPE && of->pipe_mount_id == target_mid)
                            || (of->kind == VFS_OBJECT_VIRTUAL
                                && of->virt_subkind == VFS_VIRT_SUB_USERFS
                                && of->special < VFS_USERFS_HANDLE_CAP
                                && state->userfs_handles[of->special].in_use != 0U
                                && state->userfs_handles[of->special].mount_id == target_mid))) {
                        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
                        return VFS_CORE_OK;
                    }
                }
            }
        }
        m->ns_mask &= (uint8_t)~ns_bit;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }
    if (mount_is_busy(state, target_mid)) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    uint8_t was_kind = m->kind;
    uint8_t fs_slot = m->tmpfs_slot;
    uint16_t rt_vnode = m->root_vnode;
    uint16_t mp_vnode = m->mountpoint_vnode;

    /* Detach vnode pins first while mount->kind is still active so tmpfs PUTNODE resolves cleanly. */
    m->root_vnode = 0U;
    m->mountpoint_vnode = 0U;
    if (
        vfs_release_vnode_reference(state, (size_t)(rt_vnode - 1U), io) != VFS_CORE_OK
        || vfs_release_vnode_reference(state, (size_t)(mp_vnode - 1U), io) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (was_kind == VFS_MOUNT_KIND_TMPFS) {
        vfs_tmpfs_destroy_instance(state, fs_slot);
    } else if (was_kind == VFS_MOUNT_KIND_MFS_BLK) {
        (void)vfs_mfs_blk_unmount(state, io, fs_slot);
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    } else if (was_kind == VFS_MOUNT_KIND_9P) {
        (void)vfs_9p_unmount(state, io, fs_slot);
    } else if (was_kind == VFS_MOUNT_KIND_VFAT) {
        (void)vfs_vfat_unmount(state, io, fs_slot);
    } else if (was_kind == VFS_MOUNT_KIND_EXT2) {
        (void)vfs_ext2_unmount(state, io, fs_slot);
#endif
    } else if (was_kind == VFS_MOUNT_KIND_USERFS) {
        if (vfs_userfs_unbind_mount(state, fs_slot, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    vfs_zero_bytes(m, sizeof(*m));
    state->indirect_mount_mask &= (uint16_t)~(UINT16_C(1) << target_mid);
    if (state->dynamic_mount_count > 0U) {
        --state->dynamic_mount_count;
    }
    if (state->dynamic_mount_count == 0U) {
        state->indirect_mount_mask = 0U;
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    return VFS_CORE_OK;
}

static uint32_t swap_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static uint64_t swap_read_u64_le(const uint8_t *b)
{
    return (uint64_t)swap_read_u32_le(b)
        | ((uint64_t)swap_read_u32_le(b + 4) << 32);
}

static uint64_t swap_header_checksum(const uint8_t hdr[VFS_TRANSFER_MAX])
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);

    for (size_t i = 0U; i < 16U; ++i) {
        h ^= (uint64_t)hdr[i];
        h *= UINT64_C(0x100000001b3);
    }
    for (size_t i = VM_SWAP_MAGIC_OFFSET;
         i < VM_SWAP_MAGIC_OFFSET + VM_SWAP_MAGIC_LEN; ++i) {
        h ^= (uint64_t)hdr[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

static bool swap_validate_header(
    const uint8_t hdr[VFS_TRANSFER_MAX],
    uint64_t file_size,
    uint32_t *swap_pages_out
)
{
    static const char magic[VM_SWAP_MAGIC_LEN] = VM_SWAP_MAGIC;
    uint32_t ver = swap_read_u32_le(hdr + 0);
    uint32_t page_size = swap_read_u32_le(hdr + 4);
    uint32_t pages = swap_read_u32_le(hdr + 8);
    uint32_t flags = swap_read_u32_le(hdr + 12);
    uint64_t csum = swap_read_u64_le(hdr + 16);

    for (size_t i = 0U; i < VM_SWAP_MAGIC_LEN; ++i) {
        if (hdr[VM_SWAP_MAGIC_OFFSET + i] != (uint8_t)magic[i]) {
            return false;
        }
    }
    if (
        ver != VM_SWAP_HEADER_VERSION
        || page_size != VM_DYNAMIC_PAGE_SIZE
        || pages == 0U
        || pages > VM_SWAP_MAX_SLOTS
        || flags != 0U
        || csum != swap_header_checksum(hdr)
        || file_size < (uint64_t)(pages + 1U) * VM_DYNAMIC_PAGE_SIZE
    ) {
        return false;
    }
    *swap_pages_out = pages;
    return true;
}

static bool swap_node_open_writable(const struct vfs_state *state, uint64_t node)
{
    for (size_t i = 0U; i < VFS_OPEN_FILE_CAPACITY; ++i) {
        const struct vfs_open_file *f = &state->open_files[i];

        if (f->state == VFS_OPEN_FILE_ACTIVE
            && f->kind == VFS_OBJECT_RAMFS
            && f->vnode > 0U && f->vnode <= VFS_VNODE_CAPACITY
            && state->vnodes[f->vnode - 1U].node == node
            && (f->access & VFS_ACCESS_WRITE) != 0U) {
            return true;
        }
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        const struct vfs_process_record *proc = &state->processes[p];

        if (proc->state != VFS_PROCESS_ACTIVE) {
            continue;
        }
        for (size_t pin = 0U; pin < VFS_MAP_PIN_CAPACITY; ++pin) {
            uint16_t raw = proc->map_pins[pin];
            uint16_t vref;

            if ((raw & VFS_MAP_PIN_WRITABLE) == 0U) {
                continue;
            }
            vref = (uint16_t)(raw & VFS_MAP_PIN_VNODE_MASK);
            if (vref > 0U && vref <= VFS_VNODE_CAPACITY
                && state->vnodes[vref - 1U].node == node) {
                return true;
            }
        }
    }
    return false;
}

enum vfs_core_error vfs_mount_handle_swapon(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    const struct vfs_process_record *proc = &state->processes[process_slot];
    struct vfs_ramfs_response target_resp;
    uint8_t target_mid = 0U;
    enum vfs_result result = VFS_RESULT_OK;
    enum vfs_core_error error;

    vfs_zero_bytes(&target_resp, sizeof(target_resp));
    char saved_path[64];
    int32_t priority = -2;
    uint32_t swap_pages = 0U;
    grant_t hdr_grant = GRANT_NONE;
    grant_t map_grant = GRANT_NONE;

    if (
        request->descriptor != 0U || request->open_flags != 0U || request->mode != 0U
        || request->target_descriptor != 0U || request->command != 0U
        || request->seek_offset != 0 || request->count != 0U || request->flags != 0U
        || (request->argument & ~UINT32_C(0xffff)) != 0U
        || request->path_length < 2U || request->path_length > VFS_PATH_MAX
        || request->grant == 0U || request->grant == GRANT_NONE
    ) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if ((request->argument & UINT32_C(0x8000)) != 0U) {
        priority = (int32_t)(request->argument & UINT32_C(0x7fff));
    }
    if (vfs_endpoint_has_tty_pending(state, request->source)) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    if (proc->euid != PM_CRED_UID_ROOT || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (!state->mfs_root || io == NULL || io->vm_swap_ctl == NULL
        || io->backend_grant_create == NULL || io->backend_grant_revoke == NULL
        || io->ramfs_call == NULL) {
        vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
        return VFS_CORE_OK;
    }
    if (state->swap_active) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    if (vfs_mount_is_readonly(state, 0U)) {
        vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
        return VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        if (error == VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (state->client_page[0] != '/'
        || !canonicalize_abs_path((const char *)state->client_page, saved_path, sizeof(saved_path))) {
        mount_copy_str(saved_path, sizeof(saved_path), (const char *)state->client_page);
    }
    error = vfs_namespace_lookup_path_ex(
        state, proc, state->client_page, request->path_length,
        false, 0U, false, false, NULL, io, &target_resp, &result, &target_mid
    );
    state->client_page_owner = VFS_PAGE_FREE;
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        if (error == VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (
        target_mid != 0U
        || (target_resp.mode & RAMFS_MODE_TYPE_MASK) != RAMFS_MODE_REGULAR
        || target_resp.file_size < 2U * VM_DYNAMIC_PAGE_SIZE
    ) {
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (swap_node_open_writable(state, target_resp.node)
        || vfs_blk_node_is_pinned(state, target_resp.node)) {
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }

    /* Read block 0 swap header from MFS into backend_page. */
    vfs_zero_bytes(state->backend_page, sizeof(state->backend_page));
    enum vfs_backend_grant_result gr = io->backend_grant_create(
        io->context, state->ramfs_endpoint, state->backend_page,
        VM_DYNAMIC_PAGE_SIZE, GRANT_PERMISSION_WRITE, &hdr_grant
    );
    if (gr != VFS_BACKEND_GRANT_OK || hdr_grant == GRANT_NONE) {
        (void)vfs_putnode(state, io, target_resp.node, 1U);
        vfs_prepare_result(request, VFS_RESULT_NO_SPACE, action);
        return VFS_CORE_OK;
    }
    struct vfs_ramfs_request read_req;
    struct vfs_ramfs_response read_resp;
    enum vfs_backend_status st;

    vfs_zero_bytes(&read_req, sizeof(read_req));
    read_req.operation = VFS_RAMFS_READ;
    read_req.node = target_resp.node;
    read_req.file_offset = 0U;
    read_req.file_size = target_resp.file_size;
    read_req.grant = hdr_grant;
    read_req.count = VM_DYNAMIC_PAGE_SIZE;
    vfs_zero_bytes(&read_resp, sizeof(read_resp));
    st = io->ramfs_call(io->context, &read_req, &read_resp);
    (void)io->backend_grant_revoke(io->context, hdr_grant);
    if (st != VFS_BACKEND_OK) {
        (void)vfs_putnode(state, io, target_resp.node, 1U);
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (read_resp.result != RAMFS_RESULT_OK
        || read_resp.count != VM_DYNAMIC_PAGE_SIZE
        || !swap_validate_header(state->backend_page, target_resp.file_size, &swap_pages)) {
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }

    /* Stream physical 4 KiB disk blocks in <=1024-slot (4 KiB) chunks from MFS to VM. */
    uint32_t mapped_slots = 0U;
    bool mfs_pinned = false;
    bool vm_staged = false;
    enum vfs_result fail_result = VFS_RESULT_OK;

    while (mapped_slots < swap_pages) {
        uint32_t chunk_slots = swap_pages - mapped_slots;
        uint32_t chunk_bytes;
        uint32_t vm_loaded = 0U;

        if (chunk_slots > VM_SWAP_CHUNK_MAX_SLOTS) {
            chunk_slots = VM_SWAP_CHUNK_MAX_SLOTS;
        }
        chunk_bytes = chunk_slots * 4U;
        vfs_zero_bytes(state->backend_page, sizeof(state->backend_page));
        gr = io->backend_grant_create(
            io->context, state->ramfs_endpoint, state->backend_page,
            chunk_bytes, GRANT_PERMISSION_WRITE, &map_grant
        );
        if (gr != VFS_BACKEND_GRANT_OK || map_grant == GRANT_NONE) {
            fail_result = VFS_RESULT_NO_SPACE;
            break;
        }
        struct vfs_ramfs_request map_req = {
            .operation = VFS_RAMFS_SWAP_MAP,
            .node = target_resp.node,
            .file_offset = (uint64_t)mapped_slots,
            .cursor = (uint64_t)swap_pages,
            .grant = map_grant,
            .length = chunk_bytes,
            .count = chunk_slots,
        };
        struct vfs_ramfs_response map_resp;

        vfs_zero_bytes(&map_resp, sizeof(map_resp));
        st = io->ramfs_call(io->context, &map_req, &map_resp);
        (void)io->backend_grant_revoke(io->context, map_grant);
        map_grant = GRANT_NONE;
        if (st != VFS_BACKEND_OK) {
            if (vm_staged) {
                (void)io->vm_swap_ctl(io->context, VM_SWAP_CTL_ABORT, NULL, 0U, NULL);
            }
            (void)vfs_putnode(state, io, target_resp.node, 1U);
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (map_resp.result != RAMFS_RESULT_OK) {
            fail_result = map_resp.failure == VFS_RESULT_BUSY
                ? VFS_RESULT_BUSY
                : (map_resp.failure == VFS_RESULT_IO
                    ? VFS_RESULT_IO : VFS_RESULT_MALFORMED);
            break;
        }
        if (mapped_slots + chunk_slots == swap_pages) {
            mfs_pinned = true;
        }

        struct vm_swap_chunk_desc chunk_desc = {
            .disk_blocks = (const uint32_t *)state->backend_page,
            .slot_count = chunk_slots,
            .start_slot = mapped_slots,
            .total_slots = swap_pages,
        };
        result = io->vm_swap_ctl(
            io->context, VM_SWAP_CTL_LOAD_CHUNK, &chunk_desc, 0U, &vm_loaded
        );
        if (result != VFS_RESULT_OK) {
            fail_result = result;
            break;
        }
        vm_staged = true;
        mapped_slots += chunk_slots;
    }

    if (fail_result == VFS_RESULT_OK) {
        uint32_t vm_pages = 0U;

        result = io->vm_swap_ctl(
            io->context, VM_SWAP_CTL_ACTIVATE, NULL, swap_pages, &vm_pages
        );
        if (result != VFS_RESULT_OK) {
            fail_result = result;
        }
    }

    if (fail_result != VFS_RESULT_OK) {
        if (vm_staged) {
            (void)io->vm_swap_ctl(io->context, VM_SWAP_CTL_ABORT, NULL, 0U, NULL);
        }
        if (mfs_pinned) {
            struct vfs_ramfs_request unpin_req;
            struct vfs_ramfs_response unpin_resp;

            vfs_zero_bytes(&unpin_req, sizeof(unpin_req));
            unpin_req.operation = VFS_RAMFS_SWAP_UNPIN;
            unpin_req.node = target_resp.node;
            vfs_zero_bytes(&unpin_resp, sizeof(unpin_resp));
            (void)io->ramfs_call(io->context, &unpin_req, &unpin_resp);
        }
        if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, fail_result, action);
        return VFS_CORE_OK;
    }

    state->swap_active = true;
    state->swap_priority = priority;
    state->swap_pages = swap_pages;
    state->swap_node = target_resp.node;
    mount_copy_str(state->swap_path, sizeof(state->swap_path), saved_path);
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_mount_handle_swapoff(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    const struct vfs_process_record *proc = &state->processes[process_slot];
    struct vfs_ramfs_response target_resp;
    uint8_t target_mid = 0U;
    enum vfs_result result = VFS_RESULT_OK;
    enum vfs_core_error error;

    vfs_zero_bytes(&target_resp, sizeof(target_resp));

    if (
        request->descriptor != 0U || request->open_flags != 0U || request->mode != 0U
        || request->target_descriptor != 0U || request->command != 0U || request->argument != 0U
        || request->seek_offset != 0 || request->count != 0U || request->flags != 0U
        || request->path_length < 2U || request->path_length > VFS_PATH_MAX
        || request->grant == 0U || request->grant == GRANT_NONE
    ) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (vfs_endpoint_has_tty_pending(state, request->source)) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    if (proc->euid != PM_CRED_UID_ROOT || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (!state->mfs_root || io == NULL || io->vm_swap_ctl == NULL || io->ramfs_call == NULL) {
        vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
        return VFS_CORE_OK;
    }
    if (!state->swap_active) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        if (error == VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    error = vfs_namespace_lookup_path_ex(
        state, proc, state->client_page, request->path_length,
        false, 0U, false, false, NULL, io, &target_resp, &result, &target_mid
    );
    state->client_page_owner = VFS_PAGE_FREE;
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        if (error == VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (vfs_putnode(state, io, target_resp.node, 1U) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (target_mid != 0U || target_resp.node != state->swap_node) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }

    uint32_t unused_val = 0U;
    result = io->vm_swap_ctl(io->context, VM_SWAP_CTL_OFF, NULL, 0U, &unused_val);
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }

    struct vfs_ramfs_request unpin_req;
    struct vfs_ramfs_response unpin_resp;

    vfs_zero_bytes(&unpin_req, sizeof(unpin_req));
    unpin_req.operation = VFS_RAMFS_SWAP_UNPIN;
    unpin_req.node = state->swap_node;
    vfs_zero_bytes(&unpin_resp, sizeof(unpin_resp));

    if (io->ramfs_call(io->context, &unpin_req, &unpin_resp) != VFS_BACKEND_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_putnode(state, io, state->swap_node, 1U) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->swap_active = false;
    state->swap_priority = 0;
    state->swap_pages = 0U;
    state->swap_node = 0U;
    vfs_zero_bytes(state->swap_path, sizeof(state->swap_path));
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    return VFS_CORE_OK;
}

static enum vfs_core_error destroy_single_mount(
    struct vfs_state *state,
    uint8_t mid,
    const struct vfs_io *io
)
{
    struct vfs_mount *m = &state->mounts[mid];
    uint8_t was_kind = m->kind;
    uint8_t fs_slot = m->tmpfs_slot;
    uint16_t rt_vnode = m->root_vnode;
    uint16_t mp_vnode = m->mountpoint_vnode;

    m->root_vnode = 0U;
    m->mountpoint_vnode = 0U;
    if (
        (rt_vnode != 0U
         && vfs_release_vnode_reference(state, (size_t)(rt_vnode - 1U), io) != VFS_CORE_OK)
        || (mp_vnode != 0U
            && vfs_release_vnode_reference(state, (size_t)(mp_vnode - 1U), io) != VFS_CORE_OK)
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (was_kind == VFS_MOUNT_KIND_TMPFS) {
        vfs_tmpfs_destroy_instance(state, fs_slot);
    } else if (was_kind == VFS_MOUNT_KIND_MFS_BLK) {
        (void)vfs_mfs_blk_unmount(state, io, fs_slot);
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    } else if (was_kind == VFS_MOUNT_KIND_9P) {
        (void)vfs_9p_unmount(state, io, fs_slot);
    } else if (was_kind == VFS_MOUNT_KIND_VFAT) {
        (void)vfs_vfat_unmount(state, io, fs_slot);
    } else if (was_kind == VFS_MOUNT_KIND_EXT2) {
        (void)vfs_ext2_unmount(state, io, fs_slot);
#endif
    } else if (was_kind == VFS_MOUNT_KIND_USERFS) {
        if (vfs_userfs_unbind_mount(state, fs_slot, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    vfs_zero_bytes(m, sizeof(*m));
    state->indirect_mount_mask &= (uint16_t)~(UINT16_C(1) << mid);
    if (state->dynamic_mount_count > 0U) {
        --state->dynamic_mount_count;
    }
    if (state->dynamic_mount_count == 0U) {
        state->indirect_mount_mask = 0U;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error reap_detached_mounts(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    bool progress = true;

    while (progress && state->dynamic_mount_count > 0U) {
        progress = false;
        for (uint8_t mid = 1U; mid < VFS_MOUNT_CAPACITY; ++mid) {
            struct vfs_mount *m = &state->mounts[mid];

            if (m->kind == VFS_MOUNT_KIND_FREE || m->ns_mask != 0U) {
                continue;
            }
            if (mount_is_busy(state, mid)) {
                continue;
            }
            if (destroy_single_mount(state, mid, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            progress = true;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error release_mnt_ns_if_unused(
    struct vfs_state *state,
    uint8_t ns,
    const struct vfs_io *io
)
{
    if (ns == 0U || ns >= MNT_NS_CAPACITY) {
        return reap_detached_mounts(state, io);
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        if (state->processes[p].state == VFS_PROCESS_ACTIVE
            && state->container[p].mnt_ns == ns) {
            return reap_detached_mounts(state, io);
        }
    }
    uint8_t bit = (uint8_t)(UINT8_C(1) << ns);

    for (uint8_t mid = 1U; mid < VFS_MOUNT_CAPACITY; ++mid) {
        if (state->mounts[mid].kind != VFS_MOUNT_KIND_FREE) {
            state->mounts[mid].ns_mask &= (uint8_t)~bit;
        }
    }
    state->mnt_ns_used_mask &= (uint8_t)~bit;
    return reap_detached_mounts(state, io);
}

void vfs_container_init_process(
    struct vfs_state *state,
    size_t process_slot,
    uint64_t semantic_pid
)
{
    if (state == NULL || process_slot >= VFS_PROCESS_CAPACITY) {
        return;
    }
    vfs_zero_bytes(&state->container[process_slot], sizeof(state->container[process_slot]));
    state->container[process_slot].ns_pid = semantic_pid;
}

void vfs_container_copy_process(
    struct vfs_state *state,
    size_t child_slot,
    size_t parent_slot,
    uint64_t child_semantic_pid
)
{
    if (state == NULL || child_slot >= VFS_PROCESS_CAPACITY
        || parent_slot >= VFS_PROCESS_CAPACITY) {
        return;
    }
    state->container[child_slot] = state->container[parent_slot];
    state->container[child_slot].ns_pid = child_semantic_pid;
}

static struct net_config_req vfs_mount_netns_req;

static bool vfs_netns_notify_net(
    const struct vfs_state *state,
    const struct vfs_io *io,
    uint32_t cmd,
    uint8_t ns
)
{
    if (state == NULL || io == NULL || io->net_config == NULL || state->net_endpoint == 0U) {
        return true;
    }
    vfs_zero_bytes(&vfs_mount_netns_req, sizeof(vfs_mount_netns_req));
    vfs_mount_netns_req.version = NET_PROTOCOL_VERSION;
    vfs_mount_netns_req.cmd = cmd;
    vfs_mount_netns_req.u8_a = ns;
    vfs_mount_netns_req.caller_net_ns = 0U;
    return io->net_config(io->context, &vfs_mount_netns_req, NULL) == VFS_RESULT_OK;
}

void vfs_container_release_net_ns_if_unused(
    struct vfs_state *state,
    uint8_t ns,
    const struct vfs_io *io
)
{
    if (state == NULL || ns == 0U || ns >= NET_NS_CAPACITY) {
        return;
    }
    uint8_t bit = (uint8_t)(UINT8_C(1) << ns);

    if ((state->net_ns_used_mask & bit) == 0U) {
        return;
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        if (state->processes[p].state == VFS_PROCESS_ACTIVE
            && state->container[p].net_ns == ns) {
            return;
        }
    }
    for (size_t s = 0U; s < VFS_SOCKET_CAPACITY; ++s) {
        if (state->sockets[s].state != VFS_SOCK_FREE
            && state->sockets[s].net_handle != 0U
            && state->sockets[s].net_ns == ns) {
            return;
        }
    }
    state->net_ns_used_mask &= (uint8_t)~bit;
    (void)vfs_netns_notify_net(state, io, NET_CFG_NETNS_DESTROY, ns);
}

enum vfs_core_error vfs_container_release_process(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io
)
{
    if (state == NULL || process_slot >= VFS_PROCESS_CAPACITY) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    uint8_t old_mnt = state->container[process_slot].mnt_ns;
    uint8_t old_net = state->container[process_slot].net_ns;

    vfs_zero_bytes(&state->container[process_slot], sizeof(state->container[process_slot]));
    vfs_container_release_net_ns_if_unused(state, old_net, io);
    return release_mnt_ns_if_unused(state, old_mnt, io);
}

static void unpack_u64_le_bytes(uint64_t v, char out[8])
{
    for (size_t i = 0U; i < 8U; ++i) {
        out[i] = (char)((v >> (i * 8U)) & UINT64_C(0xff));
    }
}

enum vfs_core_error vfs_container_handle_sync(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
)
{
    if (state->phase != VFS_PHASE_MOUNTED) {
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
        return VFS_CORE_OK;
    }
    uint32_t sub_op = (uint32_t)(request->lifecycle_token & UINT64_C(0xffffffff));
    uint32_t hi = (uint32_t)(request->lifecycle_token >> 32);

    switch (sub_op) {
    case VFS_CONTAINER_UNSHARE_MNT: {
        size_t pslot = 0U;
        bool also_net = (request->semantic_pid != 0U);

        if (!vfs_find_process(state, (endpoint_t)hi, &pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        if (vfs_process_is_chrooted(state, pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_ACCESS, action);
            return VFS_CORE_OK;
        }
        uint8_t old_ns = state->container[pslot].mnt_ns;
        uint8_t new_ns = MNT_NS_CAPACITY;

        for (uint8_t cand = 1U; cand < MNT_NS_CAPACITY; ++cand) {
            if ((state->mnt_ns_used_mask & (uint8_t)(UINT8_C(1) << cand)) == 0U) {
                new_ns = cand;
                break;
            }
        }
        if (new_ns >= MNT_NS_CAPACITY) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_NO_SPACE, action);
            return VFS_CORE_OK;
        }
        uint8_t old_net = state->container[pslot].net_ns;
        uint8_t new_net = old_net;

        if (also_net) {
            new_net = NET_NS_CAPACITY;
            for (uint8_t cand = 1U; cand < NET_NS_CAPACITY; ++cand) {
                if ((state->net_ns_used_mask & (uint8_t)(UINT8_C(1) << cand)) == 0U) {
                    new_net = cand;
                    break;
                }
            }
            if (new_net >= NET_NS_CAPACITY) {
                vfs_prepare_control_result(request, VFS_CONTROL_RESULT_NO_SPACE, action);
                return VFS_CORE_OK;
            }
            if (!vfs_netns_notify_net(state, io, NET_CFG_NETNS_CREATE, new_net)) {
                vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
                return VFS_CORE_OK;
            }
        }
        uint8_t old_bit = (uint8_t)(UINT8_C(1) << old_ns);
        uint8_t new_bit = (uint8_t)(UINT8_C(1) << new_ns);

        state->mnt_ns_used_mask |= new_bit;
        for (uint8_t mid = 1U; mid < VFS_MOUNT_CAPACITY; ++mid) {
            if (state->mounts[mid].kind != VFS_MOUNT_KIND_FREE
                && (state->mounts[mid].ns_mask & old_bit) != 0U) {
                state->mounts[mid].ns_mask |= new_bit;
            }
        }
        state->container[pslot].mnt_ns = new_ns;
        if (also_net) {
            state->net_ns_used_mask |= (uint8_t)(UINT8_C(1) << new_net);
            state->container[pslot].net_ns = new_net;
            vfs_container_release_net_ns_if_unused(state, old_net, io);
        }
        if (release_mnt_ns_if_unused(state, old_ns, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        action->descriptor_token = also_net
            ? ((uint64_t)new_ns | ((uint64_t)new_net << 8))
            : (uint64_t)new_ns;
        return VFS_CORE_OK;
    }
    case VFS_CONTAINER_UNSHARE_NET: {
        size_t pslot = 0U;

        if (!vfs_find_process(state, (endpoint_t)hi, &pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        if (vfs_process_is_chrooted(state, pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_ACCESS, action);
            return VFS_CORE_OK;
        }
        uint8_t old_net = state->container[pslot].net_ns;
        uint8_t new_net = NET_NS_CAPACITY;

        for (uint8_t cand = 1U; cand < NET_NS_CAPACITY; ++cand) {
            if ((state->net_ns_used_mask & (uint8_t)(UINT8_C(1) << cand)) == 0U) {
                new_net = cand;
                break;
            }
        }
        if (new_net >= NET_NS_CAPACITY) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_NO_SPACE, action);
            return VFS_CORE_OK;
        }
        if (!vfs_netns_notify_net(state, io, NET_CFG_NETNS_CREATE, new_net)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        state->net_ns_used_mask |= (uint8_t)(UINT8_C(1) << new_net);
        state->container[pslot].net_ns = new_net;
        vfs_container_release_net_ns_if_unused(state, old_net, io);
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        action->descriptor_token = new_net;
        return VFS_CORE_OK;
    }
    case VFS_CONTAINER_SET_NET_NS: {
        size_t pslot = 0U;
        uint64_t target_ns = request->semantic_pid;

        if (!vfs_find_process(state, (endpoint_t)hi, &pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        if (vfs_process_is_chrooted(state, pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_ACCESS, action);
            return VFS_CORE_OK;
        }
        if (target_ns >= NET_NS_CAPACITY
            || (state->net_ns_used_mask & (uint8_t)(UINT8_C(1) << target_ns)) == 0U) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_NOT_FOUND, action);
            return VFS_CORE_OK;
        }
        uint8_t old_net = state->container[pslot].net_ns;

        state->container[pslot].net_ns = (uint8_t)target_ns;
        if (old_net != (uint8_t)target_ns) {
            vfs_container_release_net_ns_if_unused(state, old_net, io);
        }
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        action->descriptor_token = target_ns;
        return VFS_CORE_OK;
    }
    case VFS_CONTAINER_SET_MNT_NS: {
        size_t pslot = 0U;
        uint64_t target_ns = request->semantic_pid;

        if (!vfs_find_process(state, (endpoint_t)hi, &pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        if (vfs_process_is_chrooted(state, pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_ACCESS, action);
            return VFS_CORE_OK;
        }
        if (target_ns >= MNT_NS_CAPACITY
            || (state->mnt_ns_used_mask & (uint8_t)(UINT8_C(1) << target_ns)) == 0U) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_NOT_FOUND, action);
            return VFS_CORE_OK;
        }
        uint8_t tbit = (uint8_t)(UINT8_C(1) << target_ns);
        const struct vfs_process_record *proc = &state->processes[pslot];

        if ((state->mounts[proc->root_mount_id].ns_mask & tbit) == 0U
            || (state->mounts[proc->cwd_mount_id].ns_mask & tbit) == 0U) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        uint8_t old_ns = state->container[pslot].mnt_ns;

        state->container[pslot].mnt_ns = (uint8_t)target_ns;
        if (old_ns != (uint8_t)target_ns
            && release_mnt_ns_if_unused(state, old_ns, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        action->descriptor_token = target_ns;
        return VFS_CORE_OK;
    }
    case VFS_CONTAINER_SYNC_PROC: {
        size_t pslot = 0U;

        if (!vfs_find_process(state, (endpoint_t)hi, &pslot)) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        uint8_t uts_ns = (uint8_t)(request->image_token & UINT64_C(0xff));
        uint8_t pid_ns = (uint8_t)((request->image_token >> 8) & UINT64_C(0xff));
        uint8_t cgroup_id = (uint8_t)((request->image_token >> 16) & UINT64_C(0xff));

        if (uts_ns >= UTS_NS_CAPACITY
            || pid_ns >= PID_NS_CAPACITY
            || cgroup_id >= CGROUP_CAPACITY) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        state->container[pslot].ns_pid = request->semantic_pid != 0U
            ? request->semantic_pid
            : state->processes[pslot].semantic_pid;
        state->container[pslot].uts_ns = uts_ns;
        state->container[pslot].pid_ns = pid_ns;
        state->container[pslot].cgroup_id = cgroup_id;
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        action->descriptor_token = (uint64_t)state->container[pslot].mnt_ns
            | ((uint64_t)state->container[pslot].net_ns << 8);
        return VFS_CORE_OK;
    }
    case VFS_CONTAINER_SYNC_HOST_LO:
    case VFS_CONTAINER_SYNC_HOST_HI: {
        if (hi >= UTS_NS_CAPACITY) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        size_t base = (sub_op == VFS_CONTAINER_SYNC_HOST_LO) ? 0U : 32U;

        unpack_u64_le_bytes(request->semantic_pid, &state->uts_hostnames[hi][base + 0U]);
        unpack_u64_le_bytes(request->image_token, &state->uts_hostnames[hi][base + 8U]);
        unpack_u64_le_bytes(request->descriptor_token, &state->uts_hostnames[hi][base + 16U]);
        unpack_u64_le_bytes(request->extra, &state->uts_hostnames[hi][base + 24U]);
        state->uts_hostnames[hi][UTS_HOSTNAME_MAX - 1U] = '\0';
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        return VFS_CORE_OK;
    }
    case VFS_CONTAINER_SYNC_CGROUP: {
        uint8_t cg_id = (uint8_t)(hi & UINT32_C(0xff));
        uint8_t in_use = (uint8_t)((hi >> 8) & UINT32_C(0xff));
        uint8_t pids_cur = (uint8_t)((hi >> 16) & UINT32_C(0xff));

        if (cg_id >= CGROUP_CAPACITY) {
            vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        struct vfs_cgroup_view *cg = &state->cgroups[cg_id];

        vfs_zero_bytes(cg, sizeof(*cg));
        if (in_use != 0U) {
            cg->in_use = 1U;
            cg->pids_current = pids_cur;
            cg->pids_max = (uint16_t)(request->semantic_pid & UINT64_C(0xffff));
            cg->cpu_weight = (uint16_t)((request->semantic_pid >> 16) & UINT64_C(0xffff));
            cg->memory_max_pages = (uint32_t)(request->semantic_pid >> 32);
            unpack_u64_le_bytes(request->image_token, &cg->name[0]);
            unpack_u64_le_bytes(request->descriptor_token, &cg->name[8]);
            unpack_u64_le_bytes(request->extra, &cg->name[16]);
            cg->name[sizeof(cg->name) - 1U] = '\0';
        }
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_OK, action);
        return VFS_CORE_OK;
    }
    default:
        vfs_prepare_control_result(request, VFS_CONTROL_RESULT_STATE, action);
        return VFS_CORE_OK;
    }
}
