#include "servers/vfs/vfs_virtual_internal.h"

static char vfs_virtual_text_buf[VFS_VIRTUAL_TEXT_CAP];
union vfs_virtual_snap_scratch vfs_net_snap_scratch;

void vfs_virtual_release(
    struct micros_vfs_state *state,
    const struct micros_vfs_open_file *slot_ptr,
    const struct micros_vfs_open_file *closing
)
{
    vfs_proc_sys_perf_release_slot(slot_ptr);
    if (closing != NULL && vfs_blk_open_file_is_blkdev(closing)) {
        vfs_blk_on_close(state, closing->virt_subkind, closing->special);
    }
}

enum virt_walk_state {
    VWS_ROOT = 0,
    VWS_DEV_DIR,
    VWS_DEV_PTS_DIR,
    VWS_DEV_MAPPER_DIR,
    VWS_DEV_LOOP,
    VWS_DEV_CRYPT,
    VWS_DEV_VDISK,
    VWS_DEV_PART,
    VWS_CHARDEV,
    VWS_PROC_DIR,
    VWS_PROC_NET_DIR,
    VWS_PROC_PERF_DIR,
    VWS_PROC_SYS_DIR,
    VWS_PROC_SYS_KERNEL_DIR,
    VWS_PROC_SYS_VM_DIR,
    VWS_PROC_FILE,
    VWS_PROC_SELF,
    VWS_PROC_PID_DIR,
    VWS_PROC_PID_STATUS,
    VWS_PROC_PID_LIMITS,
    VWS_PROC_PID_MAPS,
    VWS_PROC_PID_NS,
    VWS_PROC_PID_CGROUP,
};

struct vfs_virt_path {
    bool is_virtual;
    enum micros_vfs_result error;
    uint8_t kind;
    uint8_t virt_subkind;
    uint16_t special;
    micros_endpoint_t proc_endpoint;
};

static bool bytes_eq_lit(const uint8_t *buf, size_t len, const char *lit)
{
    size_t i = 0;

    while (lit[i] != '\0') {
        if (i >= len || buf[i] != (uint8_t)lit[i]) {
            return false;
        }
        ++i;
    }
    return i == len;
}

size_t vfs_virt_append_str(char *dst, size_t cap, size_t pos, const char *s)
{
    while (*s != '\0' && pos < cap) {
        dst[pos++] = *s++;
    }
    return pos;
}

size_t vfs_virt_append_u64(char *dst, size_t cap, size_t pos, uint64_t val)
{
    char tmp[24];
    size_t n = 0;

    if (val == 0) {
        if (pos < cap) {
            dst[pos++] = '0';
        }
        return pos;
    }
    while (val != 0 && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    while (n > 0 && pos < cap) {
        dst[pos++] = tmp[--n];
    }
    return pos;
}

size_t vfs_virt_append_octal(char *dst, size_t cap, size_t pos, uint32_t val)
{
    char tmp[12];
    size_t n = 0;

    if (pos < cap) {
        dst[pos++] = '0';
    }
    if (val == 0) {
        return pos;
    }
    while (val != 0 && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val & 7U));
        val >>= 3;
    }
    while (n > 0 && pos < cap) {
        dst[pos++] = tmp[--n];
    }
    return pos;
}

size_t vfs_virt_append_hex32(char *dst, size_t cap, size_t pos, uint32_t val)
{
    static const char hex[] = "0123456789abcdef";

    pos = vfs_virt_append_str(dst, cap, pos, "0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        if (pos < cap) {
            dst[pos++] = hex[(val >> shift) & 0xfU];
        }
    }
    return pos;
}

size_t vfs_virt_append_hex64(char *dst, size_t cap, size_t pos, uint64_t val)
{
    static const char hex[] = "0123456789abcdef";

    pos = vfs_virt_append_str(dst, cap, pos, "0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        if (pos < cap) {
            dst[pos++] = hex[(val >> shift) & 0xfU];
        }
    }
    return pos;
}

size_t vfs_virt_append_hex_addr(char *dst, size_t cap, size_t pos, uint64_t val)
{
    static const char hex[] = "0123456789abcdef";
    int top_shift = 28;

    while (top_shift < 60 && (val >> (top_shift + 4)) != 0U) {
        top_shift += 4;
    }
    for (int shift = top_shift; shift >= 0; shift -= 4) {
        if (pos < cap) {
            dst[pos++] = hex[(val >> shift) & 0xfU];
        }
    }
    return pos;
}

static void put_u16_le(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xffU);
    dst[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void put_u32_le(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xffU);
    dst[1] = (uint8_t)((v >> 8) & 0xffU);
    dst[2] = (uint8_t)((v >> 16) & 0xffU);
    dst[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void put_u64_le(uint8_t *dst, uint64_t v)
{
    put_u32_le(dst, (uint32_t)v);
    put_u32_le(dst + 4, (uint32_t)(v >> 32));
}

static uint8_t virt_mode_to_dtype(uint32_t mode)
{
    switch (mode & MICROS_RAMFS_MODE_TYPE_MASK) {
    case MICROS_VFS_MODE_FIFO: return 1;
    case MICROS_VFS_MODE_CHAR: return 2;
    case MICROS_RAMFS_MODE_DIRECTORY: return 4;
    case MICROS_VFS_MODE_BLOCK: return 6;
    case MICROS_RAMFS_MODE_REGULAR: return 8;
    case MICROS_VFS_MODE_SYMLINK: return 10;
    case MICROS_VFS_MODE_SOCK: return 12;
    default: return 0;
    }
}

static bool parse_u64_strict(const uint8_t *buf, size_t len, uint64_t *out)
{
    uint64_t v = 0;

    if (len == 0 || (len > 1 && buf[0] == '0')) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] < '0' || buf[i] > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(buf[i] - '0');

        if (v > (UINT64_MAX - d) / 10U) {
            return false;
        }
        v = v * 10U + d;
    }
    if (v == 0) {
        return false;
    }
    *out = v;
    return true;
}

const struct micros_vfs_process_record *vfs_virt_lookup_live_proc_by_endpoint(
    const struct micros_vfs_state *state,
    micros_endpoint_t ep,
    size_t *slot_out
)
{
    size_t slot;

    if (state == NULL || !vfs_endpoint_is_canonical(ep)) {
        return NULL;
    }
    slot = (size_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));
    if (
        slot >= MICROS_VFS_PROCESS_CAPACITY
        || state->processes[slot].state != MICROS_VFS_PROCESS_ACTIVE
        || state->processes[slot].endpoint != ep
    ) {
        return NULL;
    }
    if (slot_out != NULL) {
        *slot_out = slot;
    }
    return &state->processes[slot];
}

uint64_t vfs_virt_visible_pid_for_caller(
    const struct micros_vfs_state *state, size_t caller_slot, size_t target_slot
)
{
    if (state == NULL || target_slot >= MICROS_VFS_PROCESS_CAPACITY
        || state->processes[target_slot].state != MICROS_VFS_PROCESS_ACTIVE
        || state->processes[target_slot].semantic_pid == 0U) {
        return 0U;
    }
    uint8_t caller_pid_ns = (caller_slot < MICROS_VFS_PROCESS_CAPACITY)
        ? state->container[caller_slot].pid_ns : 0U;

    if (caller_pid_ns == 0U) {
        return state->processes[target_slot].semantic_pid;
    }
    if (state->container[target_slot].pid_ns != caller_pid_ns) {
        return 0U;
    }
    return state->container[target_slot].ns_pid != 0U
        ? state->container[target_slot].ns_pid
        : state->processes[target_slot].semantic_pid;
}

bool vfs_virt_find_process_by_pid(
    const struct micros_vfs_state *state,
    size_t caller_slot,
    uint64_t pid,
    micros_endpoint_t *ep_out
)
{
    if (state == NULL || pid == 0) {
        return false;
    }
    for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
        if (vfs_virt_visible_pid_for_caller(state, caller_slot, i) == pid) {
            *ep_out = state->processes[i].endpoint;
            return true;
        }
    }
    return false;
}

static uint16_t match_chardev_name(const uint8_t *comp, size_t clen)
{
    if (bytes_eq_lit(comp, clen, "null")) return MICROS_VFS_DEV_NULL;
    if (bytes_eq_lit(comp, clen, "zero")) return MICROS_VFS_DEV_ZERO;
    if (bytes_eq_lit(comp, clen, "full")) return MICROS_VFS_DEV_FULL;
    if (bytes_eq_lit(comp, clen, "urandom")) return MICROS_VFS_DEV_URANDOM;
    if (bytes_eq_lit(comp, clen, "random")) return MICROS_VFS_DEV_RANDOM;
    return 0;
}

static uint16_t match_proc_static_file(const uint8_t *comp, size_t clen)
{
    if (bytes_eq_lit(comp, clen, "version")) return MICROS_VFS_VIRT_PROC_VERSION;
    if (bytes_eq_lit(comp, clen, "mounts")) return MICROS_VFS_VIRT_PROC_MOUNTS;
    if (bytes_eq_lit(comp, clen, "uptime")) return MICROS_VFS_VIRT_PROC_UPTIME;
    if (bytes_eq_lit(comp, clen, "cpuinfo")) return MICROS_VFS_VIRT_PROC_CPUINFO;
    if (bytes_eq_lit(comp, clen, "meminfo")) return MICROS_VFS_VIRT_PROC_MEMINFO;
    if (bytes_eq_lit(comp, clen, "services")) return MICROS_VFS_VIRT_PROC_SERVICES;
    if (bytes_eq_lit(comp, clen, "stat")) return MICROS_VFS_VIRT_PROC_STAT;
    if (bytes_eq_lit(comp, clen, "vmstat")) return MICROS_VFS_VIRT_PROC_VMSTAT;
    if (bytes_eq_lit(comp, clen, "swaps")) return MICROS_VFS_VIRT_PROC_SWAPS;
    if (bytes_eq_lit(comp, clen, "cgroups")) return MICROS_VFS_VIRT_PROC_CGROUPS;
    if (bytes_eq_lit(comp, clen, "lockstat")) return MICROS_VFS_VIRT_PROC_LOCKSTAT;
    if (bytes_eq_lit(comp, clen, "blk")) return MICROS_VFS_VIRT_PROC_BLK;
    if (bytes_eq_lit(comp, clen, "platform")) return MICROS_VFS_VIRT_PROC_PLATFORM;
    if (bytes_eq_lit(comp, clen, "rng_driver")) return MICROS_VFS_VIRT_PROC_RNG_DRIVER;
    if (bytes_eq_lit(comp, clen, "service_ctl")) return MICROS_VFS_VIRT_PROC_SERVICE_CTL;
    return 0;
}

static uint16_t match_proc_perf_file(const uint8_t *comp, size_t clen)
{
    if (bytes_eq_lit(comp, clen, "stat")) return MICROS_VFS_VIRT_PROC_PERF_STAT;
    if (bytes_eq_lit(comp, clen, "samples")) return MICROS_VFS_VIRT_PROC_PERF_SAMPLES;
    if (bytes_eq_lit(comp, clen, "ctl")) return MICROS_VFS_VIRT_PROC_PERF_CTL;
    return 0;
}

static uint16_t match_proc_net_file(const uint8_t *comp, size_t clen)
{
    if (bytes_eq_lit(comp, clen, "dev")) return MICROS_VFS_VIRT_PROC_NET_DEV;
    if (bytes_eq_lit(comp, clen, "tcp")) return MICROS_VFS_VIRT_PROC_NET_TCP;
    if (bytes_eq_lit(comp, clen, "udp")) return MICROS_VFS_VIRT_PROC_NET_UDP;
    if (bytes_eq_lit(comp, clen, "arp")) return MICROS_VFS_VIRT_PROC_NET_ARP;
    if (bytes_eq_lit(comp, clen, "route")) return MICROS_VFS_VIRT_PROC_NET_ROUTE;
    if (bytes_eq_lit(comp, clen, "fw")) return MICROS_VFS_VIRT_PROC_NET_FW;
    if (bytes_eq_lit(comp, clen, "conntrack")) return MICROS_VFS_VIRT_PROC_NET_CONNTRACK;
    if (bytes_eq_lit(comp, clen, "ctl")) return MICROS_VFS_VIRT_PROC_NET_CTL;
    if (bytes_eq_lit(comp, clen, "wg")) return MICROS_VFS_VIRT_PROC_NET_WG;
    if (bytes_eq_lit(comp, clen, "netns")) return MICROS_VFS_VIRT_PROC_NET_NETNS;
    if (bytes_eq_lit(comp, clen, "nat")) return MICROS_VFS_VIRT_PROC_NET_NAT;
    if (bytes_eq_lit(comp, clen, "bridge")) return MICROS_VFS_VIRT_PROC_NET_BRIDGE;
    if (bytes_eq_lit(comp, clen, "ipv6_route")) return MICROS_VFS_VIRT_PROC_NET_ROUTE6;
    return 0;
}

static bool resolve_anchor(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const uint8_t *path,
    enum virt_walk_state *st_out,
    micros_endpoint_t *ep_out,
    bool *from_virt_dirfd_out
)
{
    *st_out = VWS_ROOT;
    *ep_out = 0;
    *from_virt_dirfd_out = false;
    if (path[0] == '/') {
        return !vfs_process_is_chrooted(state, process_slot);
    }
    if (state == NULL || process_slot >= MICROS_VFS_PROCESS_CAPACITY
        || state->processes[process_slot].state != MICROS_VFS_PROCESS_ACTIVE) {
        return false;
    }
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    bool has_dirfd = request != NULL && (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0;

    if (has_dirfd) {
        if (request->dirfd >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
            return false;
        }
        uint16_t ref = proc->descriptors[request->dirfd];

        if (ref == 0) {
            return false;
        }
        const struct micros_vfs_open_file *df = &state->open_files[ref - 1U];

        if (df->kind == MICROS_VFS_OBJECT_RAMFS) {
            return !vfs_process_is_chrooted(state, process_slot)
                && df->vnode == proc->root_vnode
                && df->mount_id == 0U;
        }
        if (df->kind != MICROS_VFS_OBJECT_VIRTUAL || !vfs_virtual_open_file_is_dir(df)) {
            return false;
        }
        *from_virt_dirfd_out = true;
        if (df->virt_subkind == MICROS_VFS_VIRT_SUB_PID_DIR) {
            *st_out = VWS_PROC_PID_DIR;
            *ep_out = df->proc_endpoint;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_DEV_DIR) {
            *st_out = VWS_DEV_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_DEV_PTS_DIR) {
            *st_out = VWS_DEV_PTS_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_DEV_MAPPER_DIR) {
            *st_out = VWS_DEV_MAPPER_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_PROC_DIR) {
            *st_out = VWS_PROC_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_PROC_NET_DIR) {
            *st_out = VWS_PROC_NET_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_PROC_PERF_DIR) {
            *st_out = VWS_PROC_PERF_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_PROC_SYS_DIR) {
            *st_out = VWS_PROC_SYS_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR) {
            *st_out = VWS_PROC_SYS_KERNEL_DIR;
            return true;
        }
        if (df->special == MICROS_VFS_VIRT_PROC_SYS_VM_DIR) {
            *st_out = VWS_PROC_SYS_VM_DIR;
            return true;
        }
        return false;
    }
    return !vfs_process_is_chrooted(state, process_slot)
        && proc->working_directory_vnode == proc->root_vnode
        && proc->cwd_mount_id == 0U;
}

static void parse_virtual_path(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const uint8_t *path,
    uint32_t path_length,
    bool nofollow,
    struct vfs_virt_path *out
)
{
    enum virt_walk_state st;
    uint16_t node_id = 0;
    micros_endpoint_t target_ep = 0;
    bool from_virt_dirfd = false;
    size_t len;
    size_t i = 0;

    *out = (struct vfs_virt_path){0};
    if (path == NULL || path_length < 2) {
        return;
    }
    if (
        vfs_console_path_selected_for(state, process_slot, path, path_length)
        || vfs_pty_path_selected_for(state, process_slot, path, path_length)
        || vfs_ctty_path_selected_for(state, process_slot, path, path_length)
    ) {
        return;
    }
    if (!resolve_anchor(state, process_slot, request, path, &st, &target_ep, &from_virt_dirfd)) {
        return;
    }
    len = (size_t)path_length - 1U;
    while (i < len) {
        while (i < len && path[i] == '/') {
            ++i;
        }
        if (i >= len) {
            break;
        }
        size_t start = i;

        while (i < len && path[i] != '/') {
            ++i;
        }
        const uint8_t *comp = &path[start];
        size_t clen = i - start;
        bool has_slash_after = (i < len && path[i] == '/');
        size_t probe = i;

        while (probe < len && path[probe] == '/') {
            ++probe;
        }
        bool has_more = (probe < len);

        switch (st) {
        case VWS_ROOT:
            if (bytes_eq_lit(comp, clen, ".") || bytes_eq_lit(comp, clen, "..")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "dev")) {
                st = VWS_DEV_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "proc")) {
                st = VWS_PROC_DIR;
                break;
            }
            /* Non-virtual root prefix: never lexically pop past it. */
            return;
        case VWS_DEV_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                if (from_virt_dirfd) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_ACCESS;
                    return;
                }
                st = VWS_ROOT;
                break;
            }
            if (bytes_eq_lit(comp, clen, "pts")) {
                st = VWS_DEV_PTS_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "mapper")) {
                st = VWS_DEV_MAPPER_DIR;
                break;
            }
            if (clen == 5U && comp[0] == 'l' && comp[1] == 'o' && comp[2] == 'o' && comp[3] == 'p'
                && comp[4] >= '0' && comp[4] < (uint8_t)('0' + MICROS_VFS_LOOP_CAPACITY)) {
                uint16_t slot = (uint16_t)(comp[4] - '0');

                if (state != NULL && state->loops[slot].in_use != 0U) {
                    node_id = slot;
                    st = VWS_DEV_LOOP;
                    if (has_slash_after || has_more) {
                        out->is_virtual = true;
                        out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                        return;
                    }
                    break;
                }
                out->is_virtual = true;
                out->error = MICROS_VFS_RESULT_NOT_FOUND;
                return;
            }
            if (clen == 7U && comp[0] == 'l' && comp[1] == 'o' && comp[2] == 'o' && comp[3] == 'p'
                && comp[4] >= '0' && comp[4] < (uint8_t)('0' + MICROS_VFS_LOOP_CAPACITY)
                && comp[5] == 'p'
                && comp[6] >= '1' && comp[6] <= (uint8_t)('0' + MICROS_BLK_PART_MAX)) {
                uint8_t lslot = (uint8_t)(comp[4] - '0');
                uint8_t pnum = (uint8_t)(comp[6] - '0');

                if (state != NULL) {
                    for (uint16_t pi = 0U; pi < MICROS_VFS_PART_CAPACITY; ++pi) {
                        if (state->parts[pi].in_use != 0U
                            && state->parts[pi].parent_kind == MICROS_VFS_BLK_DEV_LOOP
                            && state->parts[pi].parent_slot == lslot
                            && state->parts[pi].part_number == pnum) {
                            node_id = pi;
                            st = VWS_DEV_PART;
                            if (has_slash_after || has_more) {
                                out->is_virtual = true;
                                out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                                return;
                            }
                            break;
                        }
                    }
                }
                if (st == VWS_DEV_PART) {
                    break;
                }
                out->is_virtual = true;
                out->error = MICROS_VFS_RESULT_NOT_FOUND;
                return;
            }
            if ((clen == 3U || clen == 4U) && comp[0] == 'v' && comp[1] == 'd'
                && comp[2] >= 'a' && comp[2] <= 'e') {
                uint8_t letter = comp[2];
                uint16_t vslot = MICROS_VFS_VDISK_CAPACITY;

                if (state != NULL) {
                    for (uint16_t vi = 0U; vi < MICROS_VFS_VDISK_CAPACITY; ++vi) {
                        if (state->vdisks[vi].in_use != 0U
                            && state->vdisks[vi].name_letter == letter) {
                            vslot = vi;
                            break;
                        }
                    }
                }
                if (vslot < MICROS_VFS_VDISK_CAPACITY && clen == 3U) {
                    node_id = vslot;
                    st = VWS_DEV_VDISK;
                    if (has_slash_after || has_more) {
                        out->is_virtual = true;
                        out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                        return;
                    }
                    break;
                }
                if (vslot < MICROS_VFS_VDISK_CAPACITY && clen == 4U
                    && comp[3] >= '1' && comp[3] <= (uint8_t)('0' + MICROS_BLK_PART_MAX)) {
                    uint8_t pnum = (uint8_t)(comp[3] - '0');

                    for (uint16_t pi = 0U; pi < MICROS_VFS_PART_CAPACITY; ++pi) {
                        if (state->parts[pi].in_use != 0U
                            && state->parts[pi].parent_kind == MICROS_VFS_BLK_DEV_VDISK
                            && state->parts[pi].parent_slot == (uint8_t)vslot
                            && state->parts[pi].part_number == pnum) {
                            node_id = pi;
                            st = VWS_DEV_PART;
                            if (has_slash_after || has_more) {
                                out->is_virtual = true;
                                out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                                return;
                            }
                            break;
                        }
                    }
                    if (st == VWS_DEV_PART) {
                        break;
                    }
                }
                out->is_virtual = true;
                out->error = MICROS_VFS_RESULT_NOT_FOUND;
                return;
            }
            node_id = match_chardev_name(comp, clen);
            if (node_id != 0) {
                st = VWS_CHARDEV;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            if (from_virt_dirfd) {
                out->is_virtual = true;
                out->error = MICROS_VFS_RESULT_NOT_FOUND;
                return;
            }
            return;
        case VWS_DEV_PTS_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_DEV_DIR;
                break;
            }
            if (from_virt_dirfd) {
                out->is_virtual = true;
                out->error = MICROS_VFS_RESULT_NOT_FOUND;
                return;
            }
            return;
        case VWS_DEV_MAPPER_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_DEV_DIR;
                break;
            }
            if (state != NULL) {
                bool found_crypt = false;

                for (uint16_t cslot = 0U; cslot < MICROS_VFS_CRYPT_CAPACITY; ++cslot) {
                    if (state->crypts[cslot].in_use != 0U
                        && bytes_eq_lit(comp, clen, state->crypts[cslot].name)) {
                        node_id = cslot;
                        st = VWS_DEV_CRYPT;
                        found_crypt = true;
                        break;
                    }
                }
                if (found_crypt) {
                    if (has_slash_after || has_more) {
                        out->is_virtual = true;
                        out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                        return;
                    }
                    break;
                }
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_DEV_LOOP:
        case VWS_DEV_CRYPT:
        case VWS_DEV_VDISK:
        case VWS_DEV_PART:
        case VWS_CHARDEV:
        case VWS_PROC_FILE:
        case VWS_PROC_PID_STATUS:
        case VWS_PROC_PID_LIMITS:
        case VWS_PROC_PID_MAPS:
        case VWS_PROC_PID_NS:
        case VWS_PROC_PID_CGROUP:
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
            return;
        case VWS_PROC_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                if (from_virt_dirfd) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_ACCESS;
                    return;
                }
                st = VWS_ROOT;
                break;
            }
            node_id = match_proc_static_file(comp, clen);
            if (node_id != 0) {
                st = VWS_PROC_FILE;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            if (bytes_eq_lit(comp, clen, "net")) {
                st = VWS_PROC_NET_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "perf")) {
                st = VWS_PROC_PERF_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "sys")) {
                st = VWS_PROC_SYS_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "self")) {
                bool live_self = state != NULL
                    && process_slot < MICROS_VFS_PROCESS_CAPACITY
                    && state->processes[process_slot].state == MICROS_VFS_PROCESS_ACTIVE
                    && state->processes[process_slot].semantic_pid != 0;

                if (!has_slash_after && !has_more && nofollow) {
                    if (live_self || state == NULL) {
                        st = VWS_PROC_SELF;
                        break;
                    }
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_FOUND;
                    return;
                }
                if (live_self) {
                    st = VWS_PROC_PID_DIR;
                    target_ep = state->processes[process_slot].endpoint;
                    break;
                }
                out->is_virtual = true;
                out->error = MICROS_VFS_RESULT_NOT_FOUND;
                return;
            }
            {
                uint64_t pid = 0;

                if (parse_u64_strict(comp, clen, &pid)
                    && vfs_virt_find_process_by_pid(state, process_slot, pid, &target_ep)) {
                    st = VWS_PROC_PID_DIR;
                    break;
                }
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_PROC_NET_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_PROC_DIR;
                break;
            }
            node_id = match_proc_net_file(comp, clen);
            if (node_id != 0) {
                st = VWS_PROC_FILE;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_PROC_PERF_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_PROC_DIR;
                break;
            }
            node_id = match_proc_perf_file(comp, clen);
            if (node_id != 0) {
                st = VWS_PROC_FILE;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_PROC_SYS_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_PROC_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "kernel")) {
                st = VWS_PROC_SYS_KERNEL_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "vm")) {
                st = VWS_PROC_SYS_VM_DIR;
                break;
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_PROC_SYS_KERNEL_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_PROC_SYS_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "randomize_va_space")) {
                node_id = MICROS_VFS_VIRT_PROC_SYS_ASLR;
                st = VWS_PROC_FILE;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            if (bytes_eq_lit(comp, clen, "hostname")) {
                node_id = MICROS_VFS_VIRT_PROC_SYS_HOSTNAME;
                st = VWS_PROC_FILE;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_PROC_SYS_VM_DIR:
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_PROC_SYS_DIR;
                break;
            }
            if (bytes_eq_lit(comp, clen, "reclaim_limit")) {
                node_id = MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM;
                st = VWS_PROC_FILE;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_PROC_PID_DIR:
            if (vfs_virt_lookup_live_proc_by_endpoint(state, target_ep, NULL) == NULL) {
                out->is_virtual = true;
                out->error = MICROS_VFS_RESULT_NOT_FOUND;
                return;
            }
            if (bytes_eq_lit(comp, clen, ".")) {
                break;
            }
            if (bytes_eq_lit(comp, clen, "..")) {
                st = VWS_PROC_DIR;
                target_ep = 0;
                break;
            }
            if (bytes_eq_lit(comp, clen, "status")) {
                st = VWS_PROC_PID_STATUS;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            if (bytes_eq_lit(comp, clen, "limits")) {
                st = VWS_PROC_PID_LIMITS;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            if (bytes_eq_lit(comp, clen, "maps")) {
                st = VWS_PROC_PID_MAPS;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            if (bytes_eq_lit(comp, clen, "ns")) {
                st = VWS_PROC_PID_NS;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            if (bytes_eq_lit(comp, clen, "cgroup")) {
                st = VWS_PROC_PID_CGROUP;
                if (has_slash_after || has_more) {
                    out->is_virtual = true;
                    out->error = MICROS_VFS_RESULT_NOT_DIRECTORY;
                    return;
                }
                break;
            }
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        case VWS_PROC_SELF:
            out->is_virtual = true;
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        }
    }

    switch (st) {
    case VWS_ROOT:
        return;
    case VWS_DEV_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_DEV_DIR;
        return;
    case VWS_DEV_PTS_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_DEV_PTS_DIR;
        return;
    case VWS_DEV_MAPPER_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_DEV_MAPPER_DIR;
        return;
    case VWS_DEV_LOOP:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_LOOP;
        out->special = node_id;
        return;
    case VWS_DEV_CRYPT:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_CRYPT;
        out->special = node_id;
        return;
    case VWS_DEV_VDISK:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_VDISK;
        out->special = node_id;
        return;
    case VWS_DEV_PART:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_PART;
        out->special = node_id;
        return;
    case VWS_CHARDEV:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_CHARDEV;
        out->special = node_id;
        return;
    case VWS_PROC_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_PROC_DIR;
        return;
    case VWS_PROC_NET_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_PROC_NET_DIR;
        return;
    case VWS_PROC_PERF_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_PROC_PERF_DIR;
        return;
    case VWS_PROC_SYS_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_PROC_SYS_DIR;
        return;
    case VWS_PROC_SYS_KERNEL_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR;
        return;
    case VWS_PROC_SYS_VM_DIR:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_PROC_SYS_VM_DIR;
        return;
    case VWS_PROC_FILE:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = node_id;
        return;
    case VWS_PROC_SELF:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->special = MICROS_VFS_VIRT_PROC_SELF;
        return;
    case VWS_PROC_PID_DIR:
        out->is_virtual = true;
        if (vfs_virt_lookup_live_proc_by_endpoint(state, target_ep, NULL) == NULL) {
            out->error = MICROS_VFS_RESULT_NOT_FOUND;
            return;
        }
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_PID_DIR;
        out->proc_endpoint = target_ep;
        return;
    case VWS_PROC_PID_STATUS:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_PID_STATUS;
        out->proc_endpoint = target_ep;
        return;
    case VWS_PROC_PID_LIMITS:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_PID_LIMITS;
        out->proc_endpoint = target_ep;
        return;
    case VWS_PROC_PID_MAPS:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_PID_MAPS;
        out->proc_endpoint = target_ep;
        return;
    case VWS_PROC_PID_NS:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_PID_NS;
        out->proc_endpoint = target_ep;
        return;
    case VWS_PROC_PID_CGROUP:
        out->is_virtual = true;
        out->error = MICROS_VFS_RESULT_OK;
        out->kind = MICROS_VFS_OBJECT_VIRTUAL;
        out->virt_subkind = MICROS_VFS_VIRT_SUB_PID_CGROUP;
        out->proc_endpoint = target_ep;
        return;
    }
}

bool vfs_virtual_canonicalize_path(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const uint8_t *path,
    uint32_t length,
    char *out,
    size_t cap,
    size_t *len_out,
    bool *is_proc_out
)
{
    struct vfs_virt_path vp;
    const char *lit = NULL;
    size_t pos = 0U;

    if (out == NULL || cap < 2U || len_out == NULL) {
        return false;
    }
    *len_out = 0U;
    if (is_proc_out != NULL) {
        *is_proc_out = false;
    }
    if (vfs_console_path_selected_for(state, process_slot, path, length)) {
        lit = "/dev/console";
    } else if (vfs_ctty_path_selected_for(state, process_slot, path, length)) {
        lit = "/dev/tty";
    } else if (vfs_pty_path_selected_for(state, process_slot, path, length)) {
        size_t n = (length > 0U && path[length - 1U] == 0U) ? (size_t)(length - 1U) : (size_t)length;

        if (n == 0U || n >= cap) {
            return false;
        }
        vfs_copy_bytes(out, path, n);
        out[n] = '\0';
        *len_out = n;
        return true;
    }
    if (lit != NULL) {
        pos = vfs_virt_append_str(out, cap - 1U, 0U, lit);
        if (pos == 0U || lit[pos] != '\0') {
            return false;
        }
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }

    parse_virtual_path(state, process_slot, request, path, length, true, &vp);
    if (!vp.is_virtual || vp.error != MICROS_VFS_RESULT_OK) {
        return false;
    }
    if (vp.kind == MICROS_VFS_OBJECT_CHARDEV) {
        switch (vp.special) {
        case MICROS_VFS_DEV_NULL: lit = "/dev/null"; break;
        case MICROS_VFS_DEV_ZERO: lit = "/dev/zero"; break;
        case MICROS_VFS_DEV_FULL: lit = "/dev/full"; break;
        case MICROS_VFS_DEV_URANDOM: lit = "/dev/urandom"; break;
        case MICROS_VFS_DEV_RANDOM: lit = "/dev/random"; break;
        default: return false;
        }
        pos = vfs_virt_append_str(out, cap - 1U, 0U, lit);
        if (pos == 0U || lit[pos] != '\0') {
            return false;
        }
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_LOOP) {
        pos = vfs_virt_append_str(out, cap - 1U, 0U, "/dev/loop");
        pos = vfs_virt_append_u64(out, cap - 1U, pos, vp.special);
        if (pos == 0U || pos >= cap) {
            return false;
        }
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_CRYPT) {
        if (state == NULL || vp.special >= MICROS_VFS_CRYPT_CAPACITY
            || state->crypts[vp.special].in_use == 0U) {
            return false;
        }
        pos = vfs_virt_append_str(out, cap - 1U, 0U, "/dev/mapper/");
        size_t before = pos;
        const char *nm = state->crypts[vp.special].name;

        pos = vfs_virt_append_str(out, cap - 1U, pos, nm);
        if (nm[pos - before] != '\0') {
            return false;
        }
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_VDISK) {
        if (state == NULL || vp.special >= MICROS_VFS_VDISK_CAPACITY
            || state->vdisks[vp.special].in_use == 0U) {
            return false;
        }
        pos = vfs_virt_append_str(out, cap - 1U, 0U, "/dev/vd");
        if (pos + 1U >= cap) {
            return false;
        }
        out[pos++] = (char)state->vdisks[vp.special].name_letter;
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_PART) {
        char pname[16];

        if (state == NULL || vp.special >= MICROS_VFS_PART_CAPACITY
            || state->parts[vp.special].in_use == 0U) {
            return false;
        }
        vfs_blk_format_part_name(state, (uint8_t)vp.special, pname, sizeof(pname));
        pos = vfs_virt_append_str(out, cap - 1U, 0U, "/dev/");
        pos = vfs_virt_append_str(out, cap - 1U, pos, pname);
        if (pos == 0U || pos >= cap) {
            return false;
        }
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }
    if (vp.virt_subkind != MICROS_VFS_VIRT_SUB_NONE) {
        if (is_proc_out != NULL) {
            *is_proc_out = true;
        }
        if (
            state != NULL
            && process_slot < MICROS_VFS_PROCESS_CAPACITY
            && vp.proc_endpoint == state->processes[process_slot].endpoint
        ) {
            pos = vfs_virt_append_str(out, cap - 1U, 0U, "/proc/self");
        } else {
            size_t target_slot = 0U;
            const struct micros_vfs_process_record *target =
                vfs_virt_lookup_live_proc_by_endpoint(state, vp.proc_endpoint, &target_slot);

            if (target == NULL || target->semantic_pid == 0U) {
                return false;
            }
            uint64_t vis_pid = vfs_virt_visible_pid_for_caller(state, process_slot, target_slot);

            if (vis_pid == 0U) {
                return false;
            }
            pos = vfs_virt_append_str(out, cap - 1U, 0U, "/proc/");
            pos = vfs_virt_append_u64(out, cap - 1U, pos, vis_pid);
        }
        const char *sub = "";
        switch (vp.virt_subkind) {
        case MICROS_VFS_VIRT_SUB_PID_DIR: sub = ""; break;
        case MICROS_VFS_VIRT_SUB_PID_STATUS: sub = "/status"; break;
        case MICROS_VFS_VIRT_SUB_PID_LIMITS: sub = "/limits"; break;
        case MICROS_VFS_VIRT_SUB_PID_MAPS: sub = "/maps"; break;
        case MICROS_VFS_VIRT_SUB_PID_NS: sub = "/ns"; break;
        case MICROS_VFS_VIRT_SUB_PID_CGROUP: sub = "/cgroup"; break;
        default: return false;
        }
        size_t before = pos;
        pos = vfs_virt_append_str(out, cap - 1U, pos, sub);
        if (sub[pos - before] != '\0') {
            return false;
        }
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }

    switch (vp.special) {
    case MICROS_VFS_VIRT_DEV_DIR: lit = "/dev"; break;
    case MICROS_VFS_VIRT_DEV_PTS_DIR: lit = "/dev/pts"; break;
    case MICROS_VFS_VIRT_DEV_MAPPER_DIR: lit = "/dev/mapper"; break;
    case MICROS_VFS_VIRT_PROC_DIR: lit = "/proc"; break;
    case MICROS_VFS_VIRT_PROC_SELF: lit = "/proc/self"; break;
    case MICROS_VFS_VIRT_PROC_VERSION: lit = "/proc/version"; break;
    case MICROS_VFS_VIRT_PROC_MOUNTS: lit = "/proc/mounts"; break;
    case MICROS_VFS_VIRT_PROC_UPTIME: lit = "/proc/uptime"; break;
    case MICROS_VFS_VIRT_PROC_CPUINFO: lit = "/proc/cpuinfo"; break;
    case MICROS_VFS_VIRT_PROC_MEMINFO: lit = "/proc/meminfo"; break;
    case MICROS_VFS_VIRT_PROC_SERVICES: lit = "/proc/services"; break;
    case MICROS_VFS_VIRT_PROC_STAT: lit = "/proc/stat"; break;
    case MICROS_VFS_VIRT_PROC_VMSTAT: lit = "/proc/vmstat"; break;
    case MICROS_VFS_VIRT_PROC_NET_DIR: lit = "/proc/net"; break;
    case MICROS_VFS_VIRT_PROC_NET_DEV: lit = "/proc/net/dev"; break;
    case MICROS_VFS_VIRT_PROC_NET_TCP: lit = "/proc/net/tcp"; break;
    case MICROS_VFS_VIRT_PROC_NET_UDP: lit = "/proc/net/udp"; break;
    case MICROS_VFS_VIRT_PROC_NET_ARP: lit = "/proc/net/arp"; break;
    case MICROS_VFS_VIRT_PROC_NET_ROUTE: lit = "/proc/net/route"; break;
    case MICROS_VFS_VIRT_PROC_NET_FW: lit = "/proc/net/fw"; break;
    case MICROS_VFS_VIRT_PROC_NET_CONNTRACK: lit = "/proc/net/conntrack"; break;
    case MICROS_VFS_VIRT_PROC_NET_CTL: lit = "/proc/net/ctl"; break;
    case MICROS_VFS_VIRT_PROC_NET_WG: lit = "/proc/net/wg"; break;
    case MICROS_VFS_VIRT_PROC_NET_NETNS: lit = "/proc/net/netns"; break;
    case MICROS_VFS_VIRT_PROC_NET_NAT: lit = "/proc/net/nat"; break;
    case MICROS_VFS_VIRT_PROC_NET_BRIDGE: lit = "/proc/net/bridge"; break;
    case MICROS_VFS_VIRT_PROC_NET_ROUTE6: lit = "/proc/net/ipv6_route"; break;
    case MICROS_VFS_VIRT_PROC_PERF_DIR: lit = "/proc/perf"; break;
    case MICROS_VFS_VIRT_PROC_PERF_STAT: lit = "/proc/perf/stat"; break;
    case MICROS_VFS_VIRT_PROC_PERF_SAMPLES: lit = "/proc/perf/samples"; break;
    case MICROS_VFS_VIRT_PROC_PERF_CTL: lit = "/proc/perf/ctl"; break;
    case MICROS_VFS_VIRT_PROC_SYS_DIR: lit = "/proc/sys"; break;
    case MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR: lit = "/proc/sys/kernel"; break;
    case MICROS_VFS_VIRT_PROC_SYS_ASLR: lit = "/proc/sys/kernel/randomize_va_space"; break;
    case MICROS_VFS_VIRT_PROC_SWAPS: lit = "/proc/swaps"; break;
    case MICROS_VFS_VIRT_PROC_SYS_VM_DIR: lit = "/proc/sys/vm"; break;
    case MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM: lit = "/proc/sys/vm/reclaim_limit"; break;
    case MICROS_VFS_VIRT_PROC_SYS_HOSTNAME: lit = "/proc/sys/kernel/hostname"; break;
    case MICROS_VFS_VIRT_PROC_CGROUPS: lit = "/proc/cgroups"; break;
    case MICROS_VFS_VIRT_PROC_LOCKSTAT: lit = "/proc/lockstat"; break;
    case MICROS_VFS_VIRT_PROC_BLK: lit = "/proc/blk"; break;
    case MICROS_VFS_VIRT_PROC_PLATFORM: lit = "/proc/platform"; break;
    case MICROS_VFS_VIRT_PROC_RNG_DRIVER: lit = "/proc/rng_driver"; break;
    case MICROS_VFS_VIRT_PROC_SERVICE_CTL: lit = "/proc/service_ctl"; break;
    default: return false;
    }
    if (is_proc_out != NULL && vp.special >= MICROS_VFS_VIRT_PROC_DIR) {
        *is_proc_out = true;
    }
    pos = vfs_virt_append_str(out, cap - 1U, 0U, lit);
    if (pos == 0U || lit[pos] != '\0') {
        return false;
    }
    out[pos] = '\0';
    *len_out = pos;
    return true;
}

bool vfs_virtual_path_is_selected(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const uint8_t *path,
    uint32_t length
)
{
    struct vfs_virt_path vp;

    parse_virtual_path(state, process_slot, request, path, length, true, &vp);
    return vp.is_virtual;
}

bool vfs_virtual_path_is_dir(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const uint8_t *path,
    uint32_t length
)
{
    struct vfs_virt_path vp;

    parse_virtual_path(state, process_slot, request, path, length, false, &vp);
    if (!vp.is_virtual || vp.error != MICROS_VFS_RESULT_OK || vp.kind != MICROS_VFS_OBJECT_VIRTUAL) {
        return false;
    }
    return vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_DIR
        || vp.special == MICROS_VFS_VIRT_DEV_DIR
        || vp.special == MICROS_VFS_VIRT_DEV_PTS_DIR
        || vp.special == MICROS_VFS_VIRT_DEV_MAPPER_DIR
        || vp.special == MICROS_VFS_VIRT_PROC_DIR
        || vp.special == MICROS_VFS_VIRT_PROC_NET_DIR
        || vp.special == MICROS_VFS_VIRT_PROC_PERF_DIR
        || vp.special == MICROS_VFS_VIRT_PROC_SYS_DIR
        || vp.special == MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR
        || vp.special == MICROS_VFS_VIRT_PROC_SYS_VM_DIR;
}

bool vfs_virtual_open_file_is_dir(const struct micros_vfs_open_file *file)
{
    if (file == NULL || file->kind != MICROS_VFS_OBJECT_VIRTUAL) {
        return false;
    }
    if (file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_DIR) {
        return true;
    }
    if (file->virt_subkind != MICROS_VFS_VIRT_SUB_NONE) {
        return false;
    }
    return file->special == MICROS_VFS_VIRT_DEV_DIR
        || file->special == MICROS_VFS_VIRT_DEV_PTS_DIR
        || file->special == MICROS_VFS_VIRT_DEV_MAPPER_DIR
        || file->special == MICROS_VFS_VIRT_PROC_DIR
        || file->special == MICROS_VFS_VIRT_PROC_NET_DIR
        || file->special == MICROS_VFS_VIRT_PROC_PERF_DIR
        || file->special == MICROS_VFS_VIRT_PROC_SYS_DIR
        || file->special == MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR
        || file->special == MICROS_VFS_VIRT_PROC_SYS_VM_DIR;
}

bool vfs_virtual_file_is_valid(const struct micros_vfs_open_file *file)
{
    if (file == NULL) {
        return false;
    }
    if (file->kind == MICROS_VFS_OBJECT_CHARDEV) {
        return file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && file->vnode == 0
            && file->special >= MICROS_VFS_DEV_NULL
            && file->special <= MICROS_VFS_DEV_RANDOM
            && (file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) == file->access
            && file->position == 0;
    }
    if (file->kind == MICROS_VFS_OBJECT_VIRTUAL) {
        bool id_ok = false;

        if (file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE) {
            id_ok = file->vnode == 0
                && (file->special == MICROS_VFS_VIRT_DEV_DIR
                    || file->special == MICROS_VFS_VIRT_DEV_PTS_DIR
                    || file->special == MICROS_VFS_VIRT_DEV_MAPPER_DIR
                    || (file->special >= MICROS_VFS_VIRT_PROC_DIR
                        && file->special <= MICROS_VFS_VIRT_PROC_MEMINFO)
                    || (file->special >= MICROS_VFS_VIRT_PROC_SERVICES
                        && file->special <= MICROS_VFS_VIRT_PROC_SERVICE_CTL));
        } else if (file->virt_subkind == MICROS_VFS_VIRT_SUB_LOOP) {
            id_ok = file->vnode == 0 && file->special < MICROS_VFS_LOOP_CAPACITY;
        } else if (file->virt_subkind == MICROS_VFS_VIRT_SUB_CRYPT) {
            id_ok = file->vnode == 0 && file->special < MICROS_VFS_CRYPT_CAPACITY;
        } else if (file->virt_subkind == MICROS_VFS_VIRT_SUB_VDISK) {
            id_ok = file->vnode == 0 && file->special < MICROS_VFS_VDISK_CAPACITY;
        } else if (file->virt_subkind == MICROS_VFS_VIRT_SUB_PART) {
            id_ok = file->vnode == 0 && file->special < MICROS_VFS_PART_CAPACITY;
        } else if (
            file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_DIR
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_STATUS
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_LIMITS
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_NS
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_CGROUP
        ) {
            id_ok = vfs_endpoint_is_canonical(file->proc_endpoint);
        }
        bool is_ctl = file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && (file->special == MICROS_VFS_VIRT_PROC_NET_CTL
                || file->special == MICROS_VFS_VIRT_PROC_PERF_CTL
                || file->special == MICROS_VFS_VIRT_PROC_SERVICE_CTL);
        bool is_rw_sysctl = (file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && (file->special == MICROS_VFS_VIRT_PROC_SYS_ASLR
                || file->special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM
                || file->special == MICROS_VFS_VIRT_PROC_RNG_DRIVER))
            || vfs_blk_open_file_is_blkdev(file);
        bool access_ok = is_ctl
            ? ((file->access & MICROS_VFS_ACCESS_WRITE) != 0U
               && (file->access & ~MICROS_VFS_ACCESS_DEFINED_MASK) == 0U
               && (file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) == file->access)
            : is_rw_sysctl
                ? ((file->access & (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE)) != 0U
                   && (file->access & ~MICROS_VFS_ACCESS_DEFINED_MASK) == 0U
                   && (file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) == file->access)
                : (file->access == MICROS_VFS_ACCESS_READ
                   && (file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) == MICROS_VFS_ACCESS_READ);
        return id_ok
            && file->position <= (uint64_t)INT64_MAX
            && access_ok;
    }
    return false;
}

uint64_t vfs_virt_query_monotonic_ticks(const struct micros_vfs_io *io)
{
    struct micros_vfs_tty_request req;
    struct micros_vfs_tty_response resp;

    vfs_zero_bytes(&req, sizeof(req));
    req.operation = MICROS_VFS_TTY_CLOCK;
    req.request_id = UINT64_MAX;
    vfs_zero_bytes(&resp, sizeof(resp));

    if (io == NULL || io->tty_call == NULL) {
        return 0;
    }
    if (vfs_console_call(io, &req, &resp) != MICROS_VFS_CORE_OK
        || resp.request_id != UINT64_MAX || resp.result != MICROS_TTY_RESULT_OK) {
        return 0;
    }
    return resp.transferred_count;
}

static enum micros_vfs_blk_dev_kind virt_subkind_to_blk_kind(uint8_t subkind)
{
    switch (subkind) {
    case MICROS_VFS_VIRT_SUB_LOOP: return MICROS_VFS_BLK_DEV_LOOP;
    case MICROS_VFS_VIRT_SUB_CRYPT: return MICROS_VFS_BLK_DEV_CRYPT;
    case MICROS_VFS_VIRT_SUB_VDISK: return MICROS_VFS_BLK_DEV_VDISK;
    case MICROS_VFS_VIRT_SUB_PART: return MICROS_VFS_BLK_DEV_PART;
    default: return MICROS_VFS_BLK_DEV_NONE;
    }
}

static bool virt_subkind_is_blk(uint8_t subkind)
{
    return virt_subkind_to_blk_kind(subkind) != MICROS_VFS_BLK_DEV_NONE;
}

static uint32_t virtual_mode(uint8_t kind, uint8_t subkind, uint16_t special)
{
    if (kind == MICROS_VFS_OBJECT_CHARDEV) {
        return MICROS_VFS_MODE_CHAR | UINT32_C(0666);
    }
    if (virt_subkind_is_blk(subkind)) {
        return MICROS_VFS_MODE_BLOCK | UINT32_C(0600);
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_DIR) {
        return MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
    }
    if (
        subkind == MICROS_VFS_VIRT_SUB_PID_STATUS
        || subkind == MICROS_VFS_VIRT_SUB_PID_LIMITS
        || subkind == MICROS_VFS_VIRT_SUB_PID_NS
        || subkind == MICROS_VFS_VIRT_SUB_PID_CGROUP
    ) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0400);
    }
    if (special == MICROS_VFS_VIRT_DEV_DIR || special == MICROS_VFS_VIRT_DEV_PTS_DIR
        || special == MICROS_VFS_VIRT_DEV_MAPPER_DIR) {
        return MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    }
    if (special == MICROS_VFS_VIRT_PROC_SELF) {
        return MICROS_VFS_MODE_SYMLINK | UINT32_C(0777);
    }
    if (
        special == MICROS_VFS_VIRT_PROC_DIR
        || special == MICROS_VFS_VIRT_PROC_NET_DIR
        || special == MICROS_VFS_VIRT_PROC_PERF_DIR
        || special == MICROS_VFS_VIRT_PROC_SYS_DIR
        || special == MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR
        || special == MICROS_VFS_VIRT_PROC_SYS_VM_DIR
    ) {
        return MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_CTL
        || special == MICROS_VFS_VIRT_PROC_PERF_CTL
        || special == MICROS_VFS_VIRT_PROC_SERVICE_CTL) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0200);
    }
    if (special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0400);
    }
    if (special == MICROS_VFS_VIRT_PROC_RNG_DRIVER) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0600);
    }
    if (special == MICROS_VFS_VIRT_PROC_SYS_ASLR
        || special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644);
    }
    return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
}

static uint64_t virtual_inode(
    uint8_t kind, uint8_t subkind, uint16_t special, micros_endpoint_t ep
)
{
    if (kind == MICROS_VFS_OBJECT_CHARDEV) {
        return UINT64_C(0x00001000) + (uint64_t)special;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_LOOP) {
        return UINT64_C(0x00001100) + (uint64_t)special;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_CRYPT) {
        return UINT64_C(0x00001200) + (uint64_t)special;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_VDISK) {
        return UINT64_C(0x00001300) + (uint64_t)special;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PART) {
        return UINT64_C(0x00001400) + (uint64_t)special;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_DIR) {
        uint64_t gen = (uint64_t)(ep >> MICROS_ENDPOINT_SLOT_BITS);
        uint64_t slot = (uint64_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));

        return ((gen != 0 ? gen : UINT64_C(1)) << 32) | (UINT64_C(0x7f000100) + slot);
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_STATUS) {
        uint64_t gen = (uint64_t)(ep >> MICROS_ENDPOINT_SLOT_BITS);
        uint64_t slot = (uint64_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));

        return ((gen != 0 ? gen : UINT64_C(1)) << 32) | (UINT64_C(0x7f000200) + slot);
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_LIMITS) {
        uint64_t gen = (uint64_t)(ep >> MICROS_ENDPOINT_SLOT_BITS);
        uint64_t slot = (uint64_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));

        return ((gen != 0 ? gen : UINT64_C(1)) << 32) | (UINT64_C(0x7f000300) + slot);
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
        uint64_t gen = (uint64_t)(ep >> MICROS_ENDPOINT_SLOT_BITS);
        uint64_t slot = (uint64_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));

        return ((gen != 0 ? gen : UINT64_C(1)) << 32) | (UINT64_C(0x7f000400) + slot);
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_NS) {
        uint64_t gen = (uint64_t)(ep >> MICROS_ENDPOINT_SLOT_BITS);
        uint64_t slot = (uint64_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));

        return ((gen != 0 ? gen : UINT64_C(1)) << 32) | (UINT64_C(0x7f000500) + slot);
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_CGROUP) {
        uint64_t gen = (uint64_t)(ep >> MICROS_ENDPOINT_SLOT_BITS);
        uint64_t slot = (uint64_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));

        return ((gen != 0 ? gen : UINT64_C(1)) << 32) | (UINT64_C(0x7f000600) + slot);
    }
    return (UINT64_C(1) << 32) | (UINT64_C(0x7f000000) + (uint64_t)special);
}


static bool virt_maps_caller_authorized(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_process_record *target
)
{
    const struct micros_vfs_process_record *caller = &state->processes[process_slot];

    if (vfs_process_is_chrooted(state, process_slot)) {
        return false;
    }
    if (caller->euid == 0U) {
        return true;
    }
    if (target == NULL) {
        return false;
    }
    return caller->euid == target->euid
        && target->ruid == target->euid
        && target->rgid == target->egid;
}

void vfs_virtual_open(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t descriptor,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint32_t flags = request->open_flags;
    bool excl_create = (flags & (MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE))
        == (MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE);
    bool nofollow = (flags & MICROS_VFS_OPEN_NOFOLLOW) != 0 || excl_create;
    struct vfs_virt_path vp;

    parse_virtual_path(state, process_slot, request, state->client_page, request->path_length, nofollow, &vp);
    if (!vp.is_virtual || vp.error != MICROS_VFS_RESULT_OK) {
        enum micros_vfs_result err = vp.is_virtual ? vp.error : MICROS_VFS_RESULT_NOT_FOUND;

        if (err == MICROS_VFS_RESULT_NOT_FOUND && (flags & MICROS_VFS_OPEN_CREATE) != 0) {
            err = MICROS_VFS_RESULT_READ_ONLY;
        }
        vfs_prepare_result(request, err, action);
        return;
    }
    if (excl_create) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_EXISTS, action);
        return;
    }
    if (vp.kind == MICROS_VFS_OBJECT_VIRTUAL && vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
        && vp.special == MICROS_VFS_VIRT_PROC_SELF) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_LOOP, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_EXEC) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
        return;
    }
    if (vp.kind == MICROS_VFS_OBJECT_CHARDEV) {
        if (vfs_mount_is_nodev(state, 0U)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return;
        }
        if ((flags & MICROS_VFS_OPEN_DIRECTORY) != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_DIRECTORY, action);
            return;
        }
        state->open_files[open_file_slot] = (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_CHARDEV,
            .special = vp.special,
            .access = (uint16_t)(flags & MICROS_VFS_ACCESS_DEFINED_MASK),
            .open_flags = (uint16_t)(
                flags & (MICROS_VFS_ACCESS_DEFINED_MASK | MICROS_VFS_STATUS_SETTABLE_MASK)
            ),
            .reference_count = 1,
        };
        process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
        process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->descriptor = (uint32_t)descriptor;
        action->mode = virtual_mode(vp.kind, vp.virt_subkind, vp.special);
        return;
    }
    if (virt_subkind_is_blk(vp.virt_subkind)) {
        enum micros_vfs_blk_dev_kind dk = virt_subkind_to_blk_kind(vp.virt_subkind);

        if (vfs_mount_is_nodev(state, 0U) || process->euid != 0U
            || vfs_process_is_chrooted(state, process_slot)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return;
        }
        if ((flags & MICROS_VFS_OPEN_DIRECTORY) != 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_DIRECTORY, action);
            return;
        }
        if ((flags & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC)) != 0U
            && vfs_blk_dev_is_readonly_ex(state, dk, (uint8_t)vp.special)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return;
        }
        state->open_files[open_file_slot] = (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_VIRTUAL,
            .virt_subkind = vp.virt_subkind,
            .special = vp.special,
            .access = (uint16_t)(flags & MICROS_VFS_ACCESS_DEFINED_MASK),
            .open_flags = (uint16_t)(
                flags & (MICROS_VFS_ACCESS_DEFINED_MASK | MICROS_VFS_STATUS_SETTABLE_MASK)
            ),
            .reference_count = 1,
        };
        vfs_blk_on_open(state, vp.virt_subkind, vp.special);
        process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
        process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->descriptor = (uint32_t)descriptor;
        action->mode = virtual_mode(vp.kind, vp.virt_subkind, vp.special);
        return;
    }
    bool is_dir = vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_DIR
        || (vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && (vp.special == MICROS_VFS_VIRT_DEV_DIR
                || vp.special == MICROS_VFS_VIRT_DEV_PTS_DIR
                || vp.special == MICROS_VFS_VIRT_DEV_MAPPER_DIR
                || vp.special == MICROS_VFS_VIRT_PROC_DIR
                || vp.special == MICROS_VFS_VIRT_PROC_NET_DIR
                || vp.special == MICROS_VFS_VIRT_PROC_PERF_DIR
                || vp.special == MICROS_VFS_VIRT_PROC_SYS_DIR
                || vp.special == MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR
                || vp.special == MICROS_VFS_VIRT_PROC_SYS_VM_DIR));

    if (is_dir && (flags & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC | MICROS_VFS_OPEN_CREATE)) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_IS_DIRECTORY, action);
        return;
    }
    if (!is_dir && (flags & MICROS_VFS_OPEN_DIRECTORY) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_DIRECTORY, action);
        return;
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
        const struct micros_vfs_process_record *target =
            vfs_virt_lookup_live_proc_by_endpoint(state, vp.proc_endpoint, NULL);

        if (target == NULL) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
            return;
        }
        if ((flags & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC)) != 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return;
        }
        if (!virt_maps_caller_authorized(state, process_slot, target)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return;
        }
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
        && vp.special == MICROS_VFS_VIRT_PROC_RNG_DRIVER) {
        if (
            process->euid != 0U
            || vfs_process_is_chrooted(state, process_slot)
            || state->container[process_slot].pid_ns != 0U
            || state->container[process_slot].net_ns != 0U
            || state->container[process_slot].mnt_ns != 0U
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
            return;
        }
        uint16_t acc = (uint16_t)(flags & MICROS_VFS_ACCESS_DEFINED_MASK);
        if ((acc & (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE)) == 0U) {
            acc = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE;
        }
        struct micros_vfs_open_file opened = {
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_VIRTUAL,
            .virt_subkind = MICROS_VFS_VIRT_SUB_NONE,
            .special = vp.special,
            .access = acc,
            .open_flags = (uint16_t)(acc | (flags & MICROS_VFS_STATUS_SETTABLE_MASK)),
            .reference_count = 1,
        };

        state->open_files[open_file_slot] = opened;
        process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
        process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->descriptor = (uint32_t)descriptor;
        action->mode = virtual_mode(vp.kind, vp.virt_subkind, vp.special);
        return;
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
        && (vp.special == MICROS_VFS_VIRT_PROC_SYS_ASLR
            || vp.special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM)) {
        bool want_write = (flags & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC)) != 0U;

        if (want_write && (process->euid != 0U || vfs_process_is_chrooted(state, process_slot))) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return;
        }
        uint16_t acc = (uint16_t)(flags & MICROS_VFS_ACCESS_DEFINED_MASK);
        if ((acc & (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE)) == 0U) {
            acc = MICROS_VFS_ACCESS_READ;
        }
        struct micros_vfs_open_file opened = {
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_VIRTUAL,
            .virt_subkind = MICROS_VFS_VIRT_SUB_NONE,
            .special = vp.special,
            .access = acc,
            .open_flags = (uint16_t)(acc | (flags & MICROS_VFS_STATUS_SETTABLE_MASK)),
            .reference_count = 1,
        };

        state->open_files[open_file_slot] = opened;
        process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
        process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->descriptor = (uint32_t)descriptor;
        action->mode = virtual_mode(vp.kind, vp.virt_subkind, vp.special);
        return;
    }
    bool is_ctl = vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
        && (vp.special == MICROS_VFS_VIRT_PROC_NET_CTL
            || vp.special == MICROS_VFS_VIRT_PROC_PERF_CTL
            || vp.special == MICROS_VFS_VIRT_PROC_SERVICE_CTL);

    if (is_ctl) {
        if (
            process->euid != 0U
            || vfs_process_is_chrooted(state, process_slot)
            || (flags & MICROS_VFS_OPEN_WRITE) == 0U
            || (vp.special == MICROS_VFS_VIRT_PROC_SERVICE_CTL
                && (state->container[process_slot].pid_ns != 0U
                    || state->container[process_slot].mnt_ns != 0U
                    || state->container[process_slot].net_ns != 0U))
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return;
        }
        struct micros_vfs_open_file opened = {
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_VIRTUAL,
            .virt_subkind = MICROS_VFS_VIRT_SUB_NONE,
            .special = vp.special,
            .access = (uint16_t)(flags & MICROS_VFS_ACCESS_DEFINED_MASK),
            .open_flags = (uint16_t)(
                flags & (MICROS_VFS_ACCESS_DEFINED_MASK | MICROS_VFS_STATUS_SETTABLE_MASK)
            ),
            .reference_count = 1,
        };

        state->open_files[open_file_slot] = opened;
        process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
        process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->descriptor = (uint32_t)descriptor;
        action->mode = virtual_mode(vp.kind, vp.virt_subkind, vp.special);
        return;
    }
    if (
        vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
        && vp.special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES
    ) {
        if ((flags & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC)) != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return;
        }
        if (process->euid != 0U || vfs_process_is_chrooted(state, process_slot)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return;
        }
        if (!vfs_proc_sys_perf_try_acquire_slot(state, &state->open_files[open_file_slot])) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return;
        }
    }
    if (!is_dir && (flags & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC)) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
        return;
    }
    struct micros_vfs_open_file opened = {
        .state = MICROS_VFS_OPEN_FILE_ACTIVE,
        .kind = MICROS_VFS_OBJECT_VIRTUAL,
        .virt_subkind = vp.virt_subkind,
        .access = MICROS_VFS_ACCESS_READ,
        .open_flags = (uint16_t)(
            MICROS_VFS_ACCESS_READ | (flags & MICROS_VFS_STATUS_SETTABLE_MASK)
        ),
        .reference_count = 1,
    };

    if (vp.virt_subkind != MICROS_VFS_VIRT_SUB_NONE) {
        opened.proc_endpoint = vp.proc_endpoint;
    } else {
        opened.special = vp.special;
    }
    state->open_files[open_file_slot] = opened;
    process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
    process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = virtual_mode(vp.kind, vp.virt_subkind, vp.special);
}

void vfs_virtual_path_metadata(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    bool nofollow = (request->type == MICROS_VFS_MESSAGE_STAT
                     && (request->flags & MICROS_VFS_STAT_NOFOLLOW) != 0)
        || (request->type == MICROS_VFS_MESSAGE_UTIMENS
            && (request->flags & MICROS_VFS_PATH_NOFOLLOW) != 0);
    struct vfs_virt_path vp;

    parse_virtual_path(state, process_slot, request, state->client_page, request->path_length, nofollow, &vp);
    if (!vp.is_virtual || vp.error != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(
            request,
            vp.is_virtual ? vp.error : MICROS_VFS_RESULT_NOT_FOUND,
            action
        );
        return;
    }
    uint32_t mode = virtual_mode(vp.kind, vp.virt_subkind, vp.special);
    uint32_t owner_uid = 0U;
    uint32_t owner_gid = 0U;

    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
        const struct micros_vfs_process_record *target =
            vfs_virt_lookup_live_proc_by_endpoint(state, vp.proc_endpoint, NULL);

        if (target == NULL) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
            return;
        }
        owner_uid = target->euid;
        owner_gid = target->egid;
    }

    if (request->type == MICROS_VFS_MESSAGE_ACCESS) {
        bool use_real = (request->mode & MICROS_VFS_ACCESS_EACCESS) == 0;
        uint32_t want = request->mode & MICROS_VFS_ACCESS_MODE_MASK;
        const struct micros_vfs_process_record *proc = &state->processes[process_slot];
        bool ok = vfs_cred_check_permission(proc, mode, owner_uid, owner_gid, want, use_real);

        if (
            ok
            && vp.kind == MICROS_VFS_OBJECT_VIRTUAL
            && (vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS
                || (vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                    && (vp.special == MICROS_VFS_VIRT_PROC_NET_CTL
                        || vp.special == MICROS_VFS_VIRT_PROC_PERF_CTL
                        || vp.special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES
                        || vp.special == MICROS_VFS_VIRT_PROC_RNG_DRIVER
                        || vp.special == MICROS_VFS_VIRT_PROC_SERVICE_CTL
                        || ((vp.special == MICROS_VFS_VIRT_PROC_SYS_ASLR
                             || vp.special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM)
                            && (want & MICROS_VFS_W_OK) != 0))))
            && vfs_process_is_chrooted(state, process_slot)
        ) {
            ok = false;
        }
        if (
            ok
            && vp.kind == MICROS_VFS_OBJECT_VIRTUAL
            && vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && (vp.special == MICROS_VFS_VIRT_PROC_NET_CTL
                || vp.special == MICROS_VFS_VIRT_PROC_PERF_CTL
                || vp.special == MICROS_VFS_VIRT_PROC_SERVICE_CTL)
            && (want & MICROS_VFS_R_OK) != 0
        ) {
            ok = false;
        }
        if (
            ok
            && vp.kind == MICROS_VFS_OBJECT_VIRTUAL
            && virt_subkind_is_blk(vp.virt_subkind)
        ) {
            enum micros_vfs_blk_dev_kind dk = virt_subkind_to_blk_kind(vp.virt_subkind);

            if (vfs_process_is_chrooted(state, process_slot)
                || ((want & MICROS_VFS_W_OK) != 0
                    && vfs_blk_dev_is_readonly_ex(state, dk, (uint8_t)vp.special))) {
                ok = false;
            }
        }
        if (
            ok
            && vp.kind == MICROS_VFS_OBJECT_VIRTUAL
            && (want & MICROS_VFS_W_OK) != 0
            && !(virt_subkind_is_blk(vp.virt_subkind)
                 || (vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                     && (vp.special == MICROS_VFS_VIRT_PROC_NET_CTL
                         || vp.special == MICROS_VFS_VIRT_PROC_PERF_CTL
                         || vp.special == MICROS_VFS_VIRT_PROC_RNG_DRIVER
                         || vp.special == MICROS_VFS_VIRT_PROC_SERVICE_CTL
                         || vp.special == MICROS_VFS_VIRT_PROC_SYS_ASLR
                         || vp.special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM)))
        ) {
            ok = false;
        }
        if (
            ok
            && vp.kind == MICROS_VFS_OBJECT_VIRTUAL
            && vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS
            && (want & MICROS_VFS_R_OK) != 0U
        ) {
            const struct micros_vfs_process_record *target =
                vfs_virt_lookup_live_proc_by_endpoint(state, vp.proc_endpoint, NULL);
            uint32_t check_uid = use_real ? proc->ruid : proc->euid;

            if (target != NULL && check_uid != 0U
                && (target->ruid != target->euid || target->rgid != target->egid)) {
                ok = false;
            }
        }
        vfs_prepare_result(request, ok ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_ACCESS, action);
        return;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->mode = mode;
    action->position = virtual_inode(vp.kind, vp.virt_subkind, vp.special, vp.proc_endpoint);
    action->uid = owner_uid;
    action->gid = owner_gid;
    if (request->type == MICROS_VFS_MESSAGE_STAT && vp.kind == MICROS_VFS_OBJECT_VIRTUAL) {
        if (virt_subkind_is_blk(vp.virt_subkind)) {
            action->transferred_count = vfs_blk_dev_size_bytes_ex(
                state, virt_subkind_to_blk_kind(vp.virt_subkind), (uint8_t)vp.special
            );
        } else if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE && vp.special == MICROS_VFS_VIRT_PROC_SELF) {
            char pid_buf[24];
            uint64_t self_pid = vfs_virt_visible_pid_for_caller(state, process_slot, process_slot);
            size_t n = vfs_virt_append_u64(
                pid_buf, sizeof(pid_buf), 0,
                self_pid != 0U ? self_pid : state->processes[process_slot].semantic_pid
            );

            action->transferred_count = (uint64_t)n;
        } else if (
            vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_STATUS
            || vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_LIMITS
            || vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_NS
            || vp.virt_subkind == MICROS_VFS_VIRT_SUB_PID_CGROUP
            || (vp.virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && vp.special != MICROS_VFS_VIRT_DEV_DIR
                && vp.special != MICROS_VFS_VIRT_DEV_PTS_DIR
                && vp.special != MICROS_VFS_VIRT_DEV_MAPPER_DIR
                && vp.special != MICROS_VFS_VIRT_PROC_DIR
                && vp.special != MICROS_VFS_VIRT_PROC_NET_DIR
                && vp.special != MICROS_VFS_VIRT_PROC_PERF_DIR
                && vp.special != MICROS_VFS_VIRT_PROC_SYS_DIR
                && vp.special != MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR
                && vp.special != MICROS_VFS_VIRT_PROC_SYS_VM_DIR)
        ) {
            action->transferred_count = (uint64_t)vfs_proc_sys_format_file(
                state, process_slot, vp.virt_subkind, vp.special, vp.proc_endpoint, io,
                vfs_virtual_text_buf, sizeof(vfs_virtual_text_buf)
            );
        }
    }
}

void vfs_virtual_fstat(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *file,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    bool is_blk = vfs_blk_open_file_is_blkdev(file);
    uint16_t sp = (file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE || is_blk) ? file->special : 0;
    micros_endpoint_t ep = (file->virt_subkind != MICROS_VFS_VIRT_SUB_NONE && !is_blk)
        ? file->proc_endpoint : 0;

    action->mode = virtual_mode(file->kind, file->virt_subkind, sp);
    action->position = virtual_inode(file->kind, file->virt_subkind, sp, ep);
    action->uid = 0;
    action->gid = 0;
    if (is_blk) {
        action->transferred_count = vfs_blk_dev_size_bytes_ex(
            state, virt_subkind_to_blk_kind(file->virt_subkind), (uint8_t)file->special
        );
        return;
    }
    if (file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
        const struct micros_vfs_process_record *target =
            vfs_virt_lookup_live_proc_by_endpoint(state, ep, NULL);

        if (target != NULL) {
            action->uid = target->euid;
            action->gid = target->egid;
        }
        return;
    }
    if (file->kind == MICROS_VFS_OBJECT_VIRTUAL && !vfs_virtual_open_file_is_dir(file)) {
        action->transferred_count = (uint64_t)vfs_proc_sys_format_file(
            state, process_slot, file->virt_subkind, sp, ep, io,
            vfs_virtual_text_buf, sizeof(vfs_virtual_text_buf)
        );
    }
}

enum micros_vfs_core_error vfs_virtual_readlink(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct vfs_virt_path vp;

    parse_virtual_path(state, process_slot, request, state->client_page, request->path_length, true, &vp);
    if (!vp.is_virtual || vp.error != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(
            request,
            vp.is_virtual ? vp.error : MICROS_VFS_RESULT_NOT_FOUND,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (vp.kind != MICROS_VFS_OBJECT_VIRTUAL || vp.virt_subkind != MICROS_VFS_VIRT_SUB_NONE
        || vp.special != MICROS_VFS_VIRT_PROC_SELF) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    char target[24];
    uint64_t self_pid = vfs_virt_visible_pid_for_caller(state, process_slot, process_slot);
    size_t len = vfs_virt_append_u64(
        target, sizeof(target), 0,
        self_pid != 0U ? self_pid : state->processes[process_slot].semantic_pid
    );
    size_t copied = (size_t)request->count < len ? (size_t)request->count : len;

    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context,
        MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        (uint8_t *)target,
        copied
    );

    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = (uint64_t)copied;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_result vfs_virtual_seek(
    const struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    if (file->kind == MICROS_VFS_OBJECT_CHARDEV) {
        if (
            request->command != MICROS_VFS_SEEK_SET
            && request->command != MICROS_VFS_SEEK_CUR
            && request->command != MICROS_VFS_SEEK_END
        ) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        file->position = 0;
        action->position = 0;
        return MICROS_VFS_RESULT_OK;
    }
    if (vfs_virtual_open_file_is_dir(file)) {
        if (
            (enum micros_vfs_seek_whence)request->command == MICROS_VFS_SEEK_SET
            && request->seek_offset == 0
        ) {
            file->position = 0;
            action->position = 0;
            return MICROS_VFS_RESULT_OK;
        }
        return MICROS_VFS_RESULT_IS_DIRECTORY;
    }
    if (
        file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
        && (file->special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES
            || file->special == MICROS_VFS_VIRT_PROC_PERF_CTL
            || file->special == MICROS_VFS_VIRT_PROC_NET_CTL
            || file->special == MICROS_VFS_VIRT_PROC_SERVICE_CTL)
    ) {
        return MICROS_VFS_RESULT_NOT_SEEKABLE;
    }
    int64_t base;

    switch ((enum micros_vfs_seek_whence)request->command) {
    case MICROS_VFS_SEEK_SET: base = 0; break;
    case MICROS_VFS_SEEK_CUR: base = (int64_t)file->position; break;
    case MICROS_VFS_SEEK_END: {
        if (vfs_blk_open_file_is_blkdev(file)) {
            base = (int64_t)vfs_blk_dev_size_bytes_ex(
                state, virt_subkind_to_blk_kind(file->virt_subkind), (uint8_t)file->special
            );
            break;
        }
        if (file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
            /* Match stat/fstat non-leaking size 0 and avoid unauthenticated VM queries. */
            base = 0;
            break;
        }
        uint16_t sp = file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE ? file->special : 0;
        micros_endpoint_t ep = file->virt_subkind != MICROS_VFS_VIRT_SUB_NONE ? file->proc_endpoint : 0;

        base = (int64_t)vfs_proc_sys_format_file(
            state, process_slot, file->virt_subkind, sp, ep, io,
            vfs_virtual_text_buf, sizeof(vfs_virtual_text_buf)
        );
        break;
    }
    default: return MICROS_VFS_RESULT_MALFORMED;
    }
    if (request->seek_offset < -base || request->seek_offset > INT64_MAX - base) {
        return MICROS_VFS_RESULT_RANGE;
    }
    file->position = (uint64_t)(base + request->seek_offset);
    file->virt_flags &= (uint8_t)~MICROS_VFS_VIRT_FLAG_EOF;
    action->position = file->position;
    return MICROS_VFS_RESULT_OK;
}


static bool get_virtual_dirent(
    const struct micros_vfs_state *state,
    size_t caller_slot,
    const struct micros_vfs_open_file *file,
    size_t index,
    uint64_t *ino_out,
    uint32_t *mode_out,
    char name_out[MICROS_VFS_BLK_NAME_MAX],
    size_t *name_len_out
)
{
    const uint64_t root_ino = state->vnodes[0].node;
    const uint64_t ptmx_ino = (uint64_t)(MICROS_VFS_PTY_CAPACITY + 1U) + MICROS_VFS_PIPE_CAPACITY + 1U;
    static const struct {
        const char *name;
        uint32_t mode;
        uint64_t ino;
    } dev_entries[] = {
        {".", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), (UINT64_C(1) << 32) | UINT64_C(0x7f000001)},
        {"..", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), 0}, /* filled with root_ino */
        {"console", MICROS_VFS_MODE_CHAR | UINT32_C(0600), UINT64_C(1)},
        {"tty", MICROS_VFS_MODE_CHAR | UINT32_C(0666), UINT64_C(2)},
        {"null", MICROS_VFS_MODE_CHAR | UINT32_C(0666), UINT64_C(0x00001001)},
        {"zero", MICROS_VFS_MODE_CHAR | UINT32_C(0666), UINT64_C(0x00001002)},
        {"full", MICROS_VFS_MODE_CHAR | UINT32_C(0666), UINT64_C(0x00001003)},
        {"urandom", MICROS_VFS_MODE_CHAR | UINT32_C(0666), UINT64_C(0x00001004)},
        {"random", MICROS_VFS_MODE_CHAR | UINT32_C(0666), UINT64_C(0x00001005)},
        {"ptmx", MICROS_VFS_MODE_CHAR | UINT32_C(0666), 0}, /* filled with ptmx_ino */
        {"pts", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), (UINT64_C(1) << 32) | UINT64_C(0x7f000002)},
        {"mapper", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), (UINT64_C(1) << 32) | UINT64_C(0x7f000003)},
    };
    static const struct {
        const char *name;
        uint32_t mode;
        uint64_t ino;
    } proc_static[] = {
        {".", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000010)},
        {"..", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755), 0}, /* filled with root_ino */
        {"version", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000011)},
        {"mounts", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000012)},
        {"uptime", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000013)},
        {"cpuinfo", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000014)},
        {"meminfo", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000015)},
        {"self", MICROS_VFS_MODE_SYMLINK | UINT32_C(0777), (UINT64_C(1) << 32) | UINT64_C(0x7f000016)},
        {"services", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000017)},
        {"net", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000018)},
        {"stat", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000021)},
        {"vmstat", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000022)},
        {"swaps", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00002b)},
        {"cgroups", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00002f)},
        {"lockstat", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000030)},
        {"blk", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000031)},
        {"platform", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000036)},
        {"perf", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000023)},
        {"sys", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000027)},
    };
    static const struct {
        const char *name;
        uint32_t mode;
        uint64_t ino;
    } proc_sys_static[] = {
        {".", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000027)},
        {"..", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000010)},
        {"kernel", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000028)},
        {"vm", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f00002c)},
    };
    static const struct {
        const char *name;
        uint32_t mode;
        uint64_t ino;
    } proc_sys_kernel_static[] = {
        {".", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000028)},
        {"..", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000027)},
        {"randomize_va_space", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644), (UINT64_C(1) << 32) | UINT64_C(0x7f000029)},
        {"hostname", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00002e)},
    };
    static const struct {
        const char *name;
        uint32_t mode;
        uint64_t ino;
    } proc_sys_vm_static[] = {
        {".", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f00002c)},
        {"..", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000027)},
        {"reclaim_limit", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644), (UINT64_C(1) << 32) | UINT64_C(0x7f00002d)},
    };
    static const struct {
        const char *name;
        uint32_t mode;
        uint64_t ino;
    } proc_perf_static[] = {
        {".", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000023)},
        {"..", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000010)},
        {"ctl", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0200), (UINT64_C(1) << 32) | UINT64_C(0x7f000026)},
        {"samples", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0400), (UINT64_C(1) << 32) | UINT64_C(0x7f000025)},
        {"stat", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000024)},
    };
    static const struct {
        const char *name;
        uint32_t mode;
        uint64_t ino;
    } proc_net_static[] = {
        {".", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000018)},
        {"..", MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555), (UINT64_C(1) << 32) | UINT64_C(0x7f000010)},
        {"arp", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00001c)},
        {"bridge", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000034)},
        {"conntrack", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00001f)},
        {"ctl", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0200), (UINT64_C(1) << 32) | UINT64_C(0x7f000020)},
        {"dev", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000019)},
        {"fw", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00001e)},
        {"ipv6_route", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000035)},
        {"nat", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000033)},
        {"netns", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f000032)},
        {"route", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00001d)},
        {"tcp", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00001a)},
        {"udp", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00001b)},
        {"wg", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444), (UINT64_C(1) << 32) | UINT64_C(0x7f00002a)},
    };

    if (file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_DIR) {
        if (vfs_virt_lookup_live_proc_by_endpoint(state, file->proc_endpoint, NULL) == NULL) {
            return false;
        }
        if (index == 0) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_DIR, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, ".");
            return true;
        }
        if (index == 1) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000010);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, "..");
            return true;
        }
        if (index == 2) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_STATUS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, "status");
            return true;
        }
        if (index == 3) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_LIMITS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, "limits");
            return true;
        }
        if (index == 4) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_MAPS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0400);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, "maps");
            return true;
        }
        if (index == 5) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_NS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, "ns");
            return true;
        }
        if (index == 6) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_CGROUP, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, "cgroup");
            return true;
        }
        return false;
    }
    if (file->special == MICROS_VFS_VIRT_DEV_DIR) {
        size_t static_n = sizeof(dev_entries) / sizeof(dev_entries[0]);

        if (index < static_n) {
            *ino_out = index == 1 ? root_ino : (index == 9 ? ptmx_ino : dev_entries[index].ino);
            *mode_out = dev_entries[index].mode;
            *name_len_out = vfs_virt_append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, dev_entries[index].name);
            return true;
        }
        size_t seen = static_n;

        for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
            if (state->loops[i].in_use != 0U) {
                if (seen == index) {
                    *ino_out = UINT64_C(0x00001100) + (uint64_t)i;
                    *mode_out = MICROS_VFS_MODE_BLOCK | UINT32_C(0600);
                    size_t p = vfs_virt_append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, "loop");
                    *name_len_out = vfs_virt_append_u64(name_out, MICROS_VFS_BLK_NAME_MAX, p, (uint64_t)i);
                    return true;
                }
                ++seen;
            }
        }
        for (size_t i = 0U; i < MICROS_VFS_VDISK_CAPACITY; ++i) {
            if (state->vdisks[i].in_use != 0U) {
                if (seen == index) {
                    *ino_out = UINT64_C(0x00001300) + (uint64_t)i;
                    *mode_out = MICROS_VFS_MODE_BLOCK | UINT32_C(0600);
                    name_out[0] = 'v';
                    name_out[1] = 'd';
                    name_out[2] = (char)state->vdisks[i].name_letter;
                    name_out[3] = '\0';
                    *name_len_out = 3U;
                    return true;
                }
                ++seen;
            }
        }
        for (size_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
            if (state->parts[i].in_use != 0U) {
                if (seen == index) {
                    char pname[16];

                    vfs_blk_format_part_name(state, (uint8_t)i, pname, sizeof(pname));
                    *ino_out = UINT64_C(0x00001400) + (uint64_t)i;
                    *mode_out = MICROS_VFS_MODE_BLOCK | UINT32_C(0600);
                    *name_len_out = vfs_virt_append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, pname);
                    return true;
                }
                ++seen;
            }
        }
        return false;
    }
    if (file->special == MICROS_VFS_VIRT_DEV_MAPPER_DIR) {
        if (index == 0) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000003);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            *name_len_out = vfs_virt_append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, ".");
            return true;
        }
        if (index == 1) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000001);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            *name_len_out = vfs_virt_append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, "..");
            return true;
        }
        size_t seen = 2U;

        for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
            if (state->crypts[i].in_use != 0U) {
                if (seen == index) {
                    *ino_out = UINT64_C(0x00001200) + (uint64_t)i;
                    *mode_out = MICROS_VFS_MODE_BLOCK | UINT32_C(0600);
                    *name_len_out = vfs_virt_append_str(
                        name_out, MICROS_VFS_BLK_NAME_MAX, 0, state->crypts[i].name
                    );
                    return true;
                }
                ++seen;
            }
        }
        return false;
    }
    if (file->special == MICROS_VFS_VIRT_DEV_PTS_DIR) {
        if (index == 0) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000002);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, ".");
            return true;
        }
        if (index == 1) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000001);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, "..");
            return true;
        }
        size_t seen = 2;

        for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY; ++i) {
            if (state->ptys[i].master_open && state->ptys[i].granted) {
                if (seen == index) {
                    *ino_out = (uint64_t)(i + 1U) + MICROS_VFS_PIPE_CAPACITY + 1U;
                    *mode_out = MICROS_VFS_MODE_CHAR | UINT32_C(0620);
                    *name_len_out = vfs_virt_append_u64(name_out, 24, 0, (uint64_t)i);
                    return true;
                }
                ++seen;
            }
        }
        return false;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_NET_DIR) {
        if (index >= sizeof(proc_net_static) / sizeof(proc_net_static[0])) {
            return false;
        }
        *ino_out = proc_net_static[index].ino;
        *mode_out = proc_net_static[index].mode;
        *name_len_out = vfs_virt_append_str(name_out, 24, 0, proc_net_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_PERF_DIR) {
        if (index >= sizeof(proc_perf_static) / sizeof(proc_perf_static[0])) {
            return false;
        }
        *ino_out = proc_perf_static[index].ino;
        *mode_out = proc_perf_static[index].mode;
        *name_len_out = vfs_virt_append_str(name_out, 24, 0, proc_perf_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_SYS_DIR) {
        if (index >= sizeof(proc_sys_static) / sizeof(proc_sys_static[0])) {
            return false;
        }
        *ino_out = proc_sys_static[index].ino;
        *mode_out = proc_sys_static[index].mode;
        *name_len_out = vfs_virt_append_str(name_out, 24, 0, proc_sys_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR) {
        if (index >= sizeof(proc_sys_kernel_static) / sizeof(proc_sys_kernel_static[0])) {
            return false;
        }
        *ino_out = proc_sys_kernel_static[index].ino;
        *mode_out = proc_sys_kernel_static[index].mode;
        *name_len_out = vfs_virt_append_str(name_out, 24, 0, proc_sys_kernel_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_SYS_VM_DIR) {
        if (index >= sizeof(proc_sys_vm_static) / sizeof(proc_sys_vm_static[0])) {
            return false;
        }
        *ino_out = proc_sys_vm_static[index].ino;
        *mode_out = proc_sys_vm_static[index].mode;
        *name_len_out = vfs_virt_append_str(name_out, 24, 0, proc_sys_vm_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_DIR) {
        size_t static_n = sizeof(proc_static) / sizeof(proc_static[0]);

        if (index < static_n) {
            *ino_out = index == 1 ? root_ino : proc_static[index].ino;
            *mode_out = proc_static[index].mode;
            *name_len_out = vfs_virt_append_str(name_out, 24, 0, proc_static[index].name);
            return true;
        }
        size_t seen = static_n;

        for (size_t s = 0; s < MICROS_VFS_PROCESS_CAPACITY; ++s) {
            uint64_t vis_pid = vfs_virt_visible_pid_for_caller(state, caller_slot, s);

            if (vis_pid != 0U) {
                if (seen == index) {
                    *ino_out = virtual_inode(
                        MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_DIR,
                        0, state->processes[s].endpoint
                    );
                    *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
                    *name_len_out = vfs_virt_append_u64(name_out, 24, 0, vis_pid);
                    return true;
                }
                ++seen;
            }
        }
    }
    return false;
}

static enum micros_vfs_core_error handle_virtual_getdents(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    bool posix_mode = (request->flags & MICROS_VFS_GETDENTS_POSIX) != 0;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    size_t max_bytes = request->count < MICROS_VFS_TRANSFER_MAX
        ? (size_t)request->count : MICROS_VFS_TRANSFER_MAX;
    size_t written = 0;
    size_t cursor = (size_t)open_file->position;

    if (request->count > 0) {
        if (vfs_validate_application_range(
                request, io, MICROS_GRANT_PERMISSION_WRITE, &result
            ) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    for (;;) {
        uint64_t ino = 0;
        uint32_t mode = 0;
        char name[MICROS_VFS_BLK_NAME_MAX];
        size_t name_len = 0;

        if (!get_virtual_dirent(state, process_slot, open_file, cursor, &ino, &mode, name, &name_len)) {
            break;
        }
        uint8_t rec[MICROS_VFS_DIRECTORY_RECORD_SIZE];
        size_t reclen;

        if (posix_mode) {
            reclen = (MICROS_VFS_POSIX_DENT_HEADER_SIZE + name_len + 1U
                      + (MICROS_VFS_POSIX_DENT_ALIGN - 1U))
                & ~(size_t)(MICROS_VFS_POSIX_DENT_ALIGN - 1U);
            if (reclen > max_bytes - written) {
                if (written == 0) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
                    return MICROS_VFS_CORE_OK;
                }
                break;
            }
            vfs_zero_bytes(rec, reclen);
            put_u64_le(rec, ino);
            put_u16_le(rec + 8, (uint16_t)reclen);
            rec[10] = virt_mode_to_dtype(mode);
            vfs_copy_bytes(rec + 11, name, name_len);
            rec[11 + name_len] = 0;
        } else {
            reclen = MICROS_VFS_DIRECTORY_RECORD_SIZE;
            if (reclen > max_bytes - written) {
                break;
            }
            vfs_zero_bytes(rec, reclen);
            put_u32_le(rec, MICROS_VFS_DIRECTORY_RECORD_SIZE);
            put_u32_le(rec + 4, mode);
            put_u32_le(rec + 8, (uint32_t)name_len);
            vfs_copy_bytes(rec + 16, name, name_len);
        }
        enum micros_vfs_client_result cr = io->client_copy(
            io->context,
            MICROS_VFS_CLIENT_TO_APPLICATION,
            request->source,
            request->grant,
            request->grant_offset + written,
            rec,
            reclen
        );

        if (cr == MICROS_VFS_CLIENT_INVARIANT) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        written += reclen;
        ++cursor;
    }
    open_file->position = (uint64_t)cursor;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    if (posix_mode) {
        action->mode = MICROS_VFS_GETDENTS_POSIX;
    }
    action->transferred_count = (uint64_t)written;
    action->position = open_file->position;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_virtual_file_read(
    const struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    uint16_t sp = open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE ? open_file->special : 0;
    micros_endpoint_t ep = open_file->virt_subkind != MICROS_VFS_VIRT_SUB_NONE
        ? open_file->proc_endpoint : 0;
    size_t len;
    size_t copied = 0;

    if (vfs_validate_application_range(
            request, io, MICROS_GRANT_PERMISSION_WRITE, &result
        ) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if ((open_file->virt_flags & MICROS_VFS_VIRT_FLAG_EOF) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->transferred_count = 0;
        action->position = open_file->position;
        return MICROS_VFS_CORE_OK;
    }
    len = vfs_proc_sys_format_file(
        state, process_slot, open_file->virt_subkind, sp, ep, io,
        vfs_virtual_text_buf, sizeof(vfs_virtual_text_buf)
    );
    if (open_file->position < (uint64_t)len) {
        size_t avail = len - (size_t)open_file->position;

        copied = (size_t)request->count < avail ? (size_t)request->count : avail;
        if (io == NULL || io->client_copy == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        enum micros_vfs_client_result cr = io->client_copy(
            io->context,
            MICROS_VFS_CLIENT_TO_APPLICATION,
            request->source,
            request->grant,
            request->grant_offset,
            (uint8_t *)(vfs_virtual_text_buf + (size_t)open_file->position),
            copied
        );

        if (cr == MICROS_VFS_CLIENT_INVARIANT) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        open_file->position += (uint64_t)copied;
    }
    if (open_file->position >= (uint64_t)len) {
        open_file->virt_flags |= MICROS_VFS_VIRT_FLAG_EOF;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = (uint64_t)copied;
    action->position = open_file->position;
    return MICROS_VFS_CORE_OK;
}


enum micros_vfs_core_error vfs_virtual_transfer(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;

    if (request->type == MICROS_VFS_MESSAGE_GETDENTS) {
        return handle_virtual_getdents(state, process_slot, open_file, request, io, action);
    }
    if (open_file->kind == MICROS_VFS_OBJECT_VIRTUAL) {
        if (vfs_blk_open_file_is_blkdev(open_file)) {
            bool is_write = request->type == MICROS_VFS_MESSAGE_WRITE;

            if (is_write && (state->shutdown_flags & MICROS_VFS_SHUTDOWN_QUIESCING) != 0U) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
                return MICROS_VFS_CORE_OK;
            }
            return vfs_blk_handle_rw(state, open_file, is_write, false, 0U, request, io, action);
        }
        if (request->type == MICROS_VFS_MESSAGE_WRITE) {
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && (open_file->special == MICROS_VFS_VIRT_PROC_NET_CTL
                    || open_file->special == MICROS_VFS_VIRT_PROC_PERF_CTL
                    || open_file->special == MICROS_VFS_VIRT_PROC_RNG_DRIVER
                    || open_file->special == MICROS_VFS_VIRT_PROC_SERVICE_CTL
                    || open_file->special == MICROS_VFS_VIRT_PROC_SYS_ASLR
                    || open_file->special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM)
                && (state->sandbox[process_slot].flags & MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U
                && (state->sandbox[process_slot].promises & MICROS_PLEDGE_ADMIN) == 0U
            ) {
                enum micros_vfs_result sb_res =
                    vfs_sandbox_trigger_pledge_violation(state, process_slot, io);

                vfs_prepare_result(request, sb_res, action);
                return MICROS_VFS_CORE_OK;
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_NET_CTL
            ) {
                return vfs_proc_net_handle_ctl_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_PERF_CTL
            ) {
                return vfs_proc_sys_handle_perf_ctl_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_SYS_ASLR
            ) {
                if ((open_file->access & MICROS_VFS_ACCESS_WRITE) == 0U) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                    return MICROS_VFS_CORE_OK;
                }
                return vfs_proc_sys_handle_aslr_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM
            ) {
                if ((open_file->access & MICROS_VFS_ACCESS_WRITE) == 0U) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                    return MICROS_VFS_CORE_OK;
                }
                return vfs_proc_sys_handle_vm_reclaim_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_RNG_DRIVER
            ) {
                if ((open_file->access & MICROS_VFS_ACCESS_WRITE) == 0U) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                    return MICROS_VFS_CORE_OK;
                }
                return vfs_proc_sys_handle_rng_driver_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_SERVICE_CTL
            ) {
                return vfs_proc_sys_handle_service_ctl_write(
                    state, process_slot, request, io, action
                );
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (
            open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && open_file->special == MICROS_VFS_VIRT_PROC_RNG_DRIVER
        ) {
            if ((open_file->access & MICROS_VFS_ACCESS_READ) == 0U) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                return MICROS_VFS_CORE_OK;
            }
            return vfs_proc_sys_handle_rng_driver_read(state, process_slot, request, io, action);
        }
        if (
            open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && open_file->special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES
        ) {
            return vfs_proc_sys_handle_perf_samples_read(
                state, process_slot, open_file, request, io, action
            );
        }
        if (
            open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && (open_file->special == MICROS_VFS_VIRT_PROC_PERF_CTL
                || open_file->special == MICROS_VFS_VIRT_PROC_NET_CTL
                || open_file->special == MICROS_VFS_VIRT_PROC_SERVICE_CTL
                || ((open_file->special == MICROS_VFS_VIRT_PROC_SYS_ASLR
                     || open_file->special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM)
                    && (open_file->access & MICROS_VFS_ACCESS_READ) == 0U))
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        if (open_file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
            const struct micros_vfs_process_record *target =
                vfs_virt_lookup_live_proc_by_endpoint(state, open_file->proc_endpoint, NULL);

            if (target != NULL && !virt_maps_caller_authorized(state, process_slot, target)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                return MICROS_VFS_CORE_OK;
            }
        }
        return handle_virtual_file_read(state, process_slot, open_file, request, io, action);
    }
    uint32_t perm = request->type == MICROS_VFS_MESSAGE_READ
        ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ;

    if (vfs_validate_application_range(request, io, perm, &result) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->type == MICROS_VFS_MESSAGE_WRITE) {
        return vfs_dev_handle_chardev_write(state, open_file, request, io, action);
    }
    return vfs_dev_handle_chardev_read(state, process_slot, open_file, request, io, action);
}
