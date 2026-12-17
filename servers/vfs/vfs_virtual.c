#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

#include "lib/vfs/vfs_protocol.h"

enum {
    VFS_VIRTUAL_TEXT_CAP = 12288,
    VFS_PERF_PENDING_CAP = 4096,
    VFS_VIRTUAL_CHUNK_CAP = 256,
};

static char vfs_virtual_text_buf[VFS_VIRTUAL_TEXT_CAP];
static char vfs_perf_pending_buf[VFS_PERF_PENDING_CAP];
static struct micros_vfs_open_file *vfs_perf_pending_owner;
static size_t vfs_perf_pending_pos;
static size_t vfs_perf_pending_len;
static uint32_t vfs_perf_pending_batches;
static bool vfs_perf_pending_final;

static bool vfs_perf_owner_is_active(const struct micros_vfs_state *state)
{
    uintptr_t owner_addr = (uintptr_t)vfs_perf_pending_owner;
    uintptr_t lo = (uintptr_t)&state->open_files[0];
    uintptr_t hi = (uintptr_t)&state->open_files[MICROS_VFS_OPEN_FILE_CAPACITY];

    return vfs_perf_pending_owner != NULL
        && owner_addr >= lo
        && owner_addr < hi
        && ((owner_addr - lo) % sizeof(state->open_files[0])) == 0U
        && vfs_perf_pending_owner->state == MICROS_VFS_OPEN_FILE_ACTIVE
        && vfs_perf_pending_owner->kind == MICROS_VFS_OBJECT_VIRTUAL
        && vfs_perf_pending_owner->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
        && vfs_perf_pending_owner->special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES;
}

void vfs_virtual_release(
    struct micros_vfs_state *state,
    const struct micros_vfs_open_file *slot_ptr,
    const struct micros_vfs_open_file *closing
)
{
    if (slot_ptr != NULL && vfs_perf_pending_owner == slot_ptr) {
        vfs_perf_pending_owner = NULL;
        vfs_perf_pending_pos = 0U;
        vfs_perf_pending_len = 0U;
        vfs_perf_pending_batches = 0U;
        vfs_perf_pending_final = false;
    }
    if (closing != NULL && vfs_blk_open_file_is_blkdev(closing)) {
        vfs_blk_on_close(state, closing->virt_subkind, closing->special);
    }
}
static union {
    struct micros_net_info_snapshot info;
    struct micros_net_route_snapshot routes;
    struct micros_net_route6_snapshot routes6;
    struct micros_net_fw_snapshot fw;
    struct micros_net_conntrack_snapshot ct;
    struct micros_net_wg_snapshot wg;
    struct micros_net_netns_snapshot netns;
    struct micros_net_nat_snapshot nat;
    struct micros_net_bridge_snapshot bridge;
    struct micros_net_config_req cfg;
    struct micros_perf_snapshot perf;
    struct micros_perf_sample_batch perf_batch;
    struct micros_perf_control_req perf_ctl;
    struct micros_vm_stats_snapshot vm_stats;
    struct micros_vm_maps_snapshot vm_maps;
    struct micros_lockstat_snapshot lockstat;
    struct micros_platform_snapshot platform;
} vfs_net_snap_scratch;
#define vfs_net_info_scratch (vfs_net_snap_scratch.info)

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

static size_t append_str(char *dst, size_t cap, size_t pos, const char *s)
{
    while (*s != '\0' && pos < cap) {
        dst[pos++] = *s++;
    }
    return pos;
}

static size_t append_u64(char *dst, size_t cap, size_t pos, uint64_t val)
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

static size_t append_octal(char *dst, size_t cap, size_t pos, uint32_t val)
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

static size_t append_hex32(char *dst, size_t cap, size_t pos, uint32_t val)
{
    static const char hex[] = "0123456789abcdef";

    pos = append_str(dst, cap, pos, "0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        if (pos < cap) {
            dst[pos++] = hex[(val >> shift) & 0xfU];
        }
    }
    return pos;
}

static size_t append_hex64(char *dst, size_t cap, size_t pos, uint64_t val)
{
    static const char hex[] = "0123456789abcdef";

    pos = append_str(dst, cap, pos, "0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        if (pos < cap) {
            dst[pos++] = hex[(val >> shift) & 0xfU];
        }
    }
    return pos;
}

static size_t append_hex_addr(char *dst, size_t cap, size_t pos, uint64_t val)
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

static const struct micros_vfs_process_record *lookup_live_proc_by_endpoint(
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

static uint64_t visible_pid_for_caller(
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

static bool find_process_by_pid(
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
        if (visible_pid_for_caller(state, caller_slot, i) == pid) {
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
                    && find_process_by_pid(state, process_slot, pid, &target_ep)) {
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
            if (lookup_live_proc_by_endpoint(state, target_ep, NULL) == NULL) {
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
        if (lookup_live_proc_by_endpoint(state, target_ep, NULL) == NULL) {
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
        pos = append_str(out, cap - 1U, 0U, lit);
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
        pos = append_str(out, cap - 1U, 0U, lit);
        if (pos == 0U || lit[pos] != '\0') {
            return false;
        }
        out[pos] = '\0';
        *len_out = pos;
        return true;
    }
    if (vp.virt_subkind == MICROS_VFS_VIRT_SUB_LOOP) {
        pos = append_str(out, cap - 1U, 0U, "/dev/loop");
        pos = append_u64(out, cap - 1U, pos, vp.special);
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
        pos = append_str(out, cap - 1U, 0U, "/dev/mapper/");
        size_t before = pos;
        const char *nm = state->crypts[vp.special].name;

        pos = append_str(out, cap - 1U, pos, nm);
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
        pos = append_str(out, cap - 1U, 0U, "/dev/vd");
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
        pos = append_str(out, cap - 1U, 0U, "/dev/");
        pos = append_str(out, cap - 1U, pos, pname);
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
            pos = append_str(out, cap - 1U, 0U, "/proc/self");
        } else {
            size_t target_slot = 0U;
            const struct micros_vfs_process_record *target =
                lookup_live_proc_by_endpoint(state, vp.proc_endpoint, &target_slot);

            if (target == NULL || target->semantic_pid == 0U) {
                return false;
            }
            uint64_t vis_pid = visible_pid_for_caller(state, process_slot, target_slot);

            if (vis_pid == 0U) {
                return false;
            }
            pos = append_str(out, cap - 1U, 0U, "/proc/");
            pos = append_u64(out, cap - 1U, pos, vis_pid);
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
        pos = append_str(out, cap - 1U, pos, sub);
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
    default: return false;
    }
    if (is_proc_out != NULL && vp.special >= MICROS_VFS_VIRT_PROC_DIR) {
        *is_proc_out = true;
    }
    pos = append_str(out, cap - 1U, 0U, lit);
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
                        && file->special <= MICROS_VFS_VIRT_PROC_PLATFORM));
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
                || file->special == MICROS_VFS_VIRT_PROC_PERF_CTL);
        bool is_rw_sysctl = (file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && (file->special == MICROS_VFS_VIRT_PROC_SYS_ASLR
                || file->special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM))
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

static uint64_t query_monotonic_ticks(const struct micros_vfs_io *io)
{
    struct micros_vfs_tty_request req = {
        .operation = MICROS_VFS_TTY_CLOCK,
        .request_id = UINT64_MAX,
    };
    struct micros_vfs_tty_response resp = {0};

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
    if (special == MICROS_VFS_VIRT_PROC_NET_CTL || special == MICROS_VFS_VIRT_PROC_PERF_CTL) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0200);
    }
    if (special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0400);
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

static size_t append_hex_byte(char *dst, size_t cap, size_t pos, uint8_t b)
{
    static const char hex[16] = "0123456789abcdef";

    if (pos < cap) dst[pos++] = hex[(b >> 4) & 0xfU];
    if (pos < cap) dst[pos++] = hex[b & 0xfU];
    return pos;
}

static size_t append_mac(char *dst, size_t cap, size_t pos, const uint8_t mac[6])
{
    for (size_t i = 0U; i < 6U; ++i) {
        if (i > 0U) {
            pos = append_str(dst, cap, pos, ":");
        }
        pos = append_hex_byte(dst, cap, pos, mac[i]);
    }
    return pos;
}

static size_t append_ipv4_bytes(char *dst, size_t cap, size_t pos, const uint8_t ip[4])
{
    for (size_t i = 0U; i < 4U; ++i) {
        if (i > 0U) {
            pos = append_str(dst, cap, pos, ".");
        }
        pos = append_u64(dst, cap, pos, ip[i]);
    }
    return pos;
}

static size_t append_ipv4_be(char *dst, size_t cap, size_t pos, uint32_t ip_be)
{
    uint8_t b[4] = {
        (uint8_t)(ip_be & 0xffU),
        (uint8_t)((ip_be >> 8) & 0xffU),
        (uint8_t)((ip_be >> 16) & 0xffU),
        (uint8_t)((ip_be >> 24) & 0xffU),
    };

    return append_ipv4_bytes(dst, cap, pos, b);
}

static bool ipv6_is_all_zero(const uint8_t ip[16])
{
    for (size_t i = 0U; i < 16U; ++i) {
        if (ip[i] != 0U) {
            return false;
        }
    }
    return true;
}

static size_t append_hex_u16_min(char *dst, size_t cap, size_t pos, uint16_t v)
{
    static const char hex[16] = "0123456789abcdef";
    char tmp[4];
    size_t n = 0U;

    if (v == 0U) {
        return append_str(dst, cap, pos, "0");
    }
    while (v != 0U && n < 4U) {
        tmp[n++] = hex[v & 0xfU];
        v >>= 4;
    }
    while (n > 0U && pos < cap) {
        dst[pos++] = tmp[--n];
    }
    return pos;
}

static size_t append_ipv6(char *dst, size_t cap, size_t pos, const uint8_t ip[16])
{
    uint16_t words[8];
    size_t best_start = 8U;
    size_t best_len = 0U;
    size_t cur_start = 8U;
    size_t cur_len = 0U;

    for (size_t i = 0U; i < 8U; ++i) {
        words[i] = (uint16_t)(((uint16_t)ip[i * 2U] << 8) | ip[i * 2U + 1U]);
        if (words[i] == 0U) {
            if (cur_len == 0U) {
                cur_start = i;
            }
            ++cur_len;
            if (cur_len > best_len) {
                best_start = cur_start;
                best_len = cur_len;
            }
        } else {
            cur_len = 0U;
        }
    }
    if (best_len < 2U) {
        best_start = 8U;
        best_len = 0U;
    }
    for (size_t i = 0U; i < 8U;) {
        if (i == best_start) {
            pos = append_str(dst, cap, pos, "::");
            i += best_len;
            continue;
        }
        if (i > 0U && i != best_start + best_len) {
            pos = append_str(dst, cap, pos, ":");
        }
        pos = append_hex_u16_min(dst, cap, pos, words[i]);
        ++i;
    }
    return pos;
}

static const char *tcp_state_label(uint8_t st)
{
    switch (st) {
    case MICROS_TCP_CLOSED: return "CLOSE";
    case MICROS_TCP_LISTEN: return "LISTEN";
    case MICROS_TCP_SYN_SENT: return "SYN_SENT";
    case MICROS_TCP_SYN_RCVD: return "SYN_RECV";
    case MICROS_TCP_ESTABLISHED: return "ESTABLISHED";
    case MICROS_TCP_FIN_WAIT_1: return "FIN_WAIT1";
    case MICROS_TCP_FIN_WAIT_2: return "FIN_WAIT2";
    case MICROS_TCP_CLOSE_WAIT: return "CLOSE_WAIT";
    case MICROS_TCP_CLOSING: return "CLOSING";
    case MICROS_TCP_LAST_ACK: return "LAST_ACK";
    case MICROS_TCP_TIME_WAIT: return "TIME_WAIT";
    default: return "UNKNOWN";
    }
}

static size_t append_sock_endpoint(
    char *dst,
    size_t cap,
    size_t pos,
    uint8_t domain,
    const uint8_t ip[16],
    uint16_t port
)
{
    if (domain == MICROS_VFS_AF_INET6) {
        pos = append_str(dst, cap, pos, "[");
        pos = append_ipv6(dst, cap, pos, ip);
        pos = append_str(dst, cap, pos, "]:");
    } else {
        pos = append_ipv4_bytes(dst, cap, pos, ip);
        pos = append_str(dst, cap, pos, ":");
    }
    return append_u64(dst, cap, pos, port);
}

static const char *fw_action_str(uint8_t a)
{
    switch (a) {
    case MICROS_NET_FW_ACT_ALLOW: return "allow";
    case MICROS_NET_FW_ACT_DROP: return "drop";
    case MICROS_NET_FW_ACT_REJECT: return "reject";
    default: return "unknown";
    }
}

static const char *fw_proto_str(uint8_t p)
{
    switch (p) {
    case 0U: return "any";
    case MICROS_VFS_IPPROTO_ICMP: return "icmp";
    case MICROS_VFS_IPPROTO_TCP: return "tcp";
    case MICROS_VFS_IPPROTO_UDP: return "udp";
    case MICROS_VFS_IPPROTO_ICMPV6: return "icmpv6";
    default: return "other";
    }
}

static char vfs_veth_route_names[MICROS_NET_VETH_EP_CAPACITY][16];
static char vfs_bridge_route_names[MICROS_NET_BRIDGE_CAPACITY][16];

static void vfs_load_ns_iface_names(uint8_t caller_ns, const struct micros_vfs_io *io)
{
    vfs_zero_bytes(vfs_veth_route_names, sizeof(vfs_veth_route_names));
    vfs_zero_bytes(vfs_bridge_route_names, sizeof(vfs_bridge_route_names));
    if (io == NULL) {
        return;
    }
    if (io->query_net_netns != NULL) {
        vfs_zero_bytes(&vfs_net_snap_scratch.netns, sizeof(vfs_net_snap_scratch.netns));
        if (io->query_net_netns(io->context, caller_ns, &vfs_net_snap_scratch.netns)) {
            uint32_t vc = vfs_net_snap_scratch.netns.veth_count <= MICROS_NET_VETH_EP_CAPACITY
                ? vfs_net_snap_scratch.netns.veth_count : MICROS_NET_VETH_EP_CAPACITY;

            for (uint32_t vi = 0U; vi < vc; ++vi) {
                const struct micros_net_veth_info *ve = &vfs_net_snap_scratch.netns.veths[vi];

                if (ve->slot < MICROS_NET_VETH_EP_CAPACITY && ve->net_ns == caller_ns) {
                    vfs_copy_bytes(vfs_veth_route_names[ve->slot], ve->name, 15U);
                    vfs_veth_route_names[ve->slot][15] = '\0';
                }
            }
        }
    }
    if (io->query_net_bridge != NULL) {
        vfs_zero_bytes(&vfs_net_snap_scratch.bridge, sizeof(vfs_net_snap_scratch.bridge));
        if (io->query_net_bridge(io->context, caller_ns, &vfs_net_snap_scratch.bridge)) {
            uint32_t bc = vfs_net_snap_scratch.bridge.bridge_count <= MICROS_NET_BRIDGE_CAPACITY
                ? vfs_net_snap_scratch.bridge.bridge_count : MICROS_NET_BRIDGE_CAPACITY;

            for (uint32_t bi = 0U; bi < bc; ++bi) {
                const struct micros_net_bridge_info *be = &vfs_net_snap_scratch.bridge.bridges[bi];

                if (be->slot < MICROS_NET_BRIDGE_CAPACITY && be->net_ns == caller_ns) {
                    vfs_copy_bytes(vfs_bridge_route_names[be->slot], be->name, 15U);
                    vfs_bridge_route_names[be->slot][15] = '\0';
                }
            }
        }
    }
}

static const char *fw_iface_str(uint8_t iface)
{
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        const char *vn = vfs_veth_route_names[MICROS_NET_IFACE_VETH_SLOT(iface)];

        return vn[0] != '\0' ? vn : "veth";
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        const char *bn = vfs_bridge_route_names[MICROS_NET_IFACE_BRIDGE_SLOT(iface)];

        return bn[0] != '\0' ? bn : "br";
    }
    switch (iface) {
    case MICROS_NET_IFACE_ETH0: return "eth0";
    case MICROS_NET_IFACE_LO: return "lo";
    case MICROS_NET_IFACE_WG0: return "wg0";
    default: return "any";
    }
}

static size_t append_b64_32(char *dst, size_t cap, size_t pos, const uint8_t in[32])
{
    static const char k_b64[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    for (size_t i = 0U; i < 30U; i += 3U) {
        uint32_t v = ((uint32_t)in[i] << 16)
            | ((uint32_t)in[i + 1U] << 8)
            | (uint32_t)in[i + 2U];

        if (pos < cap) dst[pos++] = k_b64[(v >> 18) & 63U];
        if (pos < cap) dst[pos++] = k_b64[(v >> 12) & 63U];
        if (pos < cap) dst[pos++] = k_b64[(v >> 6) & 63U];
        if (pos < cap) dst[pos++] = k_b64[v & 63U];
    }
    uint32_t v = ((uint32_t)in[30] << 16) | ((uint32_t)in[31] << 8);

    if (pos < cap) dst[pos++] = k_b64[(v >> 18) & 63U];
    if (pos < cap) dst[pos++] = k_b64[(v >> 12) & 63U];
    if (pos < cap) dst[pos++] = k_b64[(v >> 6) & 63U];
    if (pos < cap) dst[pos++] = '=';
    return pos;
}

static size_t format_proc_net_wg(
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    bool ok = false;

    vfs_zero_bytes(&vfs_net_snap_scratch.wg, sizeof(vfs_net_snap_scratch.wg));
    if (io != NULL && io->query_net_wg != NULL) {
        ok = io->query_net_wg(io->context, &vfs_net_snap_scratch.wg);
    }
    const struct micros_net_wg_snapshot *wg = &vfs_net_snap_scratch.wg;

    pos = append_str(buf, cap, pos, "wg0 ");
    pos = append_str(
        buf, cap, pos,
        (ok && (wg->flags & MICROS_NET_WG_SNAP_LINK_UP) != 0U) ? "UP" : "DOWN"
    );
    pos = append_str(buf, cap, pos, " port=");
    pos = append_u64(buf, cap, pos, ok ? wg->listen_port : 0U);
    pos = append_str(buf, cap, pos, " mtu=");
    pos = append_u64(buf, cap, pos, (ok && wg->mtu != 0U) ? wg->mtu : MICROS_NET_WG_MTU_DEFAULT);
    pos = append_str(buf, cap, pos, " pub=");
    if (ok && (wg->flags & MICROS_NET_WG_SNAP_HAS_PRIVKEY) != 0U) {
        pos = append_b64_32(buf, cap, pos, wg->public_key);
    } else {
        pos = append_str(buf, cap, pos, "none");
    }
    pos = append_str(buf, cap, pos, " ipv4=");
    pos = append_ipv4_be(buf, cap, pos, ok ? wg->ipv4_be : 0U);
    pos = append_str(buf, cap, pos, " mask=");
    pos = append_ipv4_be(buf, cap, pos, ok ? wg->netmask_be : 0U);
    pos = append_str(buf, cap, pos, " ipv6=");
    if (ok && !ipv6_is_all_zero(wg->ipv6)) {
        pos = append_ipv6(buf, cap, pos, wg->ipv6);
        pos = append_str(buf, cap, pos, "/");
        pos = append_u64(buf, cap, pos, wg->ipv6_prefix_len != 0U ? wg->ipv6_prefix_len : 64U);
    } else {
        pos = append_str(buf, cap, pos, "-");
    }
    pos = append_str(buf, cap, pos, " peers=");
    pos = append_u64(buf, cap, pos, ok ? wg->peer_count : 0U);
    pos = append_str(buf, cap, pos, " rx_pkts=");
    pos = append_u64(buf, cap, pos, ok ? wg->rx_packets : 0U);
    pos = append_str(buf, cap, pos, " rx_bytes=");
    pos = append_u64(buf, cap, pos, ok ? wg->rx_bytes : 0U);
    pos = append_str(buf, cap, pos, " tx_pkts=");
    pos = append_u64(buf, cap, pos, ok ? wg->tx_packets : 0U);
    pos = append_str(buf, cap, pos, " tx_bytes=");
    pos = append_u64(buf, cap, pos, ok ? wg->tx_bytes : 0U);
    pos = append_str(buf, cap, pos, " rx_drops=");
    pos = append_u64(buf, cap, pos, ok ? wg->rx_drops : 0U);
    pos = append_str(buf, cap, pos, " handshakes=");
    pos = append_u64(buf, cap, pos, ok ? wg->handshakes_ok : 0U);
    pos = append_str(buf, cap, pos, " replay_drops=");
    pos = append_u64(buf, cap, pos, ok ? wg->replay_drops : 0U);
    pos = append_str(buf, cap, pos, " ckr_drops=");
    pos = append_u64(buf, cap, pos, ok ? wg->ckr_drops : 0U);
    pos = append_str(buf, cap, pos, "\n");
    if (!ok) {
        return pos;
    }

    uint8_t n = wg->peer_count <= MICROS_NET_WG_PEER_CAPACITY
        ? wg->peer_count : MICROS_NET_WG_PEER_CAPACITY;

    for (uint8_t i = 0U; i < n; ++i) {
        const struct micros_net_wg_peer_info *p = &wg->peers[i];
        size_t row_start = pos;

        pos = append_str(buf, cap, pos, "peer ");
        pos = append_b64_32(buf, cap, pos, p->public_key);
        pos = append_str(buf, cap, pos, " endpoint=");
        if (p->endpoint_family == 4U && p->endpoint_port != 0U) {
            uint32_t ep4 = (uint32_t)p->endpoint_ip[0]
                | ((uint32_t)p->endpoint_ip[1] << 8)
                | ((uint32_t)p->endpoint_ip[2] << 16)
                | ((uint32_t)p->endpoint_ip[3] << 24);

            pos = append_ipv4_be(buf, cap, pos, ep4);
            pos = append_str(buf, cap, pos, ":");
            pos = append_u64(buf, cap, pos, p->endpoint_port);
        } else if (p->endpoint_family == 6U && p->endpoint_port != 0U) {
            pos = append_str(buf, cap, pos, "[");
            pos = append_ipv6(buf, cap, pos, p->endpoint_ip);
            pos = append_str(buf, cap, pos, "]:");
            pos = append_u64(buf, cap, pos, p->endpoint_port);
        } else {
            pos = append_str(buf, cap, pos, "none");
        }
        pos = append_str(buf, cap, pos, " psk=");
        pos = append_str(buf, cap, pos, p->has_psk != 0U ? "yes" : "no");
        pos = append_str(buf, cap, pos, " session=");
        pos = append_str(buf, cap, pos, p->has_session != 0U ? "up" : "none");
        pos = append_str(buf, cap, pos, " keepalive=");
        pos = append_u64(buf, cap, pos, p->keepalive_sec);
        pos = append_str(buf, cap, pos, " handshake_ms=");
        pos = append_u64(buf, cap, pos, p->latest_handshake_ms);
        pos = append_str(buf, cap, pos, " rx_bytes=");
        pos = append_u64(buf, cap, pos, p->rx_bytes);
        pos = append_str(buf, cap, pos, " tx_bytes=");
        pos = append_u64(buf, cap, pos, p->tx_bytes);
        pos = append_str(buf, cap, pos, " rx_pkts=");
        pos = append_u64(buf, cap, pos, p->rx_packets);
        pos = append_str(buf, cap, pos, " tx_pkts=");
        pos = append_u64(buf, cap, pos, p->tx_packets);
        pos = append_str(buf, cap, pos, " allowed=");
        uint8_t ac = p->allowed_count <= MICROS_NET_WG_ALLOWED_IPS_MAX
            ? p->allowed_count : MICROS_NET_WG_ALLOWED_IPS_MAX;

        if (ac == 0U) {
            pos = append_str(buf, cap, pos, "none");
        } else {
            for (uint8_t j = 0U; j < ac; ++j) {
                if (j > 0U) {
                    pos = append_str(buf, cap, pos, ",");
                }
                if (p->allowed[j].family == 6U) {
                    pos = append_ipv6(buf, cap, pos, p->allowed[j].ip);
                } else {
                    uint32_t a4 = (uint32_t)p->allowed[j].ip[0]
                        | ((uint32_t)p->allowed[j].ip[1] << 8)
                        | ((uint32_t)p->allowed[j].ip[2] << 16)
                        | ((uint32_t)p->allowed[j].ip[3] << 24);

                    pos = append_ipv4_be(buf, cap, pos, a4);
                }
                pos = append_str(buf, cap, pos, "/");
                pos = append_u64(buf, cap, pos, p->allowed[j].prefix_len);
            }
        }
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static size_t append_hex_u16_fixed4(char *dst, size_t cap, size_t pos, uint16_t val)
{
    static const char hex[] = "0123456789abcdef";

    for (int shift = 12; shift >= 0; shift -= 4) {
        if (pos < cap) {
            dst[pos++] = hex[(val >> shift) & 0xfU];
        }
    }
    return pos;
}

static size_t format_proc_net_fw_and_ct(
    uint16_t special,
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    vfs_load_ns_iface_names(caller_ns, io);
    if (special == MICROS_VFS_VIRT_PROC_NET_FW) {
        bool ok = false;

        vfs_zero_bytes(&vfs_net_snap_scratch.fw, sizeof(vfs_net_snap_scratch.fw));
        if (io != NULL) {
            if (io->query_net_fw_ns != NULL) {
                ok = io->query_net_fw_ns(io->context, caller_ns, &vfs_net_snap_scratch.fw);
            } else if (caller_ns == 0U && io->query_net_fw != NULL) {
                ok = io->query_net_fw(io->context, &vfs_net_snap_scratch.fw);
            }
        }
        const struct micros_net_fw_snapshot *fw = &vfs_net_snap_scratch.fw;

        pos = append_str(buf, cap, pos, "fw enabled=");
        pos = append_u64(buf, cap, pos, ok ? fw->enabled : 0U);
        pos = append_str(buf, cap, pos, " in_policy=");
        pos = append_str(buf, cap, pos, ok ? fw_action_str(fw->in_policy) : "allow");
        pos = append_str(buf, cap, pos, " out_policy=");
        pos = append_str(buf, cap, pos, ok ? fw_action_str(fw->out_policy) : "allow");
        pos = append_str(buf, cap, pos, " skip_lo=");
        pos = append_u64(buf, cap, pos, ok ? fw->skip_lo : 1U);
        pos = append_str(buf, cap, pos, " rules=");
        pos = append_u64(buf, cap, pos, ok ? fw->rule_count : 0U);
        pos = append_str(buf, cap, pos, " conntrack=");
        pos = append_u64(buf, cap, pos, ok ? fw->conntrack_count : 0U);
        pos = append_str(buf, cap, pos, " in_def_pkts=");
        pos = append_u64(buf, cap, pos, ok ? fw->default_in_packets : 0U);
        pos = append_str(buf, cap, pos, " in_def_bytes=");
        pos = append_u64(buf, cap, pos, ok ? fw->default_in_bytes : 0U);
        pos = append_str(buf, cap, pos, " out_def_pkts=");
        pos = append_u64(buf, cap, pos, ok ? fw->default_out_packets : 0U);
        pos = append_str(buf, cap, pos, " out_def_bytes=");
        pos = append_u64(buf, cap, pos, ok ? fw->default_out_bytes : 0U);
        pos = append_str(buf, cap, pos, " reject_sent=");
        pos = append_u64(buf, cap, pos, ok ? fw->reject_sent : 0U);
        pos = append_str(buf, cap, pos, "\nid dir action af proto iface src dst sport dport flags pkts bytes\n");
        if (!ok) {
            return pos;
        }
        uint16_t cnt = fw->rule_count <= MICROS_NET_FW_RULE_CAPACITY
            ? fw->rule_count : MICROS_NET_FW_RULE_CAPACITY;

        for (uint16_t i = 0U; i < cnt; ++i) {
            const struct micros_net_fw_rule_info *r = &fw->rules[i];
            size_t row_start = pos;

            pos = append_u64(buf, cap, pos, r->id);
            pos = append_str(buf, cap, pos, r->dir == MICROS_NET_FW_DIR_IN ? " in " : " out ");
            pos = append_str(buf, cap, pos, fw_action_str(r->action));
            pos = append_str(buf, cap, pos, " ");
            pos = append_str(
                buf, cap, pos,
                r->family == MICROS_NET_FW_AF_IPV4 ? "ipv4"
                    : (r->family == MICROS_NET_FW_AF_IPV6 ? "ipv6" : "any")
            );
            pos = append_str(buf, cap, pos, " ");
            pos = append_str(buf, cap, pos, fw_proto_str(r->proto));
            pos = append_str(buf, cap, pos, " ");
            pos = append_str(buf, cap, pos, fw_iface_str(r->iface));
            pos = append_str(buf, cap, pos, " ");
            if (r->src_prefix == 0U) {
                pos = append_str(buf, cap, pos, "any");
            } else if (r->family == MICROS_NET_FW_AF_IPV6) {
                pos = append_ipv6(buf, cap, pos, r->src_ip);
                pos = append_str(buf, cap, pos, "/");
                pos = append_u64(buf, cap, pos, r->src_prefix);
            } else {
                uint32_t v4 = (uint32_t)r->src_ip[0]
                    | ((uint32_t)r->src_ip[1] << 8)
                    | ((uint32_t)r->src_ip[2] << 16)
                    | ((uint32_t)r->src_ip[3] << 24);
                pos = append_ipv4_be(buf, cap, pos, v4);
                pos = append_str(buf, cap, pos, "/");
                pos = append_u64(buf, cap, pos, r->src_prefix);
            }
            pos = append_str(buf, cap, pos, " ");
            if (r->dst_prefix == 0U) {
                pos = append_str(buf, cap, pos, "any");
            } else if (r->family == MICROS_NET_FW_AF_IPV6) {
                pos = append_ipv6(buf, cap, pos, r->dst_ip);
                pos = append_str(buf, cap, pos, "/");
                pos = append_u64(buf, cap, pos, r->dst_prefix);
            } else {
                uint32_t v4 = (uint32_t)r->dst_ip[0]
                    | ((uint32_t)r->dst_ip[1] << 8)
                    | ((uint32_t)r->dst_ip[2] << 16)
                    | ((uint32_t)r->dst_ip[3] << 24);
                pos = append_ipv4_be(buf, cap, pos, v4);
                pos = append_str(buf, cap, pos, "/");
                pos = append_u64(buf, cap, pos, r->dst_prefix);
            }
            pos = append_str(buf, cap, pos, " ");
            if (r->sport_min == 0U && r->sport_max == 0U) {
                pos = append_str(buf, cap, pos, "any");
            } else {
                pos = append_u64(buf, cap, pos, r->sport_min);
                pos = append_str(buf, cap, pos, ":");
                pos = append_u64(buf, cap, pos, r->sport_max);
            }
            pos = append_str(buf, cap, pos, " ");
            if (r->dport_min == 0U && r->dport_max == 0U) {
                pos = append_str(buf, cap, pos, "any");
            } else {
                pos = append_u64(buf, cap, pos, r->dport_min);
                pos = append_str(buf, cap, pos, ":");
                pos = append_u64(buf, cap, pos, r->dport_max);
            }
            pos = append_str(buf, cap, pos, " ");
            if (r->flags == 0U) {
                pos = append_str(buf, cap, pos, "none");
            } else {
                bool first = true;
                if ((r->flags & MICROS_NET_FW_RULE_TCP_SYN) != 0U) {
                    pos = append_str(buf, cap, pos, "syn");
                    first = false;
                }
                if ((r->flags & MICROS_NET_FW_RULE_NOSTATE) != 0U) {
                    if (!first) {
                        pos = append_str(buf, cap, pos, ",");
                    }
                    pos = append_str(buf, cap, pos, "nostate");
                }
            }
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, r->packets);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, r->bytes);
            if (pos >= cap) {
                pos = row_start;
                break;
            }
            buf[pos++] = '\n';
        }
        return pos;
    }

    /* MICROS_VFS_VIRT_PROC_NET_CONNTRACK */
    bool ok = false;

    vfs_zero_bytes(&vfs_net_snap_scratch.ct, sizeof(vfs_net_snap_scratch.ct));
    if (io != NULL) {
        if (io->query_net_conntrack_ns != NULL) {
            ok = io->query_net_conntrack_ns(io->context, caller_ns, &vfs_net_snap_scratch.ct);
        } else if (caller_ns == 0U && io->query_net_conntrack != NULL) {
            ok = io->query_net_conntrack(io->context, &vfs_net_snap_scratch.ct);
        }
    }
    pos = append_str(buf, cap, pos, "id af proto state iface orig reply ttl_ms pkts bytes\n");
    if (!ok) {
        return pos;
    }
    const struct micros_net_conntrack_snapshot *cts = &vfs_net_snap_scratch.ct;
    uint32_t cnt = cts->count <= MICROS_NET_CONNTRACK_CAPACITY
        ? cts->count : MICROS_NET_CONNTRACK_CAPACITY;

    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct micros_net_conntrack_info *e = &cts->entries[i];
        size_t row_start = pos;
        const char *st = e->ct_state == MICROS_NET_CT_ESTABLISHED ? "ESTABLISHED"
            : (e->ct_state == MICROS_NET_CT_CLOSING ? "CLOSING" : "NEW");

        pos = append_u64(buf, cap, pos, e->id);
        pos = append_str(buf, cap, pos, e->family == MICROS_NET_FW_AF_IPV6 ? " ipv6 " : " ipv4 ");
        pos = append_str(buf, cap, pos, fw_proto_str(e->proto));
        pos = append_str(buf, cap, pos, " ");
        pos = append_str(buf, cap, pos, st);
        pos = append_str(buf, cap, pos, " ");
        pos = append_str(buf, cap, pos, fw_iface_str(e->iface));
        pos = append_str(buf, cap, pos, " ");
        if (e->family == MICROS_NET_FW_AF_IPV6) {
            pos = append_str(buf, cap, pos, "[");
            pos = append_ipv6(buf, cap, pos, e->orig_ip);
            pos = append_str(buf, cap, pos, "]:");
            pos = append_u64(buf, cap, pos, e->orig_port);
            pos = append_str(buf, cap, pos, " [");
            pos = append_ipv6(buf, cap, pos, e->reply_ip);
            pos = append_str(buf, cap, pos, "]:");
            pos = append_u64(buf, cap, pos, e->reply_port);
        } else {
            uint32_t o4 = (uint32_t)e->orig_ip[0] | ((uint32_t)e->orig_ip[1] << 8)
                | ((uint32_t)e->orig_ip[2] << 16) | ((uint32_t)e->orig_ip[3] << 24);
            uint32_t r4 = (uint32_t)e->reply_ip[0] | ((uint32_t)e->reply_ip[1] << 8)
                | ((uint32_t)e->reply_ip[2] << 16) | ((uint32_t)e->reply_ip[3] << 24);
            pos = append_ipv4_be(buf, cap, pos, o4);
            pos = append_str(buf, cap, pos, ":");
            pos = append_u64(buf, cap, pos, e->orig_port);
            pos = append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, r4);
            pos = append_str(buf, cap, pos, ":");
            pos = append_u64(buf, cap, pos, e->reply_port);
        }
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, e->ttl_ms);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, e->packets);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, e->bytes);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static const char *perf_syscall_name(size_t op)
{
    static const char *const names[27] = {
        "other",
        "send",
        "receive",
        "call",
        "reply",
        "reply_receive",
        "notify",
        "grant_create",
        "grant_revoke",
        "grant_copy_from",
        "grant_copy_to",
        "bootstrap_control",
        "vm_handoff",
        "pm_control",
        "tty_control",
        "grant_validate",
        "sched_control",
        "blk_control",
        "vm_file",
        "vm_dynamic",
        "irq_control",
        "sendnb",
        "senda",
        "ipc_filter",
        "grant_ext",
        "thread_control",
        "net_control",
    };

    return op < 27U ? names[op] : "other";
}

static size_t format_proc_stat(
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    bool ok = false;
    size_t pos = 0U;

    vfs_zero_bytes(&vfs_net_snap_scratch.perf, sizeof(vfs_net_snap_scratch.perf));
    if (io != NULL && io->query_perf_snapshot != NULL) {
        ok = io->query_perf_snapshot(io->context, &vfs_net_snap_scratch.perf);
    }
    const struct micros_perf_snapshot *s = &vfs_net_snap_scratch.perf;
    uint64_t sum_user = 0U;
    uint64_t sum_sys = 0U;
    uint64_t sum_idle = 0U;
    uint64_t sum_timer = 0U;
    uint64_t sum_ext = 0U;
    uint64_t sum_soft = 0U;
    uint64_t sum_sys_calls = 0U;
    uint64_t sum_ctxt = 0U;
    uint64_t sum_faults = 0U;
    uint64_t sum_tlb = 0U;

    if (ok) {
        for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
            if (s->harts[i].online == 0U) {
                continue;
            }
            sum_user += s->harts[i].user_ticks;
            sum_sys += s->harts[i].kernel_ticks;
            sum_idle += s->harts[i].idle_ticks;
            sum_timer += s->harts[i].timer_irqs;
            sum_ext += s->harts[i].ext_irqs;
            sum_soft += s->harts[i].soft_irqs;
            sum_sys_calls += s->harts[i].syscalls;
            sum_ctxt += s->harts[i].context_switches;
            sum_faults += s->harts[i].page_faults;
            sum_tlb += s->harts[i].tlb_shootdowns;
        }
    }

    pos = append_str(buf, cap, pos, "cpu  ");
    pos = append_u64(buf, cap, pos, sum_user);
    pos = append_str(buf, cap, pos, " 0 ");
    pos = append_u64(buf, cap, pos, sum_sys);
    pos = append_str(buf, cap, pos, " ");
    pos = append_u64(buf, cap, pos, sum_idle);
    pos = append_str(buf, cap, pos, " 0 ");
    pos = append_u64(buf, cap, pos, sum_ext);
    pos = append_str(buf, cap, pos, " ");
    pos = append_u64(buf, cap, pos, sum_soft);
    pos = append_str(buf, cap, pos, "\n");

    if (ok && s->hart_count > 0U) {
        size_t order[MICROS_HART_CAPACITY];
        size_t n = 0U;

        for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
            if (s->harts[i].online != 0U) {
                order[n++] = i;
            }
        }
        for (size_t a = 0U; a < n; ++a) {
            for (size_t b = a + 1U; b < n; ++b) {
                if (s->harts[order[b]].hart_id < s->harts[order[a]].hart_id) {
                    size_t tmp = order[a];

                    order[a] = order[b];
                    order[b] = tmp;
                }
            }
        }
        for (size_t k = 0U; k < n; ++k) {
            size_t i = order[k];

            pos = append_str(buf, cap, pos, "cpu");
            pos = append_u64(buf, cap, pos, s->harts[i].hart_id);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, s->harts[i].user_ticks);
            pos = append_str(buf, cap, pos, " 0 ");
            pos = append_u64(buf, cap, pos, s->harts[i].kernel_ticks);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, s->harts[i].idle_ticks);
            pos = append_str(buf, cap, pos, " 0 ");
            pos = append_u64(buf, cap, pos, s->harts[i].ext_irqs);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, s->harts[i].soft_irqs);
            pos = append_str(buf, cap, pos, "\n");
        }
    } else {
        pos = append_str(buf, cap, pos, "cpu0 0 0 0 0 0 0 0\n");
    }

    pos = append_str(buf, cap, pos, "intr ");
    pos = append_u64(buf, cap, pos, sum_timer + sum_ext + sum_soft);
    pos = append_str(buf, cap, pos, " ");
    pos = append_u64(buf, cap, pos, sum_timer);
    pos = append_str(buf, cap, pos, " ");
    pos = append_u64(buf, cap, pos, sum_ext);
    pos = append_str(buf, cap, pos, " ");
    pos = append_u64(buf, cap, pos, sum_soft);
    pos = append_str(buf, cap, pos, "\nctxt ");
    pos = append_u64(buf, cap, pos, sum_ctxt);
    pos = append_str(buf, cap, pos, "\nsyscalls ");
    pos = append_u64(buf, cap, pos, sum_sys_calls);
    pos = append_str(buf, cap, pos, "\npage_faults ");
    pos = append_u64(buf, cap, pos, sum_faults);
    pos = append_str(buf, cap, pos, "\ntlb_shootdowns ");
    pos = append_u64(buf, cap, pos, sum_tlb);
    pos = append_str(buf, cap, pos, "\nprocs_running ");
    pos = append_u64(buf, cap, pos, ok ? s->runnable_threads : 0U);
    pos = append_str(buf, cap, pos, "\nprocs_blocked ");
    pos = append_u64(buf, cap, pos, ok ? s->blocked_threads : 0U);
    pos = append_str(buf, cap, pos, "\n");
    return pos;
}

static size_t format_proc_vmstat(
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    bool ok = false;
    size_t pos = 0U;

    vfs_zero_bytes(&vfs_net_snap_scratch.vm_stats, sizeof(vfs_net_snap_scratch.vm_stats));
    if (io != NULL && io->query_vm_stats != NULL) {
        ok = io->query_vm_stats(io->context, &vfs_net_snap_scratch.vm_stats);
    }
    const struct micros_vm_stats_snapshot *v = &vfs_net_snap_scratch.vm_stats;

    pos = append_str(buf, cap, pos, "nr_total_pages ");
    pos = append_u64(buf, cap, pos, ok ? v->total_frames : 0U);
    pos = append_str(buf, cap, pos, "\nnr_free_pages ");
    pos = append_u64(buf, cap, pos, ok ? v->free_frames : 0U);
    pos = append_str(buf, cap, pos, "\nnr_wired_pages ");
    pos = append_u64(buf, cap, pos, ok ? v->wired_frames : 0U);
    pos = append_str(buf, cap, pos, "\nnr_dynamic_pages ");
    pos = append_u64(buf, cap, pos, ok ? v->dynamic_wired_frames : 0U);
    pos = append_str(buf, cap, pos, "\nnr_page_table_pages ");
    pos = append_u64(buf, cap, pos, ok ? v->dynamic_table_frames : 0U);
    pos = append_str(buf, cap, pos, "\nnr_active_regions ");
    pos = append_u64(buf, cap, pos, ok ? v->active_regions : 0U);
    pos = append_str(buf, cap, pos, "\nnr_shared_objects ");
    pos = append_u64(buf, cap, pos, ok ? v->shared_objects : 0U);
    pos = append_str(buf, cap, pos, "\nnr_shared_pages ");
    pos = append_u64(buf, cap, pos, ok ? v->shared_object_pages : 0U);
    pos = append_str(buf, cap, pos, "\npgfault ");
    pos = append_u64(buf, cap, pos, ok ? v->page_faults : 0U);
    pos = append_str(buf, cap, pos, "\npgalloc_zero ");
    pos = append_u64(buf, cap, pos, ok ? v->demand_zero_pages : 0U);
    pos = append_str(buf, cap, pos, "\npgcow_split ");
    pos = append_u64(buf, cap, pos, ok ? v->cow_splits : 0U);
    pos = append_str(buf, cap, pos, "\npgcow_promote ");
    pos = append_u64(buf, cap, pos, ok ? v->cow_promotions : 0U);
    pos = append_str(buf, cap, pos, "\npgfault_file ");
    pos = append_u64(buf, cap, pos, ok ? v->file_fault_pages : 0U);
    pos = append_str(buf, cap, pos, "\npgfault_shared ");
    pos = append_u64(buf, cap, pos, ok ? v->shared_fault_pages : 0U);
    pos = append_str(buf, cap, pos, "\npgfault_kill ");
    pos = append_u64(buf, cap, pos, ok ? v->fault_kills : 0U);
    pos = append_str(buf, cap, pos, "\nvm_mmap ");
    pos = append_u64(buf, cap, pos, ok ? v->mmap_calls : 0U);
    pos = append_str(buf, cap, pos, "\nvm_munmap ");
    pos = append_u64(buf, cap, pos, ok ? v->munmap_calls : 0U);
    pos = append_str(buf, cap, pos, "\nvm_mprotect ");
    pos = append_u64(buf, cap, pos, ok ? v->mprotect_calls : 0U);
    pos = append_str(buf, cap, pos, "\nnr_swap_total ");
    pos = append_u64(buf, cap, pos, ok ? v->swap_total_pages : 0U);
    pos = append_str(buf, cap, pos, "\nnr_swap_used ");
    pos = append_u64(buf, cap, pos, ok ? v->swap_used_pages : 0U);
    pos = append_str(buf, cap, pos, "\nnr_mlocked_pages ");
    pos = append_u64(buf, cap, pos, ok ? v->mlocked_pages : 0U);
    pos = append_str(buf, cap, pos, "\npswpin ");
    pos = append_u64(buf, cap, pos, ok ? v->swap_in_pages : 0U);
    pos = append_str(buf, cap, pos, "\npswpout ");
    pos = append_u64(buf, cap, pos, ok ? v->swap_out_pages : 0U);
    pos = append_str(buf, cap, pos, "\npgscan_clock ");
    pos = append_u64(buf, cap, pos, ok ? v->clock_scans : 0U);
    pos = append_str(buf, cap, pos, "\npgrefault_minor ");
    pos = append_u64(buf, cap, pos, ok ? v->clock_minor_faults : 0U);
    pos = append_str(buf, cap, pos, "\noom_kill ");
    pos = append_u64(buf, cap, pos, ok ? v->oom_kills : 0U);
    pos = append_str(buf, cap, pos, "\n");
    return pos;
}

static size_t format_proc_perf_stat(
    const struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    bool ok = false;
    size_t pos = 0U;

    vfs_zero_bytes(&vfs_net_snap_scratch.perf, sizeof(vfs_net_snap_scratch.perf));
    if (io != NULL && io->query_perf_snapshot != NULL) {
        ok = io->query_perf_snapshot(io->context, &vfs_net_snap_scratch.perf);
    }
    const struct micros_perf_snapshot *s = &vfs_net_snap_scratch.perf;
    uint64_t target_pid = 0U;

    if (ok && s->sampler_target_endpoint != MICROS_ENDPOINT_ANY) {
        const struct micros_vfs_process_record *tp =
            lookup_live_proc_by_endpoint(state, s->sampler_target_endpoint, NULL);

        if (tp != NULL) {
            target_pid = tp->semantic_pid;
        }
    }

    pos = append_str(buf, cap, pos, "sampler enabled=");
    pos = append_u64(buf, cap, pos, ok ? s->sampler_enabled : 0U);
    pos = append_str(buf, cap, pos, " period=");
    pos = append_u64(buf, cap, pos, ok ? s->sampler_period_ticks : 1U);
    pos = append_str(buf, cap, pos, " flags=");
    pos = append_hex32(buf, cap, pos, ok ? s->sampler_flags : 0U);
    pos = append_str(buf, cap, pos, " target_pid=");
    pos = append_u64(buf, cap, pos, target_pid);
    pos = append_str(buf, cap, pos, " target_ep=");
    pos = append_hex32(buf, cap, pos, ok ? s->sampler_target_endpoint : MICROS_ENDPOINT_ANY);
    pos = append_str(buf, cap, pos, " buffered=");
    pos = append_u64(buf, cap, pos, ok ? s->buffered_samples : 0U);
    pos = append_str(buf, cap, pos, " total_samples=");
    pos = append_u64(buf, cap, pos, ok ? s->total_samples : 0U);
    pos = append_str(buf, cap, pos, " dropped=");
    pos = append_u64(buf, cap, pos, ok ? s->dropped_samples : 0U);
    pos = append_str(buf, cap, pos, " uptime_ns=");
    pos = append_u64(buf, cap, pos, ok ? s->uptime_ns : 0U);
    pos = append_str(buf, cap, pos, "\n");

    if (ok) {
        size_t order[MICROS_HART_CAPACITY];
        size_t n = 0U;

        for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
            if (s->harts[i].online != 0U) {
                order[n++] = i;
            }
        }
        for (size_t a = 0U; a < n; ++a) {
            for (size_t b = a + 1U; b < n; ++b) {
                if (s->harts[order[b]].hart_id < s->harts[order[a]].hart_id) {
                    size_t tmp = order[a];

                    order[a] = order[b];
                    order[b] = tmp;
                }
            }
        }
        for (size_t k = 0U; k < n; ++k) {
            size_t i = order[k];

            pos = append_str(buf, cap, pos, "hart ");
            pos = append_u64(buf, cap, pos, s->harts[i].hart_id);
            pos = append_str(buf, cap, pos, " user=");
            pos = append_u64(buf, cap, pos, s->harts[i].user_ticks);
            pos = append_str(buf, cap, pos, " sys=");
            pos = append_u64(buf, cap, pos, s->harts[i].kernel_ticks);
            pos = append_str(buf, cap, pos, " idle=");
            pos = append_u64(buf, cap, pos, s->harts[i].idle_ticks);
            pos = append_str(buf, cap, pos, " timer=");
            pos = append_u64(buf, cap, pos, s->harts[i].timer_irqs);
            pos = append_str(buf, cap, pos, " ext=");
            pos = append_u64(buf, cap, pos, s->harts[i].ext_irqs);
            pos = append_str(buf, cap, pos, " soft=");
            pos = append_u64(buf, cap, pos, s->harts[i].soft_irqs);
            pos = append_str(buf, cap, pos, " syscalls=");
            pos = append_u64(buf, cap, pos, s->harts[i].syscalls);
            pos = append_str(buf, cap, pos, " ctxt=");
            pos = append_u64(buf, cap, pos, s->harts[i].context_switches);
            pos = append_str(buf, cap, pos, " faults=");
            pos = append_u64(buf, cap, pos, s->harts[i].page_faults);
            pos = append_str(buf, cap, pos, " tlb=");
            pos = append_u64(buf, cap, pos, s->harts[i].tlb_shootdowns);
            pos = append_str(buf, cap, pos, "\n");
        }
        for (size_t op = 1U; op <= 26U; ++op) {
            pos = append_str(buf, cap, pos, "syscall ");
            pos = append_u64(buf, cap, pos, op);
            pos = append_str(buf, cap, pos, " ");
            pos = append_str(buf, cap, pos, perf_syscall_name(op));
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, s->syscall_counts[op]);
            pos = append_str(buf, cap, pos, "\n");
        }
        if (s->syscall_counts[0] != 0U) {
            pos = append_str(buf, cap, pos, "syscall 0 other ");
            pos = append_u64(buf, cap, pos, s->syscall_counts[0]);
            pos = append_str(buf, cap, pos, "\n");
        }
    }
    return pos;
}

static size_t format_proc_net_netns(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    if (io == NULL || io->query_net_netns == NULL) {
        pos = append_str(buf, cap, pos, "ns id=");
        pos = append_u64(buf, cap, pos, caller_ns);
        pos = append_str(buf, cap, pos, " ifaces=1 sockets=0 routes=1 lo_rx=0 lo_tx=0\n");
        return pos;
    }
    vfs_zero_bytes(&vfs_net_snap_scratch.netns, sizeof(vfs_net_snap_scratch.netns));
    if (!io->query_net_netns(io->context, caller_ns, &vfs_net_snap_scratch.netns)) {
        return pos;
    }
    const struct micros_net_netns_snapshot *ns = &vfs_net_snap_scratch.netns;
    uint32_t ncnt = ns->ns_count <= MICROS_NET_NS_MAX ? ns->ns_count : MICROS_NET_NS_MAX;

    for (uint32_t i = 0U; i < ncnt; ++i) {
        const struct micros_net_ns_info *ni = &ns->namespaces[i];
        size_t row_start = pos;

        pos = append_str(buf, cap, pos, "ns id=");
        pos = append_u64(buf, cap, pos, ni->id);
        pos = append_str(buf, cap, pos, " ifaces=");
        pos = append_u64(buf, cap, pos, ni->iface_count);
        pos = append_str(buf, cap, pos, " sockets=");
        pos = append_u64(buf, cap, pos, ni->socket_count);
        pos = append_str(buf, cap, pos, " routes=");
        pos = append_u64(buf, cap, pos, ni->route_count);
        pos = append_str(buf, cap, pos, " lo_rx=");
        pos = append_u64(buf, cap, pos, ni->lo_rx_packets);
        pos = append_str(buf, cap, pos, " lo_tx=");
        pos = append_u64(buf, cap, pos, ni->lo_tx_packets);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    uint32_t vcnt = ns->veth_count <= MICROS_NET_VETH_EP_CAPACITY
        ? ns->veth_count : MICROS_NET_VETH_EP_CAPACITY;

    for (uint32_t i = 0U; i < vcnt; ++i) {
        const struct micros_net_veth_info *vi = &ns->veths[i];
        size_t row_start = pos;

        pos = append_str(buf, cap, pos, "veth slot=");
        pos = append_u64(buf, cap, pos, vi->slot);
        pos = append_str(buf, cap, pos, " name=");
        pos = append_str(buf, cap, pos, vi->name);
        pos = append_str(buf, cap, pos, " ns=");
        pos = append_u64(buf, cap, pos, vi->net_ns);
        pos = append_str(buf, cap, pos, " peer=");
        pos = append_str(buf, cap, pos, vi->peer_name[0] != '\0' ? vi->peer_name : "-");
        pos = append_str(buf, cap, pos, " peer_ns=");
        pos = append_u64(buf, cap, pos, vi->peer_net_ns);
        pos = append_str(buf, cap, pos, " state=");
        pos = append_str(buf, cap, pos, vi->link_up != 0U ? "UP" : "DOWN");
        pos = append_str(buf, cap, pos, " peer_state=");
        pos = append_str(buf, cap, pos, vi->peer_link_up != 0U ? "UP" : "DOWN");
        pos = append_str(buf, cap, pos, " mtu=");
        pos = append_u64(buf, cap, pos, vi->mtu != 0U ? vi->mtu : MICROS_NET_MTU_DEFAULT);
        pos = append_str(buf, cap, pos, " mac=");
        pos = append_mac(buf, cap, pos, vi->mac);
        pos = append_str(buf, cap, pos, " ip=");
        if (vi->ipv4_be != 0U) {
            pos = append_ipv4_be(buf, cap, pos, vi->ipv4_be);
            pos = append_str(buf, cap, pos, "/");
            pos = append_u64(buf, cap, pos, vi->ipv4_prefix_len != 0U ? vi->ipv4_prefix_len : 24U);
        } else {
            pos = append_str(buf, cap, pos, "-");
        }
        pos = append_str(buf, cap, pos, " ip6=");
        if (!ipv6_is_all_zero(vi->ipv6)) {
            pos = append_ipv6(buf, cap, pos, vi->ipv6);
            pos = append_str(buf, cap, pos, "/");
            pos = append_u64(buf, cap, pos, vi->ipv6_prefix_len != 0U ? vi->ipv6_prefix_len : 64U);
        } else {
            pos = append_str(buf, cap, pos, "-");
        }
        pos = append_str(buf, cap, pos, " rx=");
        pos = append_u64(buf, cap, pos, vi->rx_packets);
        pos = append_str(buf, cap, pos, "/");
        pos = append_u64(buf, cap, pos, vi->rx_bytes);
        pos = append_str(buf, cap, pos, " tx=");
        pos = append_u64(buf, cap, pos, vi->tx_packets);
        pos = append_str(buf, cap, pos, "/");
        pos = append_u64(buf, cap, pos, vi->tx_bytes);
        pos = append_str(buf, cap, pos, " drops=");
        pos = append_u64(buf, cap, pos, vi->rx_drops);
        if (vi->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
            pos = append_str(buf, cap, pos, " master_slot=");
            pos = append_u64(buf, cap, pos, vi->master_bridge);
        }
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static const char *nat_proto_str(uint8_t proto)
{
    if (proto == MICROS_VFS_IPPROTO_TCP) return "tcp";
    if (proto == MICROS_VFS_IPPROTO_UDP) return "udp";
    if (proto == MICROS_VFS_IPPROTO_ICMP) return "icmp";
    return "other";
}

static size_t format_proc_net_nat(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    if (io == NULL || io->query_net_nat == NULL) {
        return append_str(
            buf, cap, pos,
            "nat ip_forward=0 masquerade=0 fwd_pkts=0 fwd_bytes=0 fwd_drops=0 snat_pkts=0 dnat_pkts=0 nat_drops=0 ipv6_forward=0 v6_fwd_pkts=0 v6_fwd_bytes=0 v6_fwd_drops=0\n"
        );
    }
    vfs_zero_bytes(&vfs_net_snap_scratch.nat, sizeof(vfs_net_snap_scratch.nat));
    if (!io->query_net_nat(io->context, caller_ns, &vfs_net_snap_scratch.nat)) {
        return append_str(
            buf, cap, pos,
            "nat ip_forward=0 masquerade=0 fwd_pkts=0 fwd_bytes=0 fwd_drops=0 snat_pkts=0 dnat_pkts=0 nat_drops=0 ipv6_forward=0 v6_fwd_pkts=0 v6_fwd_bytes=0 v6_fwd_drops=0\n"
        );
    }
    const struct micros_net_nat_snapshot *ns = &vfs_net_snap_scratch.nat;

    pos = append_str(buf, cap, pos, "nat ip_forward=");
    pos = append_u64(buf, cap, pos, ns->ip_forward);
    pos = append_str(buf, cap, pos, " masquerade=");
    pos = append_u64(buf, cap, pos, ns->masquerade);
    pos = append_str(buf, cap, pos, " fwd_pkts=");
    pos = append_u64(buf, cap, pos, ns->fwd_packets);
    pos = append_str(buf, cap, pos, " fwd_bytes=");
    pos = append_u64(buf, cap, pos, ns->fwd_bytes);
    pos = append_str(buf, cap, pos, " fwd_drops=");
    pos = append_u64(buf, cap, pos, ns->fwd_drops);
    pos = append_str(buf, cap, pos, " snat_pkts=");
    pos = append_u64(buf, cap, pos, ns->snat_packets);
    pos = append_str(buf, cap, pos, " dnat_pkts=");
    pos = append_u64(buf, cap, pos, ns->dnat_packets);
    pos = append_str(buf, cap, pos, " nat_drops=");
    pos = append_u64(buf, cap, pos, ns->nat_drops);
    pos = append_str(buf, cap, pos, " ipv6_forward=");
    pos = append_u64(buf, cap, pos, ns->ipv6_forward);
    pos = append_str(buf, cap, pos, " v6_fwd_pkts=");
    pos = append_u64(buf, cap, pos, ns->v6_fwd_packets);
    pos = append_str(buf, cap, pos, " v6_fwd_bytes=");
    pos = append_u64(buf, cap, pos, ns->v6_fwd_bytes);
    pos = append_str(buf, cap, pos, " v6_fwd_drops=");
    pos = append_u64(buf, cap, pos, ns->v6_fwd_drops);
    pos = append_str(buf, cap, pos, "\n");

    uint32_t rcnt = ns->dnat_rule_count <= MICROS_NET_DNAT_RULE_CAPACITY
        ? ns->dnat_rule_count : MICROS_NET_DNAT_RULE_CAPACITY;

    for (uint32_t i = 0U; i < rcnt; ++i) {
        const struct micros_net_dnat_rule_info *r = &ns->dnat_rules[i];
        size_t row_start = pos;

        pos = append_str(buf, cap, pos, "dnat ");
        pos = append_u64(buf, cap, pos, i + 1U);
        pos = append_str(buf, cap, pos, " id=");
        pos = append_u64(buf, cap, pos, r->id);
        pos = append_str(buf, cap, pos, " proto=");
        pos = append_str(buf, cap, pos, nat_proto_str(r->proto));
        pos = append_str(buf, cap, pos, " ext_port=");
        pos = append_u64(buf, cap, pos, r->ext_port);
        pos = append_str(buf, cap, pos, " dst=");
        pos = append_ipv4_be(buf, cap, pos, r->dst_ip_be);
        pos = append_str(buf, cap, pos, ":");
        pos = append_u64(buf, cap, pos, r->dst_port);
        pos = append_str(buf, cap, pos, " pkts=");
        pos = append_u64(buf, cap, pos, r->packets);
        pos = append_str(buf, cap, pos, " bytes=");
        pos = append_u64(buf, cap, pos, r->bytes);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }

    uint32_t ecnt = ns->entry_count <= MICROS_NET_NAT_ENTRY_CAPACITY
        ? ns->entry_count : MICROS_NET_NAT_ENTRY_CAPACITY;

    for (uint32_t i = 0U; i < ecnt; ++i) {
        const struct micros_net_nat_entry_info *e = &ns->entries[i];
        size_t row_start = pos;

        pos = append_str(buf, cap, pos, "entry id=");
        pos = append_u64(buf, cap, pos, e->id);
        pos = append_str(buf, cap, pos, " type=");
        pos = append_str(buf, cap, pos, e->is_dnat != 0U ? "dnat" : "snat");
        pos = append_str(buf, cap, pos, " proto=");
        pos = append_str(buf, cap, pos, nat_proto_str(e->proto));
        pos = append_str(buf, cap, pos, " ns=");
        pos = append_u64(buf, cap, pos, e->inner_ns);
        pos = append_str(buf, cap, pos, " orig=");
        pos = append_ipv4_be(buf, cap, pos, e->orig_src_be);
        pos = append_str(buf, cap, pos, ":");
        pos = append_u64(buf, cap, pos, e->orig_sport);
        pos = append_str(buf, cap, pos, "->");
        pos = append_ipv4_be(buf, cap, pos, e->orig_dst_be);
        pos = append_str(buf, cap, pos, ":");
        pos = append_u64(buf, cap, pos, e->orig_dport);
        pos = append_str(buf, cap, pos, " nat=");
        pos = append_ipv4_be(buf, cap, pos, e->nat_ip_be);
        pos = append_str(buf, cap, pos, ":");
        pos = append_u64(buf, cap, pos, e->nat_port);
        pos = append_str(buf, cap, pos, " ttl_ms=");
        pos = append_u64(buf, cap, pos, e->ttl_ms);
        pos = append_str(buf, cap, pos, " pkts=");
        pos = append_u64(buf, cap, pos, e->packets);
        pos = append_str(buf, cap, pos, " bytes=");
        pos = append_u64(buf, cap, pos, e->bytes);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static size_t format_proc_net_bridge(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    if (io == NULL || io->query_net_bridge == NULL) {
        return pos;
    }
    vfs_load_ns_iface_names(caller_ns, io);
    vfs_zero_bytes(&vfs_net_snap_scratch.bridge, sizeof(vfs_net_snap_scratch.bridge));
    if (!io->query_net_bridge(io->context, caller_ns, &vfs_net_snap_scratch.bridge)) {
        return pos;
    }
    const struct micros_net_bridge_snapshot *bs = &vfs_net_snap_scratch.bridge;
    uint32_t bcnt = bs->bridge_count <= MICROS_NET_BRIDGE_CAPACITY
        ? bs->bridge_count : MICROS_NET_BRIDGE_CAPACITY;

    for (uint32_t i = 0U; i < bcnt; ++i) {
        const struct micros_net_bridge_info *bi = &bs->bridges[i];
        size_t row_start = pos;

        pos = append_str(buf, cap, pos, "bridge slot=");
        pos = append_u64(buf, cap, pos, bi->slot);
        pos = append_str(buf, cap, pos, " name=");
        pos = append_str(buf, cap, pos, bi->name);
        pos = append_str(buf, cap, pos, " ns=");
        pos = append_u64(buf, cap, pos, bi->net_ns);
        pos = append_str(buf, cap, pos, " state=");
        pos = append_str(buf, cap, pos, bi->link_up != 0U ? "UP" : "DOWN");
        pos = append_str(buf, cap, pos, " mtu=");
        pos = append_u64(buf, cap, pos, bi->mtu != 0U ? bi->mtu : MICROS_NET_MTU_DEFAULT);
        pos = append_str(buf, cap, pos, " mac=");
        pos = append_mac(buf, cap, pos, bi->mac);
        pos = append_str(buf, cap, pos, " ip=");
        if (bi->ipv4_be != 0U) {
            pos = append_ipv4_be(buf, cap, pos, bi->ipv4_be);
            pos = append_str(buf, cap, pos, "/");
            pos = append_u64(buf, cap, pos, bi->ipv4_prefix_len != 0U ? bi->ipv4_prefix_len : 24U);
        } else {
            pos = append_str(buf, cap, pos, "-");
        }
        pos = append_str(buf, cap, pos, " ip6=");
        if (!ipv6_is_all_zero(bi->ipv6)) {
            pos = append_ipv6(buf, cap, pos, bi->ipv6);
            pos = append_str(buf, cap, pos, "/");
            pos = append_u64(buf, cap, pos, bi->ipv6_prefix_len != 0U ? bi->ipv6_prefix_len : 64U);
        } else {
            pos = append_str(buf, cap, pos, "-");
        }
        pos = append_str(buf, cap, pos, " ports=");
        pos = append_u64(buf, cap, pos, bi->port_count);
        pos = append_str(buf, cap, pos, " fdb=");
        pos = append_u64(buf, cap, pos, bi->fdb_count);
        pos = append_str(buf, cap, pos, " fdb_hits=");
        pos = append_u64(buf, cap, pos, bi->fdb_hits);
        pos = append_str(buf, cap, pos, " floods=");
        pos = append_u64(buf, cap, pos, bi->flood_packets);
        pos = append_str(buf, cap, pos, " rx=");
        pos = append_u64(buf, cap, pos, bi->rx_packets);
        pos = append_str(buf, cap, pos, "/");
        pos = append_u64(buf, cap, pos, bi->rx_bytes);
        pos = append_str(buf, cap, pos, " tx=");
        pos = append_u64(buf, cap, pos, bi->tx_packets);
        pos = append_str(buf, cap, pos, "/");
        pos = append_u64(buf, cap, pos, bi->tx_bytes);
        pos = append_str(buf, cap, pos, " drops=");
        pos = append_u64(buf, cap, pos, bi->rx_drops);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';

        uint32_t fcnt = bi->fdb_count <= MICROS_NET_BRIDGE_FDB_CAPACITY
            ? bi->fdb_count : MICROS_NET_BRIDGE_FDB_CAPACITY;

        for (uint32_t f = 0U; f < fcnt; ++f) {
            const struct micros_net_bridge_fdb_info *fi = &bi->fdb[f];
            size_t fstart = pos;

            pos = append_str(buf, cap, pos, "fdb bridge=");
            pos = append_str(buf, cap, pos, bi->name);
            pos = append_str(buf, cap, pos, " mac=");
            pos = append_mac(buf, cap, pos, fi->mac);
            pos = append_str(buf, cap, pos, " port=");
            if (fi->port_slot < MICROS_NET_VETH_EP_CAPACITY
                && vfs_veth_route_names[fi->port_slot][0] != '\0') {
                pos = append_str(buf, cap, pos, vfs_veth_route_names[fi->port_slot]);
            } else {
                pos = append_u64(buf, cap, pos, fi->port_slot);
            }
            pos = append_str(buf, cap, pos, " age_ms=");
            pos = append_u64(buf, cap, pos, fi->age_ms);
            if (pos >= cap) {
                pos = fstart;
                break;
            }
            buf[pos++] = '\n';
        }
    }
    return pos;
}

static size_t format_proc_net_route6(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    pos = append_str(buf, cap, pos, "Iface Dest Prefix Gateway Flags Use Metric MTU\n");
    if (io == NULL || io->query_net_routes6_ns == NULL) {
        return pos;
    }
    vfs_load_ns_iface_names(caller_ns, io);
    vfs_zero_bytes(&vfs_net_snap_scratch.routes6, sizeof(vfs_net_snap_scratch.routes6));
    if (!io->query_net_routes6_ns(io->context, caller_ns, &vfs_net_snap_scratch.routes6)) {
        return pos;
    }
    const struct micros_net_route6_snapshot *rs = &vfs_net_snap_scratch.routes6;
    uint32_t cnt = rs->count <= MICROS_NET_ROUTE6_CAPACITY
        ? rs->count : MICROS_NET_ROUTE6_CAPACITY;

    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct micros_net_route6_info *r = &rs->routes[i];
        size_t row_start = pos;
        uint16_t rflags = (uint16_t)(r->flags & (MICROS_NET_RTF_UP | MICROS_NET_RTF_GATEWAY | MICROS_NET_RTF_HOST));

        pos = append_str(buf, cap, pos, fw_iface_str(r->iface));
        pos = append_str(buf, cap, pos, " ");
        pos = append_ipv6(buf, cap, pos, r->dest);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, r->prefix_len);
        pos = append_str(buf, cap, pos, " ");
        pos = append_ipv6(buf, cap, pos, r->gateway);
        pos = append_str(buf, cap, pos, " ");
        pos = append_hex_u16_fixed4(buf, cap, pos, rflags);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, r->use_count);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, r->metric);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, r->iface == MICROS_NET_IFACE_LO ? 65536U : (uint64_t)r->mtu);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static size_t format_proc_net(
    uint16_t special,
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    bool has_net = false;

    if (special == MICROS_VFS_VIRT_PROC_NET_NETNS) {
        return format_proc_net_netns(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_NAT) {
        return format_proc_net_nat(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_BRIDGE) {
        return format_proc_net_bridge(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_ROUTE6) {
        return format_proc_net_route6(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_WG) {
        return format_proc_net_wg(caller_ns == 0U ? io : NULL, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_FW || special == MICROS_VFS_VIRT_PROC_NET_CONNTRACK) {
        return format_proc_net_fw_and_ct(special, caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_ROUTE
        && io != NULL
        && (io->query_net_routes_ns != NULL || (caller_ns == 0U && io->query_net_routes != NULL))) {
        vfs_load_ns_iface_names(caller_ns, io);
        vfs_zero_bytes(&vfs_net_snap_scratch.routes, sizeof(vfs_net_snap_scratch.routes));
        bool got_rt = (io->query_net_routes_ns != NULL)
            ? io->query_net_routes_ns(io->context, caller_ns, &vfs_net_snap_scratch.routes)
            : io->query_net_routes(io->context, &vfs_net_snap_scratch.routes);

        if (got_rt) {
            pos = append_str(
                buf, cap, pos,
                "Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT\n"
            );
            const struct micros_net_route_snapshot *rs = &vfs_net_snap_scratch.routes;
            uint32_t cnt = rs->count <= MICROS_NET_ROUTE_CAPACITY
                ? rs->count : MICROS_NET_ROUTE_CAPACITY;

            for (uint32_t i = 0U; i < cnt; ++i) {
                const struct micros_net_route_info *r = &rs->routes[i];
                size_t row_start = pos;
                uint16_t rflags = (uint16_t)(r->flags & (MICROS_NET_RTF_UP | MICROS_NET_RTF_GATEWAY | MICROS_NET_RTF_HOST));

                pos = append_str(buf, cap, pos, fw_iface_str(r->iface));
                pos = append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, r->dest_be);
                pos = append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, r->gateway_be);
                pos = append_str(buf, cap, pos, " ");
                pos = append_hex_u16_fixed4(buf, cap, pos, rflags);
                pos = append_str(buf, cap, pos, " 0 ");
                pos = append_u64(buf, cap, pos, r->use_count);
                pos = append_str(buf, cap, pos, " ");
                pos = append_u64(buf, cap, pos, r->metric);
                pos = append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, r->mask_be);
                pos = append_str(buf, cap, pos, " ");
                pos = append_u64(buf, cap, pos, r->iface == MICROS_NET_IFACE_LO ? 65536U : (uint64_t)r->mtu);
                pos = append_str(buf, cap, pos, " 0 0");
                if (pos >= cap) {
                    pos = row_start;
                    break;
                }
                buf[pos++] = '\n';
            }
            return pos;
        }
    }

    vfs_zero_bytes(&vfs_net_info_scratch, sizeof(vfs_net_info_scratch));
    if (io != NULL) {
        if (io->query_net_info_ns != NULL) {
            has_net = io->query_net_info_ns(io->context, caller_ns, &vfs_net_info_scratch);
        } else if (caller_ns == 0U && io->query_net_info != NULL) {
            has_net = io->query_net_info(io->context, &vfs_net_info_scratch);
        }
    }

    if (special == MICROS_VFS_VIRT_PROC_NET_DEV) {
        pos = append_str(
            buf, cap, pos,
            "iface state mtu mac ipv4 netmask gw dns ipv6_global ipv6_ll rx_pkts rx_bytes rx_drops tx_pkts tx_bytes\n"
        );
        pos = append_str(
            buf, cap, pos,
            "lo UP 65536 00:00:00:00:00:00 127.0.0.1 255.0.0.0 0.0.0.0 0.0.0.0 ::1/128 - "
        );
        pos = append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_rx_packets : 0U);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_rx_bytes : 0U);
        pos = append_str(buf, cap, pos, " 0 ");
        pos = append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_tx_packets : 0U);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_tx_bytes : 0U);
        pos = append_str(buf, cap, pos, "\n");

        if (has_net && caller_ns == 0U) {
            const struct micros_net_info_snapshot *ns = &vfs_net_info_scratch;
            size_t row_start = pos;

            pos = append_str(buf, cap, pos, "eth0 ");
            pos = append_str(
                buf, cap, pos,
                (ns->flags & MICROS_NET_SNAP_FLAG_LINK_UP) != 0U ? "UP " : "DOWN "
            );
            pos = append_u64(buf, cap, pos, ns->mtu != 0U ? ns->mtu : MICROS_NET_MTU_DEFAULT);
            pos = append_str(buf, cap, pos, " ");
            pos = append_mac(buf, cap, pos, ns->mac);
            pos = append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->ipv4_be);
            pos = append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->netmask_be);
            pos = append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->gateway_v4_be);
            pos = append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->dns_v4_be);
            pos = append_str(buf, cap, pos, " ");
            if (!ipv6_is_all_zero(ns->ipv6_global)) {
                pos = append_ipv6(buf, cap, pos, ns->ipv6_global);
                pos = append_str(buf, cap, pos, "/");
                pos = append_u64(buf, cap, pos, ns->ipv6_prefix_len != 0U ? ns->ipv6_prefix_len : 64U);
            } else {
                pos = append_str(buf, cap, pos, "-");
            }
            pos = append_str(buf, cap, pos, " ");
            if (!ipv6_is_all_zero(ns->ipv6_ll)) {
                pos = append_ipv6(buf, cap, pos, ns->ipv6_ll);
                pos = append_str(buf, cap, pos, "/64");
            } else {
                pos = append_str(buf, cap, pos, "-");
            }
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, ns->rx_packets);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, ns->rx_bytes);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, ns->rx_drops);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, ns->tx_packets);
            pos = append_str(buf, cap, pos, " ");
            pos = append_u64(buf, cap, pos, ns->tx_bytes);
            if (pos >= cap) {
                pos = row_start;
            } else {
                buf[pos++] = '\n';
            }
        }
        if (caller_ns == 0U && io != NULL && io->query_net_wg != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.wg, sizeof(vfs_net_snap_scratch.wg));
            if (io->query_net_wg(io->context, &vfs_net_snap_scratch.wg)) {
                const struct micros_net_wg_snapshot *wg = &vfs_net_snap_scratch.wg;
                size_t row_start = pos;

                pos = append_str(buf, cap, pos, "wg0 ");
                pos = append_str(
                    buf, cap, pos,
                    (wg->flags & MICROS_NET_WG_SNAP_LINK_UP) != 0U ? "UP " : "DOWN "
                );
                pos = append_u64(buf, cap, pos, wg->mtu != 0U ? wg->mtu : MICROS_NET_WG_MTU_DEFAULT);
                pos = append_str(buf, cap, pos, " 00:00:00:00:00:00 ");
                pos = append_ipv4_be(buf, cap, pos, wg->ipv4_be);
                pos = append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, wg->netmask_be);
                pos = append_str(buf, cap, pos, " 0.0.0.0 0.0.0.0 ");
                if (!ipv6_is_all_zero(wg->ipv6)) {
                    pos = append_ipv6(buf, cap, pos, wg->ipv6);
                    pos = append_str(buf, cap, pos, "/");
                    pos = append_u64(
                        buf, cap, pos,
                        wg->ipv6_prefix_len != 0U ? wg->ipv6_prefix_len : 64U
                    );
                } else {
                    pos = append_str(buf, cap, pos, "-");
                }
                pos = append_str(buf, cap, pos, " - ");
                pos = append_u64(buf, cap, pos, wg->rx_packets);
                pos = append_str(buf, cap, pos, " ");
                pos = append_u64(buf, cap, pos, wg->rx_bytes);
                pos = append_str(buf, cap, pos, " ");
                pos = append_u64(buf, cap, pos, wg->rx_drops);
                pos = append_str(buf, cap, pos, " ");
                pos = append_u64(buf, cap, pos, wg->tx_packets);
                pos = append_str(buf, cap, pos, " ");
                pos = append_u64(buf, cap, pos, wg->tx_bytes);
                if (pos >= cap) {
                    pos = row_start;
                } else {
                    buf[pos++] = '\n';
                }
            }
        }
        if (io != NULL && io->query_net_netns != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.netns, sizeof(vfs_net_snap_scratch.netns));
            if (io->query_net_netns(io->context, caller_ns, &vfs_net_snap_scratch.netns)) {
                const struct micros_net_netns_snapshot *nns = &vfs_net_snap_scratch.netns;
                uint32_t vc = nns->veth_count <= MICROS_NET_VETH_EP_CAPACITY
                    ? nns->veth_count : MICROS_NET_VETH_EP_CAPACITY;

                for (uint32_t i = 0U; i < vc; ++i) {
                    const struct micros_net_veth_info *vi = &nns->veths[i];

                    if (vi->net_ns != caller_ns) {
                        continue;
                    }
                    size_t row_start = pos;

                    pos = append_str(buf, cap, pos, vi->name);
                    pos = append_str(buf, cap, pos, vi->link_up != 0U ? " UP " : " DOWN ");
                    pos = append_u64(buf, cap, pos, vi->mtu != 0U ? vi->mtu : MICROS_NET_MTU_DEFAULT);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_mac(buf, cap, pos, vi->mac);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, vi->ipv4_be);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, vi->netmask_be);
                    pos = append_str(buf, cap, pos, " 0.0.0.0 0.0.0.0 ");
                    if (!ipv6_is_all_zero(vi->ipv6)) {
                        pos = append_ipv6(buf, cap, pos, vi->ipv6);
                        pos = append_str(buf, cap, pos, "/");
                        pos = append_u64(
                            buf, cap, pos,
                            vi->ipv6_prefix_len != 0U ? vi->ipv6_prefix_len : 64U
                        );
                    } else {
                        pos = append_str(buf, cap, pos, "-");
                    }
                    pos = append_str(buf, cap, pos, " ");
                    if (!ipv6_is_all_zero(vi->ipv6_ll)) {
                        pos = append_ipv6(buf, cap, pos, vi->ipv6_ll);
                        pos = append_str(buf, cap, pos, "/64");
                    } else {
                        pos = append_str(buf, cap, pos, "-");
                    }
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, vi->rx_packets);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, vi->rx_bytes);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, vi->rx_drops);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, vi->tx_packets);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, vi->tx_bytes);
                    if (pos >= cap) {
                        pos = row_start;
                        break;
                    }
                    buf[pos++] = '\n';
                }
            }
        }
        if (io != NULL && io->query_net_bridge != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.bridge, sizeof(vfs_net_snap_scratch.bridge));
            if (io->query_net_bridge(io->context, caller_ns, &vfs_net_snap_scratch.bridge)) {
                const struct micros_net_bridge_snapshot *bs = &vfs_net_snap_scratch.bridge;
                uint32_t bc = bs->bridge_count <= MICROS_NET_BRIDGE_CAPACITY
                    ? bs->bridge_count : MICROS_NET_BRIDGE_CAPACITY;

                for (uint32_t i = 0U; i < bc; ++i) {
                    const struct micros_net_bridge_info *bi = &bs->bridges[i];

                    if (bi->net_ns != caller_ns) {
                        continue;
                    }
                    size_t row_start = pos;

                    pos = append_str(buf, cap, pos, bi->name);
                    pos = append_str(buf, cap, pos, bi->link_up != 0U ? " UP " : " DOWN ");
                    pos = append_u64(buf, cap, pos, bi->mtu != 0U ? bi->mtu : MICROS_NET_MTU_DEFAULT);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_mac(buf, cap, pos, bi->mac);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, bi->ipv4_be);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, bi->netmask_be);
                    pos = append_str(buf, cap, pos, " 0.0.0.0 0.0.0.0 ");
                    if (!ipv6_is_all_zero(bi->ipv6)) {
                        pos = append_ipv6(buf, cap, pos, bi->ipv6);
                        pos = append_str(buf, cap, pos, "/");
                        pos = append_u64(
                            buf, cap, pos,
                            bi->ipv6_prefix_len != 0U ? bi->ipv6_prefix_len : 64U
                        );
                    } else {
                        pos = append_str(buf, cap, pos, "-");
                    }
                    pos = append_str(buf, cap, pos, " ");
                    if (!ipv6_is_all_zero(bi->ipv6_ll)) {
                        pos = append_ipv6(buf, cap, pos, bi->ipv6_ll);
                        pos = append_str(buf, cap, pos, "/64");
                    } else {
                        pos = append_str(buf, cap, pos, "-");
                    }
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, bi->rx_packets);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, bi->rx_bytes);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, bi->rx_drops);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, bi->tx_packets);
                    pos = append_str(buf, cap, pos, " ");
                    pos = append_u64(buf, cap, pos, bi->tx_bytes);
                    if (pos >= cap) {
                        pos = row_start;
                        break;
                    }
                    buf[pos++] = '\n';
                }
            }
        }
        return pos;
    }

    if (special == MICROS_VFS_VIRT_PROC_NET_ARP) {
        pos = append_str(buf, cap, pos, "IP address HW type Flags HW address Mask Device\n");
        if (has_net) {
            const struct micros_net_info_snapshot *ns = &vfs_net_info_scratch;
            uint32_t count = ns->arp_count <= MICROS_NET_ARP_SNAP_CAPACITY
                ? ns->arp_count : MICROS_NET_ARP_SNAP_CAPACITY;

            for (uint32_t i = 0U; i < count; ++i) {
                const struct micros_net_arp_info *a = &ns->arp[i];
                size_t row_start = pos;

                if (a->ipv4_be == 0U) {
                    continue;
                }
                pos = append_ipv4_be(buf, cap, pos, a->ipv4_be);
                pos = append_str(buf, cap, pos, " 0x1 0x");
                pos = append_hex_u16_min(buf, cap, pos, a->flags);
                pos = append_str(buf, cap, pos, " ");
                pos = append_mac(buf, cap, pos, a->mac);
                pos = append_str(buf, cap, pos, " * eth0");
                if (pos >= cap) {
                    pos = row_start;
                    break;
                }
                buf[pos++] = '\n';
            }
        }
        return pos;
    }

    if (special == MICROS_VFS_VIRT_PROC_NET_ROUTE) {
        pos = append_str(
            buf, cap, pos,
            "Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT\n"
        );
        if (has_net) {
            const struct micros_net_info_snapshot *ns = &vfs_net_info_scratch;
            uint32_t mtu = ns->mtu != 0U ? ns->mtu : MICROS_NET_MTU_DEFAULT;

            if (ns->gateway_v4_be != 0U) {
                size_t row_start = pos;

                pos = append_str(buf, cap, pos, "eth0 0.0.0.0 ");
                pos = append_ipv4_be(buf, cap, pos, ns->gateway_v4_be);
                pos = append_str(buf, cap, pos, " 0003 0 0 100 0.0.0.0 ");
                pos = append_u64(buf, cap, pos, mtu);
                pos = append_str(buf, cap, pos, " 0 0");
                if (pos >= cap) {
                    pos = row_start;
                } else {
                    buf[pos++] = '\n';
                }
            }
            if (ns->ipv4_be != 0U && ns->netmask_be != 0U) {
                size_t row_start = pos;
                uint32_t net_be = ns->ipv4_be & ns->netmask_be;

                pos = append_str(buf, cap, pos, "eth0 ");
                pos = append_ipv4_be(buf, cap, pos, net_be);
                pos = append_str(buf, cap, pos, " 0.0.0.0 0001 0 0 0 ");
                pos = append_ipv4_be(buf, cap, pos, ns->netmask_be);
                pos = append_str(buf, cap, pos, " ");
                pos = append_u64(buf, cap, pos, mtu);
                pos = append_str(buf, cap, pos, " 0 0");
                if (pos >= cap) {
                    pos = row_start;
                } else {
                    buf[pos++] = '\n';
                }
            }
        }
        {
            size_t row_start = pos;

            pos = append_str(buf, cap, pos, "lo 127.0.0.0 0.0.0.0 0001 0 0 0 255.0.0.0 65536 0 0");
            if (pos >= cap) {
                pos = row_start;
            } else {
                buf[pos++] = '\n';
            }
        }
        return pos;
    }

    bool want_tcp = (special == MICROS_VFS_VIRT_PROC_NET_TCP);

    pos = append_str(buf, cap, pos, "proto local remote state rxq txq\n");
    if (!has_net) {
        return pos;
    }
    uint32_t cnt = vfs_net_info_scratch.socket_count;

    if (cnt > MICROS_NET_SOCKET_CAPACITY) {
        cnt = MICROS_NET_SOCKET_CAPACITY;
    }
    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct micros_net_socket_info *si = &vfs_net_info_scratch.sockets[i];
        bool is_tcp = (si->sock_type == MICROS_VFS_SOCK_STREAM);
        bool is_udp = (si->sock_type == MICROS_VFS_SOCK_DGRAM);

        if ((want_tcp && !is_tcp) || (!want_tcp && !is_udp)) {
            continue;
        }
        size_t row_start = pos;

        if (want_tcp) {
            pos = append_str(buf, cap, pos, si->domain == MICROS_VFS_AF_INET6 ? "tcp6 " : "tcp ");
        } else {
            pos = append_str(buf, cap, pos, si->domain == MICROS_VFS_AF_INET6 ? "udp6 " : "udp ");
        }
        pos = append_sock_endpoint(buf, cap, pos, si->domain, si->local_ip, si->local_port);
        pos = append_str(buf, cap, pos, " ");
        pos = append_sock_endpoint(buf, cap, pos, si->domain, si->peer_ip, si->peer_port);
        pos = append_str(buf, cap, pos, " ");
        if (want_tcp) {
            pos = append_str(buf, cap, pos, tcp_state_label(si->tcp_state));
        } else {
            pos = append_str(
                buf, cap, pos,
                (si->flags & MICROS_NET_SOCK_INFO_CONNECTED) != 0U ? "ESTABLISHED" : "UNCONN"
            );
        }
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, si->rx_queue);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, si->tx_queue);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static size_t append_padded_col(char *dst, size_t cap, size_t pos, size_t target_col)
{
    while (pos < target_col && pos < cap) {
        dst[pos++] = ' ';
    }
    return pos;
}

static size_t append_rlimit_row(
    char *dst,
    size_t cap,
    size_t pos,
    const char *label,
    const struct micros_vfs_rlimit_pair *pair,
    const char *units
)
{
    size_t line_start = pos;

    pos = append_str(dst, cap, pos, label);
    pos = append_padded_col(dst, cap, pos, line_start + 26U);
    if (pair->cur == MICROS_PM_RLIM_INFINITY) {
        pos = append_str(dst, cap, pos, "unlimited");
    } else {
        pos = append_u64(dst, cap, pos, pair->cur);
    }
    pos = append_padded_col(dst, cap, pos, line_start + 47U);
    if (pair->max == MICROS_PM_RLIM_INFINITY) {
        pos = append_str(dst, cap, pos, "unlimited");
    } else {
        pos = append_u64(dst, cap, pos, pair->max);
    }
    pos = append_padded_col(dst, cap, pos, line_start + 68U);
    pos = append_str(dst, cap, pos, units);
    return append_str(dst, cap, pos, "\n");
}

static const char *platform_uart_kind_str(uint32_t kind)
{
    switch (kind) {
    case MICROS_UART_KIND_NS16550A: return "ns16550a";
    case MICROS_UART_KIND_SIFIVE: return "sifive,uart0";
    case MICROS_UART_KIND_DW_APB: return "snps,dw-apb-uart";
    default: return "none";
    }
}

static const char *platform_virtio_id_str(uint32_t device_id)
{
    switch (device_id) {
    case 0U: return "empty";
    case 1U: return "net";
    case 2U: return "blk";
    case 4U: return "rng";
    case 9U: return "9p";
    default: return "unknown";
    }
}

static size_t format_proc_platform(
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    bool ok = false;

    vfs_zero_bytes(&vfs_net_snap_scratch.platform, sizeof(vfs_net_snap_scratch.platform));
    if (io != NULL && io->query_platform_info != NULL) {
        ok = io->query_platform_info(io->context, &vfs_net_snap_scratch.platform);
    }
    if (!ok) {
        pos = append_str(buf, cap, pos, "source\t\t: unavailable\n");
        return pos;
    }
    const struct micros_platform_snapshot *p = &vfs_net_snap_scratch.platform;
    uint32_t cpu_cnt = p->sv39_cpu_count <= MICROS_FDT_MAX_CPUS
        ? p->sv39_cpu_count : MICROS_FDT_MAX_CPUS;
    uint32_t slot_cnt = p->virtio_slot_count <= MICROS_FDT_MAX_VIRTIO_SLOTS
        ? p->virtio_slot_count : MICROS_FDT_MAX_VIRTIO_SLOTS;

    pos = append_str(buf, cap, pos, "model\t\t: ");
    pos = append_str(buf, cap, pos, p->model[0] != '\0' ? p->model : "unknown");
    pos = append_str(buf, cap, pos, "\ncompatible\t: ");
    pos = append_str(buf, cap, pos, p->compatible[0] != '\0' ? p->compatible : "unknown");
    pos = append_str(buf, cap, pos, "\nsource\t\t: ");
    pos = append_str(
        buf, cap, pos,
        (p->flags & MICROS_PLATFORM_SNAPSHOT_FLAG_FROM_FDT) != 0U ? "fdt" : "default"
    );
    pos = append_str(buf, cap, pos, "\ntimebase_hz\t: ");
    pos = append_u64(buf, cap, pos, p->timebase_hz);
    pos = append_str(buf, cap, pos, "\nboot_hart\t: ");
    pos = append_u64(buf, cap, pos, p->boot_hart_id);
    pos = append_str(buf, cap, pos, "\nonline_harts\t: ");
    pos = append_u64(buf, cap, pos, p->online_harts);
    pos = append_str(buf, cap, pos, "\nsv39_cpus\t: ");
    pos = append_u64(buf, cap, pos, cpu_cnt);
    if (cpu_cnt > 0U) {
        pos = append_str(buf, cap, pos, " (");
        for (uint32_t i = 0U; i < cpu_cnt; ++i) {
            if (i > 0U) {
                pos = append_str(buf, cap, pos, ",");
            }
            pos = append_u64(buf, cap, pos, p->sv39_hart_ids[i]);
        }
        pos = append_str(buf, cap, pos, ")");
    }
    pos = append_str(buf, cap, pos, "\nuart\t\t: ");
    pos = append_str(buf, cap, pos, platform_uart_kind_str(p->uart_kind));
    pos = append_str(buf, cap, pos, " base=0x");
    pos = append_hex_addr(buf, cap, pos, p->uart_page_base);
    pos = append_str(buf, cap, pos, " off=0x");
    pos = append_hex_addr(buf, cap, pos, p->uart_page_offset);
    pos = append_str(buf, cap, pos, " len=0x");
    pos = append_hex_addr(buf, cap, pos, p->uart_mapped_length);
    pos = append_str(buf, cap, pos, " irq=");
    pos = append_u64(buf, cap, pos, p->uart_irq_source);
    pos = append_str(buf, cap, pos, " shift=");
    pos = append_u64(buf, cap, pos, p->uart_reg_shift);
    pos = append_str(buf, cap, pos, " width=");
    pos = append_u64(buf, cap, pos, p->uart_reg_io_width);
    pos = append_str(buf, cap, pos, " clk=");
    pos = append_u64(buf, cap, pos, p->uart_clock_hz);

    pos = append_str(buf, cap, pos, "\nplic\t\t: base=0x");
    pos = append_hex_addr(buf, cap, pos, p->plic_base);
    pos = append_str(buf, cap, pos, " size=0x");
    pos = append_hex_addr(buf, cap, pos, p->plic_size);
    pos = append_str(buf, cap, pos, " ctx=");
    pos = append_u64(buf, cap, pos, p->plic_context);
    pos = append_str(buf, cap, pos, " ndev=");
    pos = append_u64(buf, cap, pos, p->plic_source_count);
    pos = append_str(buf, cap, pos, " hart=");
    pos = append_u64(buf, cap, pos, p->plic_target_hart);

    pos = append_str(buf, cap, pos, "\nrtc\t\t: ");
    if ((p->flags & MICROS_PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT) != 0U) {
        pos = append_str(buf, cap, pos, "goldfish-rtc base=0x");
        pos = append_hex_addr(buf, cap, pos, p->rtc_base);
        pos = append_str(buf, cap, pos, " size=0x");
        pos = append_hex_addr(buf, cap, pos, p->rtc_size);
        pos = append_str(buf, cap, pos, " irq=");
        pos = append_u64(buf, cap, pos, p->rtc_irq_source);
    } else {
        pos = append_str(buf, cap, pos, "none");
    }

    pos = append_str(buf, cap, pos, "\nrng\t\t: ");
    if ((p->flags & MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT) != 0U) {
        pos = append_str(buf, cap, pos, "virtio-rng slot=");
        pos = append_u64(buf, cap, pos, p->rng_slot_index);
        pos = append_str(buf, cap, pos, " base=0x");
        pos = append_hex_addr(buf, cap, pos, p->rng_mmio_base);
        pos = append_str(buf, cap, pos, " irq=");
        pos = append_u64(buf, cap, pos, p->rng_irq_source);
        pos = append_str(buf, cap, pos, " bytes=");
        pos = append_u64(buf, cap, pos, p->rng_bytes_generated);
    } else {
        pos = append_str(buf, cap, pos, "none");
    }

    pos = append_str(buf, cap, pos, "\nram_fdt_bytes\t: ");
    pos = append_u64(buf, cap, pos, p->fdt_ram_bytes);
    pos = append_str(buf, cap, pos, "\nram_managed_bytes\t: ");
    pos = append_u64(buf, cap, pos, p->managed_ram_bytes);
    pos = append_str(buf, cap, pos, "\nram_clamped_bytes\t: ");
    pos = append_u64(buf, cap, pos, p->clamped_ram_bytes);
    pos = append_str(buf, cap, pos, "\nvirtio_slots\t: ");
    pos = append_u64(buf, cap, pos, slot_cnt);
    pos = append_str(buf, cap, pos, "\n");
    for (uint32_t i = 0U; i < slot_cnt; ++i) {
        const struct micros_platform_virtio_slot_snapshot *s = &p->virtio_slots[i];
        size_t row_start = pos;

        pos = append_str(buf, cap, pos, "virtio[");
        pos = append_u64(buf, cap, pos, i);
        pos = append_str(buf, cap, pos, "]\t: base=0x");
        pos = append_hex_addr(buf, cap, pos, s->base);
        pos = append_str(buf, cap, pos, " irq=");
        pos = append_u64(buf, cap, pos, s->irq_source);
        pos = append_str(buf, cap, pos, " ver=");
        pos = append_u64(buf, cap, pos, s->version);
        pos = append_str(buf, cap, pos, " id=");
        pos = append_u64(buf, cap, pos, s->device_id);
        pos = append_str(buf, cap, pos, " (");
        pos = append_str(buf, cap, pos, platform_virtio_id_str(s->device_id));
        pos = append_str(buf, cap, pos, ")");
        if (s->tag_len != 0U && s->tag[0] != '\0') {
            pos = append_str(buf, cap, pos, " tag=");
            pos = append_str(buf, cap, pos, s->tag);
        }
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static size_t format_virtual_file(
    const struct micros_vfs_state *state,
    size_t caller_slot,
    uint8_t subkind,
    uint16_t special,
    micros_endpoint_t proc_endpoint,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0;

    if (subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
        if (lookup_live_proc_by_endpoint(state, proc_endpoint, NULL) == NULL) {
            return 0;
        }
        if (io == NULL || io->query_vm_maps == NULL
            || !io->query_vm_maps(io->context, proc_endpoint, &vfs_net_snap_scratch.vm_maps)) {
            return 0;
        }
        const struct micros_vm_maps_snapshot *ms = &vfs_net_snap_scratch.vm_maps;

        for (uint32_t i = 0; i < ms->entry_count && i < MICROS_VM_MAPS_MAX_ENTRIES; ++i) {
            const struct micros_vm_map_entry *e = &ms->entries[i];
            char perms[5];
            const char *tag = "[anon]";

            perms[0] = (e->prot & MICROS_VM_PROT_READ) != 0U ? 'r' : '-';
            perms[1] = (e->prot & MICROS_VM_PROT_WRITE) != 0U ? 'w' : '-';
            perms[2] = (e->prot & MICROS_VM_PROT_EXEC) != 0U ? 'x' : '-';
            perms[3] = (e->flags & MICROS_VM_MAP_SHARED) != 0U ? 's' : 'p';
            perms[4] = '\0';
            if (e->kind == MICROS_VM_MAP_ENTRY_KIND_IMAGE) {
                tag = "[image]";
            } else if (e->kind == MICROS_VM_MAP_ENTRY_KIND_STACK) {
                tag = "[stack]";
            } else if (e->kind == MICROS_VM_MAP_ENTRY_KIND_GUARD) {
                tag = "[guard]";
            } else if (e->kind == MICROS_VM_MAP_ENTRY_KIND_FILE) {
                tag = "[file]";
            }
            pos = append_hex_addr(buf, cap, pos, e->start);
            pos = append_str(buf, cap, pos, "-");
            pos = append_hex_addr(buf, cap, pos, e->end);
            pos = append_str(buf, cap, pos, " ");
            pos = append_str(buf, cap, pos, perms);
            pos = append_str(buf, cap, pos, " ");
            pos = append_hex_addr(buf, cap, pos, e->offset);
            pos = append_str(buf, cap, pos, " 00:00 0          ");
            pos = append_str(buf, cap, pos, tag);
            pos = append_str(buf, cap, pos, "\n");
        }
        return pos;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_LIMITS) {
        size_t pslot = 0;

        if (lookup_live_proc_by_endpoint(state, proc_endpoint, &pslot) == NULL) {
            return 0;
        }
        const struct micros_vfs_rlimit_pair *lim = state->process_rlimits[pslot];

        pos = append_str(
            buf, cap, pos,
            "Limit                     Soft Limit           Hard Limit           Units\n"
        );
        pos = append_rlimit_row(buf, cap, pos, "Max cpu time", &lim[MICROS_PM_RLIMIT_CPU], "seconds");
        pos = append_rlimit_row(buf, cap, pos, "Max file size", &lim[MICROS_PM_RLIMIT_FSIZE], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max data size", &lim[MICROS_PM_RLIMIT_DATA], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max stack size", &lim[MICROS_PM_RLIMIT_STACK], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max core file size", &lim[MICROS_PM_RLIMIT_CORE], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max address space", &lim[MICROS_PM_RLIMIT_AS], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max open files", &lim[MICROS_PM_RLIMIT_NOFILE], "files");
        return pos;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_NS) {
        size_t tslot = 0U;

        if (lookup_live_proc_by_endpoint(state, proc_endpoint, &tslot) == NULL) {
            return 0;
        }
        const struct micros_vfs_container_proc *cp = &state->container[tslot];

        pos = append_str(buf, cap, pos, "uts:[");
        pos = append_u64(buf, cap, pos, cp->uts_ns);
        pos = append_str(buf, cap, pos, "]\npid:[");
        pos = append_u64(buf, cap, pos, cp->pid_ns);
        pos = append_str(buf, cap, pos, "]\nmnt:[");
        pos = append_u64(buf, cap, pos, cp->mnt_ns);
        pos = append_str(buf, cap, pos, "]\nnet:[");
        pos = append_u64(buf, cap, pos, cp->net_ns);
        pos = append_str(buf, cap, pos, "]\n");
        return pos;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_CGROUP) {
        size_t tslot = 0U;

        if (lookup_live_proc_by_endpoint(state, proc_endpoint, &tslot) == NULL) {
            return 0;
        }
        uint8_t cg = state->container[tslot].cgroup_id;
        const char *name = (cg < MICROS_CGROUP_CAPACITY && state->cgroups[cg].in_use != 0U)
            ? state->cgroups[cg].name : "/";

        pos = append_str(buf, cap, pos, "0::");
        if (name[0] != '/') {
            pos = append_str(buf, cap, pos, "/");
        }
        pos = append_str(buf, cap, pos, name);
        pos = append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_PID_STATUS) {
        size_t pslot = 0U;
        const struct micros_vfs_process_record *proc =
            lookup_live_proc_by_endpoint(state, proc_endpoint, &pslot);

        if (proc == NULL) {
            return 0;
        }
        uint64_t open_fds = 0;

        for (size_t d = 0; d < MICROS_VFS_DESCRIPTOR_CAPACITY; ++d) {
            open_fds += proc->descriptors[d] != 0 ? 1U : 0U;
        }
        uint64_t vis_pid = visible_pid_for_caller(state, caller_slot, pslot);
        if (vis_pid == 0U) {
            return 0;
        }
        uint64_t vis_pgid = proc->pgid;
        uint64_t vis_sid = proc->sid;
        if (caller_slot < MICROS_VFS_PROCESS_CAPACITY && state->container[caller_slot].pid_ns != 0U) {
            uint8_t cns = state->container[caller_slot].pid_ns;
            vis_pgid = 0U;
            vis_sid = 0U;
            for (size_t k = 0U; k < MICROS_VFS_PROCESS_CAPACITY; ++k) {
                if (state->processes[k].state != MICROS_VFS_PROCESS_ACTIVE
                    || state->container[k].pid_ns != cns) {
                    continue;
                }
                if (state->processes[k].semantic_pid == proc->pgid) {
                    vis_pgid = state->container[k].ns_pid != 0U
                        ? state->container[k].ns_pid : state->processes[k].semantic_pid;
                }
                if (state->processes[k].semantic_pid == proc->sid) {
                    vis_sid = state->container[k].ns_pid != 0U
                        ? state->container[k].ns_pid : state->processes[k].semantic_pid;
                }
            }
        }
        pos = append_str(buf, cap, pos, "Pid:\t");
        pos = append_u64(buf, cap, pos, vis_pid);
        pos = append_str(buf, cap, pos, "\nPgid:\t");
        pos = append_u64(buf, cap, pos, vis_pgid);
        pos = append_str(buf, cap, pos, "\nSid:\t");
        pos = append_u64(buf, cap, pos, vis_sid);
        pos = append_str(buf, cap, pos, "\nUid:\t");
        pos = append_u64(buf, cap, pos, proc->ruid);
        pos = append_str(buf, cap, pos, "\t");
        pos = append_u64(buf, cap, pos, proc->euid);
        pos = append_str(buf, cap, pos, "\nGid:\t");
        pos = append_u64(buf, cap, pos, proc->rgid);
        pos = append_str(buf, cap, pos, "\t");
        pos = append_u64(buf, cap, pos, proc->egid);
        pos = append_str(buf, cap, pos, "\nUmask:\t");
        pos = append_octal(buf, cap, pos, proc->umask);
        pos = append_str(buf, cap, pos, "\nOpenFds:\t");
        pos = append_u64(buf, cap, pos, open_fds);
        pos = append_str(buf, cap, pos, "\nHasCtty:\t");
        pos = append_u64(buf, cap, pos, proc->has_ctty ? 1U : 0U);
        {
            size_t pslot = (size_t)(proc - state->processes);
            const struct micros_vfs_sandbox_state *sb = &state->sandbox[pslot];

            pos = append_str(buf, cap, pos, "\nNoNewPrivs:\t");
            pos = append_u64(buf, cap, pos, (sb->flags & MICROS_SANDBOX_FLAG_NO_NEW_PRIVS) != 0U ? 1U : 0U);
            pos = append_str(buf, cap, pos, "\nSandbox:\tflags=");
            pos = append_hex32(buf, cap, pos, sb->flags);
            pos = append_str(buf, cap, pos, " pledge=");
            pos = append_hex32(buf, cap, pos, sb->promises);
            pos = append_str(buf, cap, pos, " unveil=");
            pos = append_u64(buf, cap, pos, sb->unveil_count);
            if ((sb->flags & MICROS_SANDBOX_FLAG_UNVEIL_LOCKED) != 0U) {
                pos = append_str(buf, cap, pos, "/locked");
            }
            const struct micros_vfs_container_proc *cp = &state->container[pslot];
            uint8_t cg = cp->cgroup_id < MICROS_CGROUP_CAPACITY ? cp->cgroup_id : 0U;

            pos = append_str(buf, cap, pos, "\nNSpid:\t");
            pos = append_u64(buf, cap, pos, cp->pid_ns);
            pos = append_str(buf, cap, pos, ":");
            pos = append_u64(buf, cap, pos, cp->ns_pid != 0U ? cp->ns_pid : proc->semantic_pid);
            pos = append_str(buf, cap, pos, "\nNSuts:\t");
            pos = append_u64(buf, cap, pos, cp->uts_ns);
            pos = append_str(buf, cap, pos, "\nNSmnt:\t");
            pos = append_u64(buf, cap, pos, cp->mnt_ns);
            pos = append_str(buf, cap, pos, "\nNSnet:\t");
            pos = append_u64(buf, cap, pos, cp->net_ns);
            pos = append_str(buf, cap, pos, "\nCgroup:\t");
            pos = append_str(buf, cap, pos, state->cgroups[cg].in_use != 0U ? state->cgroups[cg].name : "/");
        }
        pos = append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_SYS_HOSTNAME) {
        uint8_t uts_ns = caller_slot < MICROS_VFS_PROCESS_CAPACITY
            ? state->container[caller_slot].uts_ns : 0U;
        const char *hn = (uts_ns < MICROS_UTS_NS_CAPACITY && state->uts_hostnames[uts_ns][0] != '\0')
            ? state->uts_hostnames[uts_ns] : "micros";

        pos = append_str(buf, cap, pos, hn);
        pos = append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_CGROUPS) {
        bool scoped_cg = caller_slot < MICROS_VFS_PROCESS_CAPACITY
            && state->container[caller_slot].pid_ns != 0U;
        uint8_t caller_cg = scoped_cg ? state->container[caller_slot].cgroup_id : 0U;

        pos = append_str(buf, cap, pos, "#id\tname\tpids\tpids_max\tmem_max_k\tcpu_weight\n");
        for (size_t i = 0U; i < MICROS_CGROUP_CAPACITY; ++i) {
            const struct micros_vfs_cgroup_view *cg = &state->cgroups[i];

            if (cg->in_use == 0U || (scoped_cg && i != (size_t)caller_cg)) {
                continue;
            }
            uint64_t pids_cur = cg->pids_current;
            if (i == 0U) {
                pids_cur = 0U;
                for (size_t p = 0U; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
                    if (state->processes[p].state == MICROS_VFS_PROCESS_ACTIVE
                        && state->container[p].cgroup_id == 0U) {
                        ++pids_cur;
                    }
                }
            }
            pos = append_u64(buf, cap, pos, i);
            pos = append_str(buf, cap, pos, "\t");
            pos = append_str(buf, cap, pos, cg->name[0] != '\0' ? cg->name : "/");
            pos = append_str(buf, cap, pos, "\t");
            pos = append_u64(buf, cap, pos, pids_cur);
            pos = append_str(buf, cap, pos, "\t");
            if (cg->pids_max == 0U) {
                pos = append_str(buf, cap, pos, "max");
            } else {
                pos = append_u64(buf, cap, pos, cg->pids_max);
            }
            pos = append_str(buf, cap, pos, "\t");
            if (cg->memory_max_pages == 0U) {
                pos = append_str(buf, cap, pos, "max");
            } else {
                pos = append_u64(buf, cap, pos, (uint64_t)cg->memory_max_pages * 4U);
            }
            pos = append_str(buf, cap, pos, "\t");
            pos = append_u64(buf, cap, pos, cg->cpu_weight);
            pos = append_str(buf, cap, pos, "\n");
        }
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_BLK) {
        return vfs_blk_format_proc_blk(state, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_PLATFORM) {
        return format_proc_platform(io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_LOCKSTAT) {
        static const char *const domain_names[MICROS_LOCK_DOMAIN_COUNT] = {
            "kernel", "mm", "grant", "futex", "ipc", "perf",
            "rq0", "rq1", "rq2", "rq3", "rq4", "rq5", "rq6", "rq7",
        };
        bool ok = false;

        vfs_zero_bytes(&vfs_net_snap_scratch.lockstat, sizeof(vfs_net_snap_scratch.lockstat));
        if (io != NULL && io->query_lockstat != NULL) {
            ok = io->query_lockstat(io->context, &vfs_net_snap_scratch.lockstat);
        }
        const struct micros_lockstat_snapshot *ls = &vfs_net_snap_scratch.lockstat;
        uint32_t harts = (ok && ls->online_harts > 0U && ls->online_harts <= MICROS_LOCK_DOMAIN_RQ_COUNT)
            ? ls->online_harts : 1U;

        pos = append_str(buf, cap, pos, "#lock\trank\tacquisitions\tcontentions\tmax_spins\n");
        for (uint32_t d = 0U; d < MICROS_LOCK_DOMAIN_COUNT; ++d) {
            if (d >= MICROS_LOCK_DOMAIN_RQ_BASE && (d - MICROS_LOCK_DOMAIN_RQ_BASE) >= harts) {
                continue;
            }
            pos = append_str(buf, cap, pos, domain_names[d]);
            pos = append_str(buf, cap, pos, "\t");
            pos = append_u64(buf, cap, pos, ls->locks[d].rank);
            pos = append_str(buf, cap, pos, "\t");
            pos = append_u64(buf, cap, pos, ls->locks[d].acquisitions);
            pos = append_str(buf, cap, pos, "\t");
            pos = append_u64(buf, cap, pos, ls->locks[d].contentions);
            pos = append_str(buf, cap, pos, "\t");
            pos = append_u64(buf, cap, pos, ls->locks[d].max_spins);
            pos = append_str(buf, cap, pos, "\n");
        }
        pos = append_str(buf, cap, pos, "bkl_bypass_syscalls ");
        pos = append_u64(buf, cap, pos, ls->bkl_bypass_syscalls);
        pos = append_str(buf, cap, pos, "\nbkl_bypass_timers ");
        pos = append_u64(buf, cap, pos, ls->bkl_bypass_timers);
        pos = append_str(buf, cap, pos, "\nbkl_bypass_futex_wakes ");
        pos = append_u64(buf, cap, pos, ls->bkl_bypass_futex_wakes);
        pos = append_str(buf, cap, pos, "\nbkl_bypass_grants ");
        pos = append_u64(buf, cap, pos, ls->bkl_bypass_grants);
        pos = append_str(buf, cap, pos, "\nbkl_bypass_ipc ");
        pos = append_u64(buf, cap, pos, ls->bkl_bypass_ipc);
        pos = append_str(buf, cap, pos, "\naffinity_migrations ");
        pos = append_u64(buf, cap, pos, ls->affinity_migrations);
        pos = append_str(buf, cap, pos, "\nsteal_successes ");
        pos = append_u64(buf, cap, pos, ls->steal_successes);
        pos = append_str(buf, cap, pos, "\norder_violations ");
        pos = append_u64(buf, cap, pos, ls->order_violations);
        pos = append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_SYS_ASLR) {
        uint32_t mode = 0U;

        if (io != NULL && io->vm_aslr_ctl != NULL) {
            (void)io->vm_aslr_ctl(io->context, MICROS_VM_ASLR_CTL_GET, 0U, &mode);
        }
        pos = append_u64(buf, cap, pos, mode);
        pos = append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM) {
        uint32_t limit = 0U;

        if (io != NULL && io->vm_swap_ctl != NULL) {
            (void)io->vm_swap_ctl(io->context, MICROS_VM_SWAP_CTL_GET_LIMIT, NULL, 0U, &limit);
        }
        pos = append_u64(buf, cap, pos, limit);
        pos = append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_SWAPS) {
        pos = append_str(buf, cap, pos, "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n");
        if (state->swap_active) {
            uint64_t used_pages = 0U;

            if (io != NULL && io->query_vm_stats != NULL) {
                vfs_zero_bytes(&vfs_net_snap_scratch.vm_stats, sizeof(vfs_net_snap_scratch.vm_stats));
                if (io->query_vm_stats(io->context, &vfs_net_snap_scratch.vm_stats)) {
                    used_pages = vfs_net_snap_scratch.vm_stats.swap_used_pages;
                }
            }
            pos = append_str(buf, cap, pos, state->swap_path);
            pos = append_str(buf, cap, pos, "\tfile\t\t");
            pos = append_u64(buf, cap, pos, (uint64_t)state->swap_pages * 4U);
            pos = append_str(buf, cap, pos, "\t\t");
            pos = append_u64(buf, cap, pos, used_pages * 4U);
            pos = append_str(buf, cap, pos, "\t\t");
            if (state->swap_priority < 0) {
                pos = append_str(buf, cap, pos, "-");
                pos = append_u64(buf, cap, pos, (uint64_t)(-(int64_t)state->swap_priority));
            } else {
                pos = append_u64(buf, cap, pos, (uint64_t)state->swap_priority);
            }
            pos = append_str(buf, cap, pos, "\n");
        }
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_VERSION) {
        return append_str(buf, cap, pos, "micros 0.1.0 riscv64 (POSIX.1-2024 + XSI)\n");
    }
    if (special == MICROS_VFS_VIRT_PROC_MOUNTS) {
        uint8_t caller_mnt = caller_slot < MICROS_VFS_PROCESS_CAPACITY
            ? state->container[caller_slot].mnt_ns : 0U;

        return vfs_mount_format_proc_mounts(state, caller_mnt, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_UPTIME) {
        uint64_t ticks = query_monotonic_ticks(io);
        /* 10 MHz RISC-V QEMU virt timer => 100000 ticks per centisecond. */
        uint64_t total_cs = ticks / UINT64_C(100000);
        uint64_t sec = total_cs / 100U;
        uint64_t cs = total_cs % 100U;

        pos = append_u64(buf, cap, pos, sec);
        pos = append_str(buf, cap, pos, ".");
        if (cs < 10U && pos < cap) {
            buf[pos++] = '0';
        }
        pos = append_u64(buf, cap, pos, cs);
        pos = append_str(buf, cap, pos, " 0.00\n");
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_CPUINFO) {
        pos = append_str(buf, cap, pos, "architecture\t: riscv64\n");
        pos = append_str(buf, cap, pos, "isa\t\t: rv64imac_zicsr_zifencei\n");
        pos = append_str(buf, cap, pos, "mmu\t\t: sv39\n");
        pos = append_str(buf, cap, pos, "endian\t\t: little\n");
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_MEMINFO) {
        uint64_t active_vnodes = 0;
        uint64_t active_files = 0;
        uint64_t active_procs = 0;
        uint64_t active_pipes = 0;
        uint64_t active_socks = 0;

        for (size_t i = 0; i < MICROS_VFS_VNODE_CAPACITY; ++i) {
            active_vnodes += state->vnodes[i].state == MICROS_VFS_VNODE_ACTIVE ? 1U : 0U;
        }
        for (size_t i = 0; i < MICROS_VFS_OPEN_FILE_CAPACITY; ++i) {
            active_files += state->open_files[i].state == MICROS_VFS_OPEN_FILE_ACTIVE ? 1U : 0U;
        }
        for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            active_procs += state->processes[i].state == MICROS_VFS_PROCESS_ACTIVE ? 1U : 0U;
        }
        for (size_t i = 0; i < MICROS_VFS_PIPE_CAPACITY; ++i) {
            active_pipes += (state->pipes[i].reader_count != 0 || state->pipes[i].writer_count != 0) ? 1U : 0U;
        }
        for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
            active_socks += state->sockets[i].state != MICROS_VFS_SOCK_FREE ? 1U : 0U;
        }
        pos = append_str(buf, cap, pos, "VfsVnodesTotal:\t");
        pos = append_u64(buf, cap, pos, MICROS_VFS_VNODE_CAPACITY);
        pos = append_str(buf, cap, pos, "\nVfsVnodesActive:\t");
        pos = append_u64(buf, cap, pos, active_vnodes);
        pos = append_str(buf, cap, pos, "\nVfsOpenFilesActive:\t");
        pos = append_u64(buf, cap, pos, active_files);
        pos = append_str(buf, cap, pos, "\nVfsProcessesActive:\t");
        pos = append_u64(buf, cap, pos, active_procs);
        pos = append_str(buf, cap, pos, "\nVfsPipesActive:\t");
        pos = append_u64(buf, cap, pos, active_pipes);
        pos = append_str(buf, cap, pos, "\nVfsSocketsActive:\t");
        pos = append_u64(buf, cap, pos, active_socks);
        pos = append_str(buf, cap, pos, "\n");
        if (io != NULL && io->query_vm_stats != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.vm_stats, sizeof(vfs_net_snap_scratch.vm_stats));
            if (io->query_vm_stats(io->context, &vfs_net_snap_scratch.vm_stats)) {
                const struct micros_vm_stats_snapshot *v = &vfs_net_snap_scratch.vm_stats;

                pos = append_str(buf, cap, pos, "MemTotal:\t");
                pos = append_u64(buf, cap, pos, v->total_frames * 4U);
                pos = append_str(buf, cap, pos, " kB\nMemFree:\t");
                pos = append_u64(buf, cap, pos, v->free_frames * 4U);
                pos = append_str(buf, cap, pos, " kB\nMemWired:\t");
                pos = append_u64(buf, cap, pos, v->wired_frames * 4U);
                pos = append_str(buf, cap, pos, " kB\nMemDynamic:\t");
                pos = append_u64(buf, cap, pos, v->dynamic_wired_frames * 4U);
                pos = append_str(buf, cap, pos, " kB\nSwapTotal:\t");
                pos = append_u64(buf, cap, pos, v->swap_total_pages * 4U);
                pos = append_str(buf, cap, pos, " kB\nSwapFree:\t");
                uint64_t swap_free = v->swap_total_pages >= v->swap_used_pages
                    ? (v->swap_total_pages - v->swap_used_pages) : 0U;
                pos = append_u64(buf, cap, pos, swap_free * 4U);
                pos = append_str(buf, cap, pos, " kB\nMlocked:\t");
                pos = append_u64(buf, cap, pos, v->mlocked_pages * 4U);
                pos = append_str(buf, cap, pos, " kB\n");
            }
        }
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_SERVICES) {
        struct micros_vfs_control_plane_status cp;

        vfs_zero_bytes(&cp, sizeof(cp));
        if (io != NULL && io->query_control_plane != NULL) {
            (void)io->query_control_plane(io->context, &cp);
        }
        pos = append_str(buf, cap, pos, "ds ");
        pos = append_str(buf, cap, pos, cp.ds_online ? "online\n" : "offline\n");
        pos = append_str(buf, cap, pos, "sched ");
        if (cp.sched_online) {
            pos = append_str(buf, cap, pos, "online endpoint=");
            pos = append_hex32(buf, cap, pos, cp.sched_endpoint);
            pos = append_str(buf, cap, pos, " load_samples=");
            pos = append_u64(buf, cap, pos, cp.sched_load_samples);
            pos = append_str(buf, cap, pos, " load_runnable=");
            pos = append_u64(buf, cap, pos, cp.sched_load_runnable);
            pos = append_str(buf, cap, pos, "\n");
        } else {
            pos = append_str(buf, cap, pos, "offline\n");
        }
        pos = append_str(buf, cap, pos, "rs ");
        if (cp.rs_online) {
            pos = append_str(buf, cap, pos, "online endpoint=");
            pos = append_hex32(buf, cap, pos, cp.rs_endpoint);
            pos = append_str(buf, cap, pos, " managed=");
            pos = append_u64(buf, cap, pos, cp.rs_managed_count);
            pos = append_str(buf, cap, pos, "\n");
            if (cp.rs_services != NULL) {
                for (uint32_t i = 0; i < cp.rs_service_count; ++i) {
                    const struct micros_rs_service_info *si = &cp.rs_services[i];
                    const char *st_name = "unknown";
                    size_t llen = si->label_length;

                    if (llen == 0 || llen > MICROS_RS_LABEL_MAX_LENGTH) {
                        continue;
                    }
                    switch (si->state) {
                    case MICROS_RS_STATE_STARTING: st_name = "starting"; break;
                    case MICROS_RS_STATE_RUNNING: st_name = "running"; break;
                    case MICROS_RS_STATE_RESTARTING: st_name = "restarting"; break;
                    case MICROS_RS_STATE_STOPPED: st_name = "stopped"; break;
                    case MICROS_RS_STATE_FAILED: st_name = "failed"; break;
                    default: break;
                    }
                    pos = append_str(buf, cap, pos, "service ");
                    for (size_t k = 0; k < llen && pos < cap; ++k) {
                        buf[pos++] = si->label[k];
                    }
                    pos = append_str(buf, cap, pos, " state=");
                    pos = append_str(buf, cap, pos, st_name);
                    pos = append_str(buf, cap, pos, " endpoint=");
                    pos = append_hex32(buf, cap, pos, si->endpoint);
                    pos = append_str(buf, cap, pos, " instance=");
                    pos = append_u64(buf, cap, pos, si->instance_id);
                    pos = append_str(buf, cap, pos, " restarts=");
                    pos = append_u64(buf, cap, pos, si->restart_count);
                    pos = append_str(buf, cap, pos, "/");
                    pos = append_u64(buf, cap, pos, si->max_restarts);
                    pos = append_str(buf, cap, pos, "\n");
                }
            }
        } else {
            pos = append_str(buf, cap, pos, "offline\n");
        }
        return pos;
    }
    if (special == MICROS_VFS_VIRT_PROC_STAT) {
        return format_proc_stat(io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_VMSTAT) {
        return format_proc_vmstat(io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_PERF_STAT) {
        return format_proc_perf_stat(state, io, buf, cap);
    }
    if (
        special == MICROS_VFS_VIRT_PROC_NET_DEV
        || special == MICROS_VFS_VIRT_PROC_NET_TCP
        || special == MICROS_VFS_VIRT_PROC_NET_UDP
        || special == MICROS_VFS_VIRT_PROC_NET_ARP
        || special == MICROS_VFS_VIRT_PROC_NET_ROUTE
        || special == MICROS_VFS_VIRT_PROC_NET_FW
        || special == MICROS_VFS_VIRT_PROC_NET_CONNTRACK
        || special == MICROS_VFS_VIRT_PROC_NET_WG
        || special == MICROS_VFS_VIRT_PROC_NET_NETNS
        || special == MICROS_VFS_VIRT_PROC_NET_NAT
        || special == MICROS_VFS_VIRT_PROC_NET_BRIDGE
        || special == MICROS_VFS_VIRT_PROC_NET_ROUTE6
    ) {
        uint8_t caller_net = caller_slot < MICROS_VFS_PROCESS_CAPACITY
            ? state->container[caller_slot].net_ns : 0U;

        return format_proc_net(special, caller_net, io, buf, cap);
    }
    return 0;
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
            lookup_live_proc_by_endpoint(state, vp.proc_endpoint, NULL);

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
            || vp.special == MICROS_VFS_VIRT_PROC_PERF_CTL);

    if (is_ctl) {
        if (
            process->euid != 0U
            || vfs_process_is_chrooted(state, process_slot)
            || (flags & MICROS_VFS_OPEN_WRITE) == 0U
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
        if (vfs_perf_owner_is_active(state)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return;
        }
        vfs_perf_pending_owner = &state->open_files[open_file_slot];
        vfs_perf_pending_pos = 0U;
        vfs_perf_pending_len = 0U;
        vfs_perf_pending_batches = 0U;
        vfs_perf_pending_final = false;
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
            lookup_live_proc_by_endpoint(state, vp.proc_endpoint, NULL);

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
                || vp.special == MICROS_VFS_VIRT_PROC_PERF_CTL)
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
                lookup_live_proc_by_endpoint(state, vp.proc_endpoint, NULL);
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
            uint64_t self_pid = visible_pid_for_caller(state, process_slot, process_slot);
            size_t n = append_u64(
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
            action->transferred_count = (uint64_t)format_virtual_file(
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
            lookup_live_proc_by_endpoint(state, ep, NULL);

        if (target != NULL) {
            action->uid = target->euid;
            action->gid = target->egid;
        }
        return;
    }
    if (file->kind == MICROS_VFS_OBJECT_VIRTUAL && !vfs_virtual_open_file_is_dir(file)) {
        action->transferred_count = (uint64_t)format_virtual_file(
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
    uint64_t self_pid = visible_pid_for_caller(state, process_slot, process_slot);
    size_t len = append_u64(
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
            || file->special == MICROS_VFS_VIRT_PROC_NET_CTL)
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

        base = (int64_t)format_virtual_file(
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

static inline uint32_t csprng_rotl32(uint32_t v, unsigned n)
{
    return (v << n) | (v >> (32U - n));
}

static inline void csprng_qr(uint32_t x[16], size_t a, size_t b, size_t c, size_t d)
{
    x[a] += x[b]; x[d] = csprng_rotl32(x[d] ^ x[a], 16U);
    x[c] += x[d]; x[b] = csprng_rotl32(x[b] ^ x[c], 12U);
    x[a] += x[b]; x[d] = csprng_rotl32(x[d] ^ x[a], 8U);
    x[c] += x[d]; x[b] = csprng_rotl32(x[b] ^ x[c], 7U);
}

static void csprng_wipe(void *p, size_t n)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;

    for (size_t i = 0U; i < n; ++i) {
        vp[i] = 0U;
    }
}

static __attribute__((noinline)) void csprng_chacha20_block(
    const uint32_t key[8],
    uint32_t counter,
    const uint32_t nonce[3],
    uint8_t out[64]
)
{
    uint32_t init[16];
    uint32_t x[16];

    init[0] = UINT32_C(0x61707865);
    init[1] = UINT32_C(0x3320646e);
    init[2] = UINT32_C(0x79622d32);
    init[3] = UINT32_C(0x6b206574);
    for (size_t i = 0U; i < 8U; ++i) {
        init[4U + i] = key[i];
    }
    init[12] = counter;
    init[13] = nonce[0];
    init[14] = nonce[1];
    init[15] = nonce[2];
    for (size_t i = 0U; i < 16U; ++i) {
        x[i] = init[i];
    }
    for (size_t r = 0U; r < 10U; ++r) {
        csprng_qr(x, 0, 4, 8, 12);
        csprng_qr(x, 1, 5, 9, 13);
        csprng_qr(x, 2, 6, 10, 14);
        csprng_qr(x, 3, 7, 11, 15);
        csprng_qr(x, 0, 5, 10, 15);
        csprng_qr(x, 1, 6, 11, 12);
        csprng_qr(x, 2, 7, 8, 13);
        csprng_qr(x, 3, 4, 9, 14);
    }
    for (size_t i = 0U; i < 16U; ++i) {
        uint32_t w = x[i] + init[i];

        out[i * 4U + 0U] = (uint8_t)(w & 0xffU);
        out[i * 4U + 1U] = (uint8_t)((w >> 8) & 0xffU);
        out[i * 4U + 2U] = (uint8_t)((w >> 16) & 0xffU);
        out[i * 4U + 3U] = (uint8_t)((w >> 24) & 0xffU);
    }
    csprng_wipe(x, sizeof(x));
    csprng_wipe(init, sizeof(init));
}

static void csprng_load_key_le(uint32_t key[8], const uint8_t bytes[32])
{
    for (size_t i = 0U; i < 8U; ++i) {
        key[i] = (uint32_t)bytes[i * 4U + 0U]
            | ((uint32_t)bytes[i * 4U + 1U] << 8)
            | ((uint32_t)bytes[i * 4U + 2U] << 16)
            | ((uint32_t)bytes[i * 4U + 3U] << 24);
    }
}

static __attribute__((noinline)) void csprng_seed_if_needed(
    struct micros_vfs_state *state,
    uint64_t ticks,
    const struct micros_vfs_io *io
)
{
    if (state->csprng_seeded) {
        return;
    }
    uint8_t block[64];
    uint8_t hw_seed[32];
    uint32_t nonce[3];

    state->csprng_key[0] = UINT32_C(0x9e3779b9) ^ (uint32_t)state->self_endpoint;
    state->csprng_key[1] = UINT32_C(0x7f4a7c15) ^ (uint32_t)(ticks & UINT32_C(0xffffffff));
    state->csprng_key[2] = UINT32_C(0xbf58476d) ^ (uint32_t)(ticks >> 32);
    state->csprng_key[3] = UINT32_C(0x1ce4e5b9) ^ (uint32_t)state->next_tty_request_id;
    state->csprng_key[4] = UINT32_C(0x94d049bb) ^ (uint32_t)(state->next_tty_request_id >> 32);
    state->csprng_key[5] = UINT32_C(0x133111eb) ^ (uint32_t)state->pm_endpoint;
    state->csprng_key[6] = UINT32_C(0x6a09e667) ^ (uint32_t)state->ramfs_endpoint;
    state->csprng_key[7] = UINT32_C(0xbb67ae85) ^ (uint32_t)state->tty_endpoint;
    if (io != NULL && io->read_hw_entropy != NULL && !state->csprng_hw_unavailable) {
        if (io->read_hw_entropy(io->context, hw_seed, sizeof(hw_seed))) {
            for (size_t i = 0U; i < sizeof(hw_seed); ++i) {
                state->csprng_key[i >> 2] ^= ((uint32_t)hw_seed[i] << ((i & 3U) * 8U));
            }
            csprng_wipe(hw_seed, sizeof(hw_seed));
            state->csprng_hw_seeded = true;
        } else {
            state->csprng_hw_unavailable = true;
        }
    }
    nonce[0] = (uint32_t)(ticks & UINT32_C(0xffffffff));
    nonce[1] = (uint32_t)(ticks >> 32);
    nonce[2] = (uint32_t)state->self_endpoint;
    csprng_chacha20_block(state->csprng_key, 0U, nonce, block);
    csprng_load_key_le(state->csprng_key, block);
    csprng_wipe(block, sizeof(block));
    state->csprng_seeded = true;
}

static __attribute__((noinline)) void csprng_mix_entropy(
    struct micros_vfs_state *state,
    const uint8_t *data,
    size_t len,
    uint64_t ticks,
    const struct micros_vfs_io *io
)
{
    uint8_t block[64];
    uint32_t nonce[3];

    csprng_seed_if_needed(state, ticks, io);
    size_t off = 0U;

    while (off < len) {
        size_t take = len - off;

        if (take > 32U) {
            take = 32U;
        }
        for (size_t i = 0U; i < take; ++i) {
            state->csprng_key[i >> 2] ^= ((uint32_t)data[off + i] << ((i & 3U) * 8U));
        }
        ++state->csprng_counter;
        nonce[0] = (uint32_t)(state->csprng_counter & UINT32_C(0xffffffff));
        nonce[1] = (uint32_t)(state->csprng_counter >> 32);
        nonce[2] = (uint32_t)(ticks ^ (ticks >> 32));
        csprng_chacha20_block(state->csprng_key, 0U, nonce, block);
        csprng_load_key_le(state->csprng_key, block);
        off += take;
    }
    csprng_wipe(block, sizeof(block));
}

static __attribute__((noinline)) void csprng_fill_bytes(
    struct micros_vfs_state *state,
    uint64_t ticks,
    uint64_t pid,
    const struct micros_vfs_io *io,
    bool prefer_hw_reseed,
    uint8_t *out,
    size_t len
)
{
    uint8_t block[64];
    uint32_t nonce[3];
    uint32_t gen_key[8];

    csprng_seed_if_needed(state, ticks, io);
    if (io != NULL && io->read_hw_entropy != NULL && !state->csprng_hw_unavailable) {
        ++state->csprng_hw_reseed_ctr;
        if (prefer_hw_reseed || state->csprng_hw_reseed_ctr >= 64U) {
            uint8_t hw_mix[16];

            state->csprng_hw_reseed_ctr = 0U;
            if (io->read_hw_entropy(io->context, hw_mix, sizeof(hw_mix))) {
                csprng_mix_entropy(state, hw_mix, sizeof(hw_mix), ticks, io);
                csprng_wipe(hw_mix, sizeof(hw_mix));
                state->csprng_hw_seeded = true;
            } else {
                state->csprng_hw_unavailable = true;
            }
        }
    }
    ++state->csprng_counter;
    nonce[0] = (uint32_t)(state->csprng_counter & UINT32_C(0xffffffff));
    nonce[1] = (uint32_t)(state->csprng_counter >> 32);
    nonce[2] = (uint32_t)(ticks ^ (ticks >> 32) ^ (pid << 16) ^ state->next_tty_request_id);

    /* Fast-key-erasure: block 0 immediately rekeys state->csprng_key for forward secrecy,
     * while bytes [32..63] provide the first 32 output bytes and block 1..N use gen_key. */
    for (size_t i = 0U; i < 8U; ++i) {
        gen_key[i] = state->csprng_key[i];
    }
    csprng_chacha20_block(gen_key, 0U, nonce, block);
    csprng_load_key_le(state->csprng_key, block);

    size_t pos = 0U;
    size_t first = len < 32U ? len : 32U;

    for (size_t i = 0U; i < first; ++i) {
        out[pos++] = block[32U + i];
    }
    uint32_t ctr = 1U;

    while (pos < len) {
        csprng_chacha20_block(gen_key, ctr++, nonce, block);
        size_t take = len - pos;

        if (take > 64U) {
            take = 64U;
        }
        for (size_t i = 0U; i < take; ++i) {
            out[pos++] = block[i];
        }
    }
    csprng_wipe(gen_key, sizeof(gen_key));
    csprng_wipe(block, sizeof(block));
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
        if (lookup_live_proc_by_endpoint(state, file->proc_endpoint, NULL) == NULL) {
            return false;
        }
        if (index == 0) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_DIR, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
            *name_len_out = append_str(name_out, 24, 0, ".");
            return true;
        }
        if (index == 1) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000010);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
            *name_len_out = append_str(name_out, 24, 0, "..");
            return true;
        }
        if (index == 2) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_STATUS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = append_str(name_out, 24, 0, "status");
            return true;
        }
        if (index == 3) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_LIMITS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = append_str(name_out, 24, 0, "limits");
            return true;
        }
        if (index == 4) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_MAPS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0400);
            *name_len_out = append_str(name_out, 24, 0, "maps");
            return true;
        }
        if (index == 5) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_NS, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = append_str(name_out, 24, 0, "ns");
            return true;
        }
        if (index == 6) {
            *ino_out = virtual_inode(
                MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_CGROUP, 0, file->proc_endpoint
            );
            *mode_out = MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
            *name_len_out = append_str(name_out, 24, 0, "cgroup");
            return true;
        }
        return false;
    }
    if (file->special == MICROS_VFS_VIRT_DEV_DIR) {
        size_t static_n = sizeof(dev_entries) / sizeof(dev_entries[0]);

        if (index < static_n) {
            *ino_out = index == 1 ? root_ino : (index == 9 ? ptmx_ino : dev_entries[index].ino);
            *mode_out = dev_entries[index].mode;
            *name_len_out = append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, dev_entries[index].name);
            return true;
        }
        size_t seen = static_n;

        for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
            if (state->loops[i].in_use != 0U) {
                if (seen == index) {
                    *ino_out = UINT64_C(0x00001100) + (uint64_t)i;
                    *mode_out = MICROS_VFS_MODE_BLOCK | UINT32_C(0600);
                    size_t p = append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, "loop");
                    *name_len_out = append_u64(name_out, MICROS_VFS_BLK_NAME_MAX, p, (uint64_t)i);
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
                    *name_len_out = append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, pname);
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
            *name_len_out = append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, ".");
            return true;
        }
        if (index == 1) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000001);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            *name_len_out = append_str(name_out, MICROS_VFS_BLK_NAME_MAX, 0, "..");
            return true;
        }
        size_t seen = 2U;

        for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
            if (state->crypts[i].in_use != 0U) {
                if (seen == index) {
                    *ino_out = UINT64_C(0x00001200) + (uint64_t)i;
                    *mode_out = MICROS_VFS_MODE_BLOCK | UINT32_C(0600);
                    *name_len_out = append_str(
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
            *name_len_out = append_str(name_out, 24, 0, ".");
            return true;
        }
        if (index == 1) {
            *ino_out = (UINT64_C(1) << 32) | UINT64_C(0x7f000001);
            *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            *name_len_out = append_str(name_out, 24, 0, "..");
            return true;
        }
        size_t seen = 2;

        for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY; ++i) {
            if (state->ptys[i].master_open && state->ptys[i].granted) {
                if (seen == index) {
                    *ino_out = (uint64_t)(i + 1U) + MICROS_VFS_PIPE_CAPACITY + 1U;
                    *mode_out = MICROS_VFS_MODE_CHAR | UINT32_C(0620);
                    *name_len_out = append_u64(name_out, 24, 0, (uint64_t)i);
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
        *name_len_out = append_str(name_out, 24, 0, proc_net_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_PERF_DIR) {
        if (index >= sizeof(proc_perf_static) / sizeof(proc_perf_static[0])) {
            return false;
        }
        *ino_out = proc_perf_static[index].ino;
        *mode_out = proc_perf_static[index].mode;
        *name_len_out = append_str(name_out, 24, 0, proc_perf_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_SYS_DIR) {
        if (index >= sizeof(proc_sys_static) / sizeof(proc_sys_static[0])) {
            return false;
        }
        *ino_out = proc_sys_static[index].ino;
        *mode_out = proc_sys_static[index].mode;
        *name_len_out = append_str(name_out, 24, 0, proc_sys_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR) {
        if (index >= sizeof(proc_sys_kernel_static) / sizeof(proc_sys_kernel_static[0])) {
            return false;
        }
        *ino_out = proc_sys_kernel_static[index].ino;
        *mode_out = proc_sys_kernel_static[index].mode;
        *name_len_out = append_str(name_out, 24, 0, proc_sys_kernel_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_SYS_VM_DIR) {
        if (index >= sizeof(proc_sys_vm_static) / sizeof(proc_sys_vm_static[0])) {
            return false;
        }
        *ino_out = proc_sys_vm_static[index].ino;
        *mode_out = proc_sys_vm_static[index].mode;
        *name_len_out = append_str(name_out, 24, 0, proc_sys_vm_static[index].name);
        return true;
    }
    if (file->special == MICROS_VFS_VIRT_PROC_DIR) {
        size_t static_n = sizeof(proc_static) / sizeof(proc_static[0]);

        if (index < static_n) {
            *ino_out = index == 1 ? root_ino : proc_static[index].ino;
            *mode_out = proc_static[index].mode;
            *name_len_out = append_str(name_out, 24, 0, proc_static[index].name);
            return true;
        }
        size_t seen = static_n;

        for (size_t s = 0; s < MICROS_VFS_PROCESS_CAPACITY; ++s) {
            uint64_t vis_pid = visible_pid_for_caller(state, caller_slot, s);

            if (vis_pid != 0U) {
                if (seen == index) {
                    *ino_out = virtual_inode(
                        MICROS_VFS_OBJECT_VIRTUAL, MICROS_VFS_VIRT_SUB_PID_DIR,
                        0, state->processes[s].endpoint
                    );
                    *mode_out = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0555);
                    *name_len_out = append_u64(name_out, 24, 0, vis_pid);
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
    len = format_virtual_file(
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

static enum micros_vfs_core_error handle_chardev_write(
    struct micros_vfs_state *state,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    if (open_file->special == MICROS_VFS_DEV_FULL) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (open_file->special == MICROS_VFS_DEV_URANDOM || open_file->special == MICROS_VFS_DEV_RANDOM) {
        uint8_t mix[64];
        uint64_t ticks = query_monotonic_ticks(io);
        size_t done = 0U;

        if (io == NULL || io->client_copy == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        while (done < (size_t)request->count) {
            size_t take = (size_t)request->count - done;

            if (take > sizeof(mix)) {
                take = sizeof(mix);
            }
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
                request->source, request->grant, request->grant_offset + done, mix, take
            );

            if (cr == MICROS_VFS_CLIENT_INVARIANT) {
                csprng_wipe(mix, sizeof(mix));
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                csprng_wipe(mix, sizeof(mix));
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            csprng_mix_entropy(state, mix, take, ticks, io);
            done += take;
        }
        csprng_wipe(mix, sizeof(mix));
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = request->count;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_chardev_read(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    if (open_file->special == MICROS_VFS_DEV_NULL) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->transferred_count = 0;
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    bool is_rand = (open_file->special == MICROS_VFS_DEV_URANDOM
                    || open_file->special == MICROS_VFS_DEV_RANDOM);
    uint64_t ticks = is_rand ? query_monotonic_ticks(io) : 0U;
    uint64_t pid = state->processes[process_slot].semantic_pid;
    uint8_t chunk[VFS_VIRTUAL_CHUNK_CAP];
    size_t done = 0;

    if (!is_rand) {
        vfs_zero_bytes(chunk, sizeof(chunk));
    }
    while (done < (size_t)request->count) {
        size_t step = (size_t)request->count - done;

        if (step > sizeof(chunk)) {
            step = sizeof(chunk);
        }
        if (is_rand) {
            csprng_fill_bytes(
                state, ticks, pid, io,
                open_file->special == MICROS_VFS_DEV_RANDOM && done == 0U,
                chunk, step
            );
        }
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
            request->source, request->grant, request->grant_offset + done, chunk, step
        );

        if (is_rand) {
            csprng_wipe(chunk, step);
        }

        if (cr == MICROS_VFS_CLIENT_INVARIANT) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        done += step;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = (uint64_t)done;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_proc_net_ctl_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    char cmd_buf[256];

    if (state->processes[process_slot].euid != 0U) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(cmd_buf)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_READ, &result) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)cmd_buf, (size_t)request->count
    );

    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_net_ctl_parse(cmd_buf, (size_t)request->count, &vfs_net_snap_scratch.cfg)) {
        for (volatile size_t zi = 0U; zi < sizeof(cmd_buf); ++zi) {
            ((volatile uint8_t *)cmd_buf)[zi] = 0U;
        }
        for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
            ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    for (volatile size_t zi = 0U; zi < sizeof(cmd_buf); ++zi) {
        ((volatile uint8_t *)cmd_buf)[zi] = 0U;
    }
    vfs_net_snap_scratch.cfg.caller_net_ns = state->container[process_slot].net_ns;
    if (
        vfs_net_snap_scratch.cfg.cmd == MICROS_NET_CFG_INJECT_FAULT
        && (vfs_process_is_chrooted(state, process_slot)
            || state->container[process_slot].net_ns != 0U
            || state->container[process_slot].pid_ns != 0U
            || state->container[process_slot].mnt_ns != 0U)
    ) {
        for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
            ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io->net_config == NULL) {
        for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
            ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    enum micros_vfs_result nr = io->net_config(io->context, &vfs_net_snap_scratch.cfg, NULL);

    for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
        ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
    }
    vfs_prepare_result(request, nr, action);
    if (nr == MICROS_VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return MICROS_VFS_CORE_OK;
}

static size_t format_perf_sample_batch(
    const struct micros_vfs_state *state,
    const struct micros_perf_sample_batch *batch,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    uint32_t cnt = batch->count <= MICROS_PERF_DRAIN_MAX
        ? batch->count : MICROS_PERF_DRAIN_MAX;

    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct micros_perf_sample *s = &batch->samples[i];
        size_t row_start = pos;
        uint64_t pid = 0U;
        const char *mode_s = "K";

        if (s->endpoint != MICROS_ENDPOINT_NONE) {
            const struct micros_vfs_process_record *pr =
                lookup_live_proc_by_endpoint(state, s->endpoint, NULL);

            if (pr != NULL) {
                pid = pr->semantic_pid;
            }
        }
        if ((s->flags & MICROS_PERF_SAMPLE_USER) != 0U) {
            mode_s = "U";
        } else if ((s->flags & MICROS_PERF_SAMPLE_IDLE) != 0U) {
            mode_s = "I";
        }
        pos = append_u64(buf, cap, pos, s->seq);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, s->timestamp_ns);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, pid);
        pos = append_str(buf, cap, pos, " ");
        pos = append_hex32(buf, cap, pos, s->endpoint);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, s->hart_id);
        pos = append_str(buf, cap, pos, " ");
        pos = append_u64(buf, cap, pos, s->thread_slot);
        pos = append_str(buf, cap, pos, " ");
        pos = append_str(buf, cap, pos, mode_s);
        pos = append_str(buf, cap, pos, " ");
        pos = append_hex64(buf, cap, pos, s->pc);
        pos = append_str(buf, cap, pos, " ");
        pos = append_hex64(buf, cap, pos, s->ra);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static enum micros_vfs_core_error handle_proc_perf_samples_read(
    const struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;

    if (
        state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_validate_application_range(
            request, io, MICROS_GRANT_PERMISSION_WRITE, &result
        ) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->count == 0U || (open_file->virt_flags & MICROS_VFS_VIRT_FLAG_EOF) != 0U) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->transferred_count = 0U;
        action->position = open_file->position;
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_perf_pending_owner != open_file) {
        vfs_perf_pending_owner = open_file;
        vfs_perf_pending_pos = 0U;
        vfs_perf_pending_len = 0U;
        vfs_perf_pending_batches = 0U;
        vfs_perf_pending_final = false;
    }
    if (vfs_perf_pending_pos >= vfs_perf_pending_len) {
        const uint32_t max_batches =
            (MICROS_PERF_SAMPLE_RING_CAPACITY / MICROS_PERF_DRAIN_MAX) + 1U;

        if (vfs_perf_pending_final || vfs_perf_pending_batches >= max_batches) {
            open_file->virt_flags |= MICROS_VFS_VIRT_FLAG_EOF;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            action->position = open_file->position;
            return MICROS_VFS_CORE_OK;
        }
        bool ok = false;

        vfs_zero_bytes(&vfs_net_snap_scratch.perf_batch, sizeof(vfs_net_snap_scratch.perf_batch));
        if (io != NULL && io->drain_perf_samples != NULL) {
            ok = io->drain_perf_samples(
                io->context, MICROS_PERF_DRAIN_MAX, &vfs_net_snap_scratch.perf_batch
            );
        }
        if (!ok || vfs_net_snap_scratch.perf_batch.count == 0U) {
            vfs_perf_pending_final = true;
            open_file->virt_flags |= MICROS_VFS_VIRT_FLAG_EOF;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            action->position = open_file->position;
            return MICROS_VFS_CORE_OK;
        }
        vfs_perf_pending_len = format_perf_sample_batch(
            state, &vfs_net_snap_scratch.perf_batch,
            vfs_perf_pending_buf, sizeof(vfs_perf_pending_buf)
        );
        vfs_perf_pending_pos = 0U;
        ++vfs_perf_pending_batches;
        vfs_perf_pending_final = (vfs_net_snap_scratch.perf_batch.remaining == 0U);
        if (vfs_perf_pending_len == 0U) {
            open_file->virt_flags |= MICROS_VFS_VIRT_FLAG_EOF;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            action->position = open_file->position;
            return MICROS_VFS_CORE_OK;
        }
    }

    size_t avail = vfs_perf_pending_len - vfs_perf_pending_pos;
    size_t copied = (size_t)request->count < avail ? (size_t)request->count : avail;

    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context,
        MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        (uint8_t *)(vfs_perf_pending_buf + vfs_perf_pending_pos),
        copied
    );

    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_perf_pending_pos += copied;
    open_file->position += (uint64_t)copied;
    if (vfs_perf_pending_pos >= vfs_perf_pending_len && vfs_perf_pending_final) {
        open_file->virt_flags |= MICROS_VFS_VIRT_FLAG_EOF;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = (uint64_t)copied;
    action->position = open_file->position;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_proc_perf_ctl_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    char cmd_buf[256];
    uint64_t target_pid = 0U;

    if (
        state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(cmd_buf)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_READ, &result) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)cmd_buf, (size_t)request->count
    );

    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_perf_ctl_parse(cmd_buf, (size_t)request->count, &vfs_net_snap_scratch.perf_ctl, &target_pid)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_net_snap_scratch.perf_ctl.op == MICROS_PERF_CTL_INJECT_FAULT
        && (state->container[process_slot].pid_ns != 0U
            || state->container[process_slot].net_ns != 0U
            || state->container[process_slot].mnt_ns != 0U)
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_net_snap_scratch.perf_ctl.op == MICROS_PERF_CTL_START && target_pid != 0U) {
        micros_endpoint_t target_ep = MICROS_ENDPOINT_NONE;

        if (!find_process_by_pid(state, process_slot, target_pid, &target_ep)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_net_snap_scratch.perf_ctl.target_endpoint = target_ep;
    }
    if (io->perf_control == NULL) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    enum micros_vfs_result pr = io->perf_control(io->context, &vfs_net_snap_scratch.perf_ctl);

    if (pr == MICROS_VFS_RESULT_OK && vfs_net_snap_scratch.perf_ctl.op == MICROS_PERF_CTL_RESET) {
        if (vfs_perf_owner_is_active(state)) {
            if (vfs_perf_pending_pos > 0U && vfs_perf_pending_pos < vfs_perf_pending_len) {
                vfs_perf_pending_owner->virt_flags |= MICROS_VFS_VIRT_FLAG_EOF;
                vfs_perf_pending_final = true;
            } else {
                vfs_perf_pending_batches = 0U;
                vfs_perf_pending_final = false;
            }
            vfs_perf_pending_pos = 0U;
            vfs_perf_pending_len = 0U;
        } else {
            vfs_perf_pending_owner = NULL;
            vfs_perf_pending_pos = 0U;
            vfs_perf_pending_len = 0U;
            vfs_perf_pending_batches = 0U;
            vfs_perf_pending_final = false;
        }
    }
    vfs_prepare_result(request, pr, action);
    if (pr == MICROS_VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_proc_sys_aslr_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    char buf[64];
    size_t start = 0U;
    size_t end;
    uint32_t mode;
    uint32_t out_mode = 0U;

    if (state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(buf)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_READ, &result)
        != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)buf, request->count
    );

    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    end = request->count;
    while (start < end && (buf[start] == ' ' || buf[start] == '\t'
                           || buf[start] == '\r' || buf[start] == '\n')) {
        ++start;
    }
    while (end > start && (buf[end - 1U] == ' ' || buf[end - 1U] == '\t'
                           || buf[end - 1U] == '\r' || buf[end - 1U] == '\n')) {
        --end;
    }
    if (end - start != 1U || buf[start] < '0' || buf[start] > '2') {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    mode = (uint32_t)(buf[start] - '0');
    if (io->vm_aslr_ctl == NULL) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    result = io->vm_aslr_ctl(io->context, MICROS_VM_ASLR_CTL_SET, mode, &out_mode);
    vfs_prepare_result(request, result, action);
    if (result == MICROS_VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_proc_sys_vm_reclaim_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    char buf[32];
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    size_t start = 0U;
    size_t end = 0U;
    uint64_t val = 0U;
    uint32_t out_val = 0U;

    if (state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(buf)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_READ, &result)
        != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)buf, request->count
    );
    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    end = request->count;
    while (start < end && (buf[start] == ' ' || buf[start] == '\t'
                           || buf[start] == '\r' || buf[start] == '\n')) {
        ++start;
    }
    while (end > start && (buf[end - 1U] == ' ' || buf[end - 1U] == '\t'
                           || buf[end - 1U] == '\r' || buf[end - 1U] == '\n')) {
        --end;
    }
    if (start >= end) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    for (size_t i = start; i < end; ++i) {
        if (buf[i] < '0' || buf[i] > '9') {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        val = val * 10U + (uint64_t)(buf[i] - '0');
        if (val > 65535U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    if (io->vm_swap_ctl == NULL) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    result = io->vm_swap_ctl(io->context, MICROS_VM_SWAP_CTL_SET_LIMIT, NULL, (uint32_t)val, &out_val);
    vfs_prepare_result(request, result, action);
    if (result == MICROS_VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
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
                return handle_proc_net_ctl_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_PERF_CTL
            ) {
                return handle_proc_perf_ctl_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_SYS_ASLR
            ) {
                if ((open_file->access & MICROS_VFS_ACCESS_WRITE) == 0U) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                    return MICROS_VFS_CORE_OK;
                }
                return handle_proc_sys_aslr_write(state, process_slot, request, io, action);
            }
            if (
                open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
                && open_file->special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM
            ) {
                if ((open_file->access & MICROS_VFS_ACCESS_WRITE) == 0U) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                    return MICROS_VFS_CORE_OK;
                }
                return handle_proc_sys_vm_reclaim_write(state, process_slot, request, io, action);
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (
            open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && open_file->special == MICROS_VFS_VIRT_PROC_PERF_SAMPLES
        ) {
            return handle_proc_perf_samples_read(
                state, process_slot, open_file, request, io, action
            );
        }
        if (
            open_file->virt_subkind == MICROS_VFS_VIRT_SUB_NONE
            && (open_file->special == MICROS_VFS_VIRT_PROC_PERF_CTL
                || open_file->special == MICROS_VFS_VIRT_PROC_NET_CTL
                || ((open_file->special == MICROS_VFS_VIRT_PROC_SYS_ASLR
                     || open_file->special == MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM)
                    && (open_file->access & MICROS_VFS_ACCESS_READ) == 0U))
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        if (open_file->virt_subkind == MICROS_VFS_VIRT_SUB_PID_MAPS) {
            const struct micros_vfs_process_record *target =
                lookup_live_proc_by_endpoint(state, open_file->proc_endpoint, NULL);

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
        return handle_chardev_write(state, open_file, request, io, action);
    }
    return handle_chardev_read(state, process_slot, open_file, request, io, action);
}
