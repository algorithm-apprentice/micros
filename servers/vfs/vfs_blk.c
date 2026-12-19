#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

/* Static BSS scratch buffers keep VFS's 4 KiB service stack frame small.
 * vfs_blk_grant_page is a dedicated page-aligned transfer buffer so block I/O
 * grants to root MFS never alias or collide with state->backend_page when a
 * secondary MFS_BLK mount serves read/write/getdents calls. */
static _Alignas(MICROS_BLK_CRYPT_BLOCK_SIZE) uint8_t vfs_blk_grant_page[MICROS_BLK_CRYPT_BLOCK_SIZE];
static uint8_t vfs_blk_ct_buf[MICROS_BLK_CRYPT_BLOCK_SIZE];
static uint8_t vfs_blk_tag_buf[MICROS_BLK_CRYPT_BLOCK_SIZE];
static uint8_t vfs_blk_io_buf[MICROS_BLK_CRYPT_BLOCK_SIZE];
static uint8_t vfs_blk_sec_buf[MICROS_BLK_CRYPT_BLOCK_SIZE];
static uint8_t vfs_blk_user_buf[MICROS_VFS_TRANSFER_MAX];
static uint64_t vfs_vdisk_reads[MICROS_VFS_VDISK_CAPACITY];
static uint64_t vfs_vdisk_writes[MICROS_VFS_VDISK_CAPACITY];
static struct micros_blkctl_wire vfs_blk_wire_scratch;
static struct micros_blk_crypt_header vfs_blk_hdr_scratch;
static struct micros_vfs_ramfs_request vfs_blk_ramfs_req;
static struct micros_vfs_ramfs_response vfs_blk_ramfs_resp;
static struct micros_blk_crypt_tag_entry vfs_blk_tag_prev;
static struct micros_blk_crypt_tag_entry vfs_blk_tag_next;
static char vfs_blk_saved_path[MICROS_VFS_BLK_PATH_MAX];
static char vfs_blk_saved_name[MICROS_VFS_BLK_NAME_MAX];

static bool blk_str_eq(const char *a, const char *b)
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

static size_t blk_str_len(const char *s, size_t cap)
{
    size_t n = 0U;

    while (n < cap && s[n] != '\0') {
        ++n;
    }
    return n;
}

static void blk_copy_str(char *dst, size_t cap, const char *src)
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

static size_t blk_append_str(char *buf, size_t cap, size_t pos, const char *s)
{
    while (*s != '\0' && pos < cap) {
        buf[pos++] = *s++;
    }
    return pos;
}

static size_t blk_append_u64(char *buf, size_t cap, size_t pos, uint64_t val)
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

static bool blk_wire_str_valid(const char *s, uint32_t len, size_t cap)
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

static bool blk_mapper_name_is_valid(const char *name, uint32_t len)
{
    if (len == 0U || len >= MICROS_VFS_BLK_NAME_MAX) {
        return false;
    }
    if ((len == 1U && name[0] == '.') || (len == 2U && name[0] == '.' && name[1] == '.')) {
        return false;
    }
    for (uint32_t i = 0U; i < len; ++i) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z')
            || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9')
            || c == '_' || c == '-' || c == '.';

        if (!ok) {
            return false;
        }
    }
    return true;
}

bool vfs_blk_open_file_is_blkdev(const struct micros_vfs_open_file *file)
{
    return file != NULL
        && file->kind == MICROS_VFS_OBJECT_VIRTUAL
        && (file->virt_subkind == MICROS_VFS_VIRT_SUB_LOOP
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_CRYPT
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_VDISK
            || file->virt_subkind == MICROS_VFS_VIRT_SUB_PART);
}

static bool blk_parent_has_busy_parts(
    const struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind parent_kind,
    uint8_t parent_slot
)
{
    for (uint8_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
        const struct micros_vfs_part_dev *p = &state->parts[i];

        if (p->in_use != 0U && p->parent_kind == (uint8_t)parent_kind && p->parent_slot == parent_slot
            && (p->mounted != 0U || p->open_refs > 0U)) {
            return true;
        }
    }
    return false;
}

static void blk_clear_child_parts(
    struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind parent_kind,
    uint8_t parent_slot
)
{
    for (uint8_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
        if (state->parts[i].in_use != 0U
            && state->parts[i].parent_kind == (uint8_t)parent_kind
            && state->parts[i].parent_slot == parent_slot) {
            vfs_zero_bytes(&state->parts[i], sizeof(state->parts[i]));
        }
    }
}

struct blk_part_scan_ctx {
    struct micros_vfs_state *state;
    const struct micros_vfs_io *io;
    enum micros_vfs_blk_dev_kind kind;
    uint8_t slot;
};

static bool blk_part_scan_read_sec(void *raw_ctx, uint64_t lba, uint8_t out[512])
{
    struct blk_part_scan_ctx *c = raw_ctx;

    return vfs_blk_read_sectors(c->state, c->io, c->kind, c->slot, lba, 1U, out)
        == MICROS_VFS_RESULT_OK;
}

static void blk_scan_partitions(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind parent_kind,
    uint8_t parent_slot
)
{
    uint64_t total_bytes = vfs_blk_dev_size_bytes_ex(state, parent_kind, parent_slot);
    uint64_t total_sectors = total_bytes / MICROS_BLK_SECTOR_SIZE;
    struct blk_part_scan_ctx sctx = {
        .state = state,
        .io = io,
        .kind = parent_kind,
        .slot = parent_slot,
    };
    struct micros_blk_part_table tbl;

    blk_clear_child_parts(state, parent_kind, parent_slot);
    if (total_sectors < 2U) {
        return;
    }
    if (!micros_blk_part_scan(total_sectors, blk_part_scan_read_sec, &sctx, &tbl)) {
        return;
    }
    if (tbl.scheme == MICROS_BLK_PART_NONE || tbl.count == 0U) {
        return;
    }
    for (uint32_t e = 0U; e < tbl.count && e < MICROS_BLK_PART_MAX; ++e) {
        uint8_t pslot = MICROS_VFS_PART_CAPACITY;

        for (uint8_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
            if (state->parts[i].in_use == 0U) {
                pslot = i;
                break;
            }
        }
        if (pslot >= MICROS_VFS_PART_CAPACITY) {
            break;
        }
        struct micros_vfs_part_dev *pd = &state->parts[pslot];
        vfs_zero_bytes(pd, sizeof(*pd));
        pd->in_use = 1U;
        pd->parent_kind = (uint8_t)parent_kind;
        pd->parent_slot = parent_slot;
        pd->part_number = tbl.entries[e].part_number;
        pd->mbr_type = tbl.entries[e].mbr_type;
        pd->scheme = (uint8_t)tbl.scheme;
        pd->start_lba = tbl.entries[e].start_lba;
        pd->sector_count = tbl.entries[e].sector_count;
    }
}

void vfs_blk_probe_virtio_disks(struct micros_vfs_state *state, const struct micros_vfs_io *io)
{
    if (state == NULL) {
        return;
    }
    vfs_zero_bytes(state->vdisks, sizeof(state->vdisks));
    vfs_zero_bytes(state->parts, sizeof(state->parts));
    vfs_zero_bytes(vfs_vdisk_reads, sizeof(vfs_vdisk_reads));
    vfs_zero_bytes(vfs_vdisk_writes, sizeof(vfs_vdisk_writes));
    if (io == NULL || io->blk_info == NULL) {
        return;
    }
    for (uint32_t idx = 0U; idx < MICROS_VFS_VDISK_CAPACITY; ++idx) {
        struct micros_platform_blk_info info;

        vfs_zero_bytes(&info, sizeof(info));
        if (!io->blk_info(io->context, idx, &info)) {
            break;
        }
        if (info.version != MICROS_PLATFORM_BLK_INFO_VERSION
            || info.sector_size != MICROS_BLK_SECTOR_SIZE
            || info.capacity_sectors == 0U) {
            continue;
        }
        struct micros_vfs_vdisk_dev *vd = &state->vdisks[idx];
        uint8_t base_letter = (info.flags & MICROS_PLATFORM_BLK_FLAG_PRIMARY_PRESENT) != 0U
            ? (uint8_t)'b'
            : (uint8_t)'a';

        vfs_zero_bytes(vd, sizeof(*vd));
        vd->in_use = 1U;
        vd->readonly = (info.flags & MICROS_PLATFORM_BLK_FLAG_READ_ONLY) != 0U ? 1U : 0U;
        vd->name_letter = (uint8_t)(base_letter + idx);
        vd->device_index = idx;
        vd->slot_index = info.slot_index;
        vd->capacity_sectors = info.capacity_sectors;
        blk_scan_partitions(state, io, MICROS_VFS_BLK_DEV_VDISK, (uint8_t)idx);
    }
}

void vfs_blk_format_part_name(
    const struct micros_vfs_state *state,
    uint8_t part_slot,
    char *out,
    size_t cap
)
{
    size_t pos = 0U;

    if (out == NULL || cap == 0U) {
        return;
    }
    out[0] = '\0';
    if (state == NULL || part_slot >= MICROS_VFS_PART_CAPACITY || state->parts[part_slot].in_use == 0U) {
        return;
    }
    const struct micros_vfs_part_dev *pd = &state->parts[part_slot];
    if (pd->parent_kind == MICROS_VFS_BLK_DEV_VDISK
        && pd->parent_slot < MICROS_VFS_VDISK_CAPACITY
        && state->vdisks[pd->parent_slot].in_use != 0U) {
        pos = blk_append_str(out, cap - 1U, pos, "vd");
        if (pos + 2U < cap) {
            out[pos++] = (char)state->vdisks[pd->parent_slot].name_letter;
            out[pos++] = (char)('0' + pd->part_number);
        }
        out[pos] = '\0';
    } else if (pd->parent_kind == MICROS_VFS_BLK_DEV_LOOP
               && pd->parent_slot < MICROS_VFS_LOOP_CAPACITY
               && state->loops[pd->parent_slot].in_use != 0U) {
        pos = blk_append_str(out, cap - 1U, pos, "loop");
        pos = blk_append_u64(out, cap - 1U, pos, pd->parent_slot);
        pos = blk_append_str(out, cap - 1U, pos, "p");
        pos = blk_append_u64(out, cap - 1U, pos, pd->part_number);
        out[pos] = '\0';
    }
}

bool vfs_blk_node_is_pinned(const struct micros_vfs_state *state, uint64_t node)
{
    if (state == NULL || node == 0U) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        if (state->loops[i].in_use != 0U && state->loops[i].backing_node == node) {
            return true;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        if (
            state->crypts[i].in_use != 0U
            && state->crypts[i].backing_is_loop == 0U
            && state->crypts[i].backing_node == node
        ) {
            return true;
        }
    }
    return false;
}

bool vfs_blk_resolve_dev_path_ex(
    const struct micros_vfs_state *state,
    const char *path,
    enum micros_vfs_blk_dev_kind *kind_out,
    uint8_t *slot_out
)
{
    if (state == NULL || path == NULL) {
        return false;
    }
    if (path[0] != '/' || path[1] != 'd' || path[2] != 'e' || path[3] != 'v' || path[4] != '/') {
        return false;
    }
    const char *name = path + 5U;

    /* /dev/loop[0-3] and /dev/loop[0-3]p[1-4] */
    if (name[0] == 'l' && name[1] == 'o' && name[2] == 'o' && name[3] == 'p'
        && name[4] >= '0' && name[4] < (char)('0' + MICROS_VFS_LOOP_CAPACITY)) {
        uint8_t lslot = (uint8_t)(name[4] - '0');

        if (state->loops[lslot].in_use == 0U) {
            return false;
        }
        if (name[5] == '\0') {
            if (kind_out != NULL) {
                *kind_out = MICROS_VFS_BLK_DEV_LOOP;
            }
            if (slot_out != NULL) {
                *slot_out = lslot;
            }
            return true;
        }
        if (name[5] == 'p' && name[6] >= '1' && name[6] <= (char)('0' + MICROS_BLK_PART_MAX)
            && name[7] == '\0') {
            uint8_t pnum = (uint8_t)(name[6] - '0');

            for (uint8_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
                const struct micros_vfs_part_dev *pd = &state->parts[i];

                if (pd->in_use != 0U && pd->parent_kind == MICROS_VFS_BLK_DEV_LOOP
                    && pd->parent_slot == lslot && pd->part_number == pnum) {
                    if (kind_out != NULL) {
                        *kind_out = MICROS_VFS_BLK_DEV_PART;
                    }
                    if (slot_out != NULL) {
                        *slot_out = i;
                    }
                    return true;
                }
            }
        }
        return false;
    }

    /* /dev/vd[a-e] and /dev/vd[a-e][1-4] */
    if (name[0] == 'v' && name[1] == 'd' && name[2] >= 'a' && name[2] <= 'e') {
        uint8_t letter = (uint8_t)name[2];
        uint8_t vslot = MICROS_VFS_VDISK_CAPACITY;

        for (uint8_t i = 0U; i < MICROS_VFS_VDISK_CAPACITY; ++i) {
            if (state->vdisks[i].in_use != 0U && state->vdisks[i].name_letter == letter) {
                vslot = i;
                break;
            }
        }
        if (vslot >= MICROS_VFS_VDISK_CAPACITY) {
            return false;
        }
        if (name[3] == '\0') {
            if (kind_out != NULL) {
                *kind_out = MICROS_VFS_BLK_DEV_VDISK;
            }
            if (slot_out != NULL) {
                *slot_out = vslot;
            }
            return true;
        }
        if (name[3] >= '1' && name[3] <= (char)('0' + MICROS_BLK_PART_MAX) && name[4] == '\0') {
            uint8_t pnum = (uint8_t)(name[3] - '0');

            for (uint8_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
                const struct micros_vfs_part_dev *pd = &state->parts[i];

                if (pd->in_use != 0U && pd->parent_kind == MICROS_VFS_BLK_DEV_VDISK
                    && pd->parent_slot == vslot && pd->part_number == pnum) {
                    if (kind_out != NULL) {
                        *kind_out = MICROS_VFS_BLK_DEV_PART;
                    }
                    if (slot_out != NULL) {
                        *slot_out = i;
                    }
                    return true;
                }
            }
        }
        return false;
    }

    /* /dev/mapper/<name> */
    const char *mprefix = "mapper/";
    for (size_t i = 0U; i < 7U; ++i) {
        if (name[i] != mprefix[i]) {
            return false;
        }
    }
    const char *cname = name + 7U;
    if (cname[0] == '\0') {
        return false;
    }
    for (uint8_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        if (state->crypts[i].in_use != 0U && blk_str_eq(state->crypts[i].name, cname)) {
            if (kind_out != NULL) {
                *kind_out = MICROS_VFS_BLK_DEV_CRYPT;
            }
            if (slot_out != NULL) {
                *slot_out = i;
            }
            return true;
        }
    }
    return false;
}

bool vfs_blk_resolve_dev_path(
    const struct micros_vfs_state *state,
    const char *path,
    bool *is_crypt_out,
    uint8_t *slot_out
)
{
    enum micros_vfs_blk_dev_kind kind = MICROS_VFS_BLK_DEV_NONE;
    uint8_t slot = 0U;

    if (!vfs_blk_resolve_dev_path_ex(state, path, &kind, &slot)) {
        return false;
    }
    if (kind != MICROS_VFS_BLK_DEV_LOOP && kind != MICROS_VFS_BLK_DEV_CRYPT) {
        return false;
    }
    if (is_crypt_out != NULL) {
        *is_crypt_out = kind == MICROS_VFS_BLK_DEV_CRYPT;
    }
    if (slot_out != NULL) {
        *slot_out = slot;
    }
    return true;
}

uint64_t vfs_blk_dev_size_bytes_ex(
    const struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
)
{
    if (state == NULL) {
        return 0U;
    }
    switch (kind) {
    case MICROS_VFS_BLK_DEV_LOOP:
        return (slot < MICROS_VFS_LOOP_CAPACITY && state->loops[slot].in_use != 0U)
            ? state->loops[slot].size_bytes : 0U;
    case MICROS_VFS_BLK_DEV_CRYPT:
        return (slot < MICROS_VFS_CRYPT_CAPACITY && state->crypts[slot].in_use != 0U)
            ? state->crypts[slot].data_blocks * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE : 0U;
    case MICROS_VFS_BLK_DEV_VDISK:
        return (slot < MICROS_VFS_VDISK_CAPACITY && state->vdisks[slot].in_use != 0U)
            ? state->vdisks[slot].capacity_sectors * (uint64_t)MICROS_BLK_SECTOR_SIZE : 0U;
    case MICROS_VFS_BLK_DEV_PART:
        return (slot < MICROS_VFS_PART_CAPACITY && state->parts[slot].in_use != 0U)
            ? state->parts[slot].sector_count * (uint64_t)MICROS_BLK_SECTOR_SIZE : 0U;
    case MICROS_VFS_BLK_DEV_NONE:
    default:
        return 0U;
    }
}

bool vfs_blk_dev_is_readonly_ex(
    const struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
)
{
    if (state == NULL) {
        return true;
    }
    switch (kind) {
    case MICROS_VFS_BLK_DEV_LOOP:
        return slot >= MICROS_VFS_LOOP_CAPACITY
            || state->loops[slot].in_use == 0U
            || state->loops[slot].readonly != 0U;
    case MICROS_VFS_BLK_DEV_CRYPT:
        return slot >= MICROS_VFS_CRYPT_CAPACITY
            || state->crypts[slot].in_use == 0U
            || state->crypts[slot].readonly != 0U;
    case MICROS_VFS_BLK_DEV_VDISK:
        return slot >= MICROS_VFS_VDISK_CAPACITY
            || state->vdisks[slot].in_use == 0U
            || state->vdisks[slot].readonly != 0U;
    case MICROS_VFS_BLK_DEV_PART:
        if (slot >= MICROS_VFS_PART_CAPACITY || state->parts[slot].in_use == 0U) {
            return true;
        }
        return vfs_blk_dev_is_readonly_ex(
            state, (enum micros_vfs_blk_dev_kind)state->parts[slot].parent_kind,
            state->parts[slot].parent_slot
        );
    case MICROS_VFS_BLK_DEV_NONE:
    default:
        return true;
    }
}

bool vfs_blk_dev_is_busy_for_mount(
    const struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
)
{
    if (state == NULL) {
        return true;
    }
    switch (kind) {
    case MICROS_VFS_BLK_DEV_LOOP:
        return slot >= MICROS_VFS_LOOP_CAPACITY
            || state->loops[slot].in_use == 0U
            || state->loops[slot].mounted != 0U
            || state->loops[slot].crypt_refs > 0U
            || blk_parent_has_busy_parts(state, MICROS_VFS_BLK_DEV_LOOP, slot);
    case MICROS_VFS_BLK_DEV_CRYPT:
        return slot >= MICROS_VFS_CRYPT_CAPACITY
            || state->crypts[slot].in_use == 0U
            || state->crypts[slot].mounted != 0U;
    case MICROS_VFS_BLK_DEV_VDISK:
        return slot >= MICROS_VFS_VDISK_CAPACITY
            || state->vdisks[slot].in_use == 0U
            || state->vdisks[slot].mounted != 0U
            || blk_parent_has_busy_parts(state, MICROS_VFS_BLK_DEV_VDISK, slot);
    case MICROS_VFS_BLK_DEV_PART: {
        if (slot >= MICROS_VFS_PART_CAPACITY || state->parts[slot].in_use == 0U) {
            return true;
        }
        const struct micros_vfs_part_dev *pd = &state->parts[slot];

        if (pd->mounted != 0U) {
            return true;
        }
        if (pd->parent_kind == MICROS_VFS_BLK_DEV_VDISK) {
            return pd->parent_slot >= MICROS_VFS_VDISK_CAPACITY
                || state->vdisks[pd->parent_slot].mounted != 0U;
        }
        if (pd->parent_kind == MICROS_VFS_BLK_DEV_LOOP) {
            return pd->parent_slot >= MICROS_VFS_LOOP_CAPACITY
                || state->loops[pd->parent_slot].mounted != 0U
                || state->loops[pd->parent_slot].crypt_refs > 0U;
        }
        return true;
    }
    case MICROS_VFS_BLK_DEV_NONE:
    default:
        return true;
    }
}

void vfs_blk_dev_set_mounted_ex(
    struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    bool mounted
)
{
    uint8_t val = mounted ? 1U : 0U;

    if (state == NULL) {
        return;
    }
    switch (kind) {
    case MICROS_VFS_BLK_DEV_LOOP:
        if (slot < MICROS_VFS_LOOP_CAPACITY && state->loops[slot].in_use != 0U) {
            state->loops[slot].mounted = val;
        }
        break;
    case MICROS_VFS_BLK_DEV_CRYPT:
        if (slot < MICROS_VFS_CRYPT_CAPACITY && state->crypts[slot].in_use != 0U) {
            state->crypts[slot].mounted = val;
        }
        break;
    case MICROS_VFS_BLK_DEV_VDISK:
        if (slot < MICROS_VFS_VDISK_CAPACITY && state->vdisks[slot].in_use != 0U) {
            state->vdisks[slot].mounted = val;
        }
        break;
    case MICROS_VFS_BLK_DEV_PART:
        if (slot < MICROS_VFS_PART_CAPACITY && state->parts[slot].in_use != 0U) {
            state->parts[slot].mounted = val;
        }
        break;
    case MICROS_VFS_BLK_DEV_NONE:
    default:
        break;
    }
}

uint64_t vfs_blk_dev_size_bytes(
    const struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot
)
{
    return vfs_blk_dev_size_bytes_ex(
        state, is_crypt ? MICROS_VFS_BLK_DEV_CRYPT : MICROS_VFS_BLK_DEV_LOOP, slot
    );
}

bool vfs_blk_dev_is_readonly(
    const struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot
)
{
    return vfs_blk_dev_is_readonly_ex(
        state, is_crypt ? MICROS_VFS_BLK_DEV_CRYPT : MICROS_VFS_BLK_DEV_LOOP, slot
    );
}

bool vfs_blk_dev_is_mounted(
    const struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot
)
{
    if (state == NULL) {
        return false;
    }
    if (is_crypt) {
        return slot < MICROS_VFS_CRYPT_CAPACITY
            && state->crypts[slot].in_use != 0U
            && state->crypts[slot].mounted != 0U;
    }
    return slot < MICROS_VFS_LOOP_CAPACITY
        && state->loops[slot].in_use != 0U
        && state->loops[slot].mounted != 0U;
}

void vfs_blk_dev_set_mounted(
    struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot,
    bool mounted
)
{
    vfs_blk_dev_set_mounted_ex(
        state, is_crypt ? MICROS_VFS_BLK_DEV_CRYPT : MICROS_VFS_BLK_DEV_LOOP, slot, mounted
    );
}

void vfs_blk_on_open(struct micros_vfs_state *state, uint8_t subkind, uint16_t slot)
{
    if (state == NULL) {
        return;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_LOOP && slot < MICROS_VFS_LOOP_CAPACITY
        && state->loops[slot].in_use != 0U) {
        ++state->loops[slot].open_refs;
    } else if (subkind == MICROS_VFS_VIRT_SUB_CRYPT && slot < MICROS_VFS_CRYPT_CAPACITY
        && state->crypts[slot].in_use != 0U) {
        ++state->crypts[slot].open_refs;
    } else if (subkind == MICROS_VFS_VIRT_SUB_VDISK && slot < MICROS_VFS_VDISK_CAPACITY
        && state->vdisks[slot].in_use != 0U) {
        ++state->vdisks[slot].open_refs;
    } else if (subkind == MICROS_VFS_VIRT_SUB_PART && slot < MICROS_VFS_PART_CAPACITY
        && state->parts[slot].in_use != 0U) {
        ++state->parts[slot].open_refs;
    }
}

void vfs_blk_on_close(struct micros_vfs_state *state, uint8_t subkind, uint16_t slot)
{
    if (state == NULL) {
        return;
    }
    if (subkind == MICROS_VFS_VIRT_SUB_LOOP && slot < MICROS_VFS_LOOP_CAPACITY
        && state->loops[slot].open_refs > 0U) {
        --state->loops[slot].open_refs;
    } else if (subkind == MICROS_VFS_VIRT_SUB_CRYPT && slot < MICROS_VFS_CRYPT_CAPACITY
        && state->crypts[slot].open_refs > 0U) {
        --state->crypts[slot].open_refs;
    } else if (subkind == MICROS_VFS_VIRT_SUB_VDISK && slot < MICROS_VFS_VDISK_CAPACITY
        && state->vdisks[slot].open_refs > 0U) {
        --state->vdisks[slot].open_refs;
    } else if (subkind == MICROS_VFS_VIRT_SUB_PART && slot < MICROS_VFS_PART_CAPACITY
        && state->parts[slot].open_refs > 0U) {
        --state->parts[slot].open_refs;
    }
}

/* ---------- Low-level 4 KiB Backing File Block I/O ---------- */

static enum micros_vfs_result backing_node_read_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t backing_node,
    uint64_t backing_size,
    uint64_t block_index,
    uint8_t out_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    uint64_t byte_off = block_index * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE;

    if (byte_off + MICROS_BLK_CRYPT_BLOCK_SIZE > backing_size) {
        return MICROS_VFS_RESULT_RANGE;
    }
    vfs_zero_bytes(out_block, MICROS_BLK_CRYPT_BLOCK_SIZE);
    vfs_zero_bytes(&vfs_blk_ramfs_req, sizeof(vfs_blk_ramfs_req));
    vfs_zero_bytes(&vfs_blk_ramfs_resp, sizeof(vfs_blk_ramfs_resp));
    vfs_blk_ramfs_req.operation = MICROS_VFS_RAMFS_READ;
    vfs_blk_ramfs_req.node = backing_node;
    vfs_blk_ramfs_req.file_offset = byte_off;
    vfs_blk_ramfs_req.file_size = backing_size;
    vfs_blk_ramfs_req.count = MICROS_BLK_CRYPT_BLOCK_SIZE;

    if (vfs_node_is_tmpfs(backing_node)) {
        vfs_blk_ramfs_req.direct_buf = out_block;
        if (vfs_backend_call(state, io, &vfs_blk_ramfs_req, &vfs_blk_ramfs_resp)
            != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_RESULT_IO;
        }
        if (vfs_blk_ramfs_resp.result != MICROS_RAMFS_RESULT_OK) {
            return MICROS_VFS_RESULT_IO;
        }
        return MICROS_VFS_RESULT_OK;
    }
    if (io == NULL || io->ramfs_call == NULL
        || io->backend_grant_create == NULL || io->backend_grant_revoke == NULL) {
        return MICROS_VFS_RESULT_IO;
    }
    micros_grant_t grant = MICROS_GRANT_NONE;

    vfs_zero_bytes(vfs_blk_grant_page, MICROS_BLK_CRYPT_BLOCK_SIZE);
    if (io->backend_grant_create(
            io->context, state->ramfs_endpoint, vfs_blk_grant_page,
            MICROS_BLK_CRYPT_BLOCK_SIZE, MICROS_GRANT_PERMISSION_WRITE, &grant
        ) != MICROS_VFS_BACKEND_GRANT_OK || grant == MICROS_GRANT_NONE) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    vfs_blk_ramfs_req.grant = grant;
    enum micros_vfs_backend_status st = io->ramfs_call(
        io->context, &vfs_blk_ramfs_req, &vfs_blk_ramfs_resp
    );
    (void)io->backend_grant_revoke(io->context, grant);
    if (st == MICROS_VFS_BACKEND_OK && vfs_blk_ramfs_resp.result == MICROS_RAMFS_RESULT_OK) {
        vfs_copy_bytes(out_block, vfs_blk_grant_page, MICROS_BLK_CRYPT_BLOCK_SIZE);
        return MICROS_VFS_RESULT_OK;
    }
    return MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_result backing_node_write_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t backing_node,
    uint64_t backing_size,
    uint8_t backing_mount_id,
    uint64_t block_index,
    const uint8_t in_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    uint64_t byte_off = block_index * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE;

    if (vfs_mount_is_readonly(state, backing_mount_id)) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    if (byte_off + MICROS_BLK_CRYPT_BLOCK_SIZE > backing_size) {
        return MICROS_VFS_RESULT_RANGE;
    }
    vfs_zero_bytes(&vfs_blk_ramfs_req, sizeof(vfs_blk_ramfs_req));
    vfs_zero_bytes(&vfs_blk_ramfs_resp, sizeof(vfs_blk_ramfs_resp));
    vfs_blk_ramfs_req.operation = MICROS_VFS_RAMFS_WRITE;
    vfs_blk_ramfs_req.node = backing_node;
    vfs_blk_ramfs_req.file_offset = byte_off;
    vfs_blk_ramfs_req.file_size = backing_size;
    vfs_blk_ramfs_req.count = MICROS_BLK_CRYPT_BLOCK_SIZE;

    if (vfs_node_is_tmpfs(backing_node)) {
        vfs_blk_ramfs_req.direct_buf = (uint8_t *)in_block;
        if (vfs_backend_call(state, io, &vfs_blk_ramfs_req, &vfs_blk_ramfs_resp)
            != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_RESULT_IO;
        }
        if (vfs_blk_ramfs_resp.result != MICROS_RAMFS_RESULT_OK
            || vfs_blk_ramfs_resp.count != MICROS_BLK_CRYPT_BLOCK_SIZE) {
            return vfs_blk_ramfs_resp.result == MICROS_RAMFS_RESULT_NO_SPACE
                ? MICROS_VFS_RESULT_NO_SPACE : MICROS_VFS_RESULT_IO;
        }
        return MICROS_VFS_RESULT_OK;
    }
    if (io == NULL || io->ramfs_call == NULL
        || io->backend_grant_create == NULL || io->backend_grant_revoke == NULL) {
        return MICROS_VFS_RESULT_IO;
    }
    micros_grant_t grant = MICROS_GRANT_NONE;

    vfs_copy_bytes(vfs_blk_grant_page, in_block, MICROS_BLK_CRYPT_BLOCK_SIZE);
    if (io->backend_grant_create(
            io->context, state->ramfs_endpoint, vfs_blk_grant_page,
            MICROS_BLK_CRYPT_BLOCK_SIZE, MICROS_GRANT_PERMISSION_READ, &grant
        ) != MICROS_VFS_BACKEND_GRANT_OK || grant == MICROS_GRANT_NONE) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    vfs_blk_ramfs_req.grant = grant;
    enum micros_vfs_backend_status st = io->ramfs_call(
        io->context, &vfs_blk_ramfs_req, &vfs_blk_ramfs_resp
    );
    (void)io->backend_grant_revoke(io->context, grant);
    if (st != MICROS_VFS_BACKEND_OK || vfs_blk_ramfs_resp.result != MICROS_RAMFS_RESULT_OK
        || vfs_blk_ramfs_resp.count != MICROS_BLK_CRYPT_BLOCK_SIZE) {
        return vfs_blk_ramfs_resp.result == MICROS_RAMFS_RESULT_NO_SPACE
            ? MICROS_VFS_RESULT_NO_SPACE : MICROS_VFS_RESULT_IO;
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result backing_node_sync(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t backing_node
)
{
    if (!state->mfs_root || vfs_node_is_tmpfs(backing_node)) {
        return MICROS_VFS_RESULT_OK;
    }
    if (io == NULL || io->ramfs_call == NULL) {
        return MICROS_VFS_RESULT_OK;
    }
    vfs_zero_bytes(&vfs_blk_ramfs_req, sizeof(vfs_blk_ramfs_req));
    vfs_zero_bytes(&vfs_blk_ramfs_resp, sizeof(vfs_blk_ramfs_resp));
    vfs_blk_ramfs_req.operation = MICROS_VFS_RAMFS_FSYNC;
    vfs_blk_ramfs_req.node = backing_node;

    if (io->ramfs_call(io->context, &vfs_blk_ramfs_req, &vfs_blk_ramfs_resp)
        != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_RESULT_IO;
    }
    return vfs_blk_ramfs_resp.result == MICROS_RAMFS_RESULT_OK
        ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
}

/* ---------- Loop & Crypt 4 KiB Block Layer ---------- */

static enum micros_vfs_result crypt_read_phys_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_crypt_dev *c,
    uint64_t phys_block,
    uint8_t out_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    if (c->backing_is_loop != 0U) {
        if (c->backing_loop_slot >= MICROS_VFS_LOOP_CAPACITY
            || state->loops[c->backing_loop_slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        struct micros_vfs_loop_dev *lp = &state->loops[c->backing_loop_slot];
        enum micros_vfs_result r = backing_node_read_block(
            state, io, lp->backing_node, lp->size_bytes, phys_block, out_block
        );

        if (r == MICROS_VFS_RESULT_OK) {
            ++lp->reads;
        }
        return r;
    }
    return backing_node_read_block(
        state, io, c->backing_node,
        c->backing_blocks * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE,
        phys_block, out_block
    );
}

static enum micros_vfs_result crypt_write_phys_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_crypt_dev *c,
    uint64_t phys_block,
    const uint8_t in_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    if (c->backing_is_loop != 0U) {
        if (c->backing_loop_slot >= MICROS_VFS_LOOP_CAPACITY
            || state->loops[c->backing_loop_slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        struct micros_vfs_loop_dev *lp = &state->loops[c->backing_loop_slot];

        if (lp->readonly != 0U) {
            return MICROS_VFS_RESULT_READ_ONLY;
        }
        enum micros_vfs_result r = backing_node_write_block(
            state, io, lp->backing_node, lp->size_bytes,
            lp->backing_mount_id, phys_block, in_block
        );
        if (r == MICROS_VFS_RESULT_OK) {
            ++lp->writes;
        }
        return r;
    }
    return backing_node_write_block(
        state, io, c->backing_node,
        c->backing_blocks * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE,
        c->backing_mount_id, phys_block, in_block
    );
}

enum micros_vfs_result vfs_blk_read_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool is_crypt,
    uint8_t slot,
    uint64_t block_index,
    uint8_t out_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    if (!is_crypt) {
        if (slot >= MICROS_VFS_LOOP_CAPACITY || state->loops[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        struct micros_vfs_loop_dev *lp = &state->loops[slot];
        enum micros_vfs_result r = backing_node_read_block(
            state, io, lp->backing_node, lp->size_bytes, block_index, out_block
        );

        if (r == MICROS_VFS_RESULT_OK) {
            ++lp->reads;
        }
        return r;
    }
    if (slot >= MICROS_VFS_CRYPT_CAPACITY || state->crypts[slot].in_use == 0U) {
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
    struct micros_vfs_crypt_dev *c = &state->crypts[slot];

    if (block_index >= c->data_blocks) {
        return MICROS_VFS_RESULT_RANGE;
    }
    uint64_t tag_blk = 1U + (block_index / MICROS_BLK_CRYPT_TAGS_PER_BLOCK);
    size_t tag_off = (size_t)((block_index % MICROS_BLK_CRYPT_TAGS_PER_BLOCK) * 32U);
    uint64_t data_blk = 1U + c->tag_blocks + block_index;
    enum micros_vfs_result r = crypt_read_phys_block(state, io, c, tag_blk, vfs_blk_tag_buf);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    r = crypt_read_phys_block(state, io, c, data_blk, vfs_blk_ct_buf);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    micros_blk_crypt_decode_tag_entry(&vfs_blk_tag_buf[tag_off], &vfs_blk_tag_prev);
    enum micros_blk_crypt_error ce = micros_blk_crypt_decrypt_block(
        c->master_key, c->uuid, block_index, &vfs_blk_tag_prev, vfs_blk_ct_buf, out_block
    );
    if (ce != MICROS_BLK_CRYPT_OK) {
        ++c->auth_failures;
        return MICROS_VFS_RESULT_IO;
    }
    ++c->reads;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_blk_write_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool is_crypt,
    uint8_t slot,
    uint64_t block_index,
    const uint8_t in_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    if (!is_crypt) {
        if (slot >= MICROS_VFS_LOOP_CAPACITY || state->loops[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        struct micros_vfs_loop_dev *lp = &state->loops[slot];

        if (lp->readonly != 0U) {
            return MICROS_VFS_RESULT_READ_ONLY;
        }
        enum micros_vfs_result r = backing_node_write_block(
            state, io, lp->backing_node, lp->size_bytes,
            lp->backing_mount_id, block_index, in_block
        );
        if (r == MICROS_VFS_RESULT_OK) {
            ++lp->writes;
        }
        return r;
    }
    if (slot >= MICROS_VFS_CRYPT_CAPACITY || state->crypts[slot].in_use == 0U) {
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
    struct micros_vfs_crypt_dev *c = &state->crypts[slot];

    if (c->readonly != 0U) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    if (block_index >= c->data_blocks) {
        return MICROS_VFS_RESULT_RANGE;
    }
    uint64_t tag_blk = 1U + (block_index / MICROS_BLK_CRYPT_TAGS_PER_BLOCK);
    size_t tag_off = (size_t)((block_index % MICROS_BLK_CRYPT_TAGS_PER_BLOCK) * 32U);
    uint64_t data_blk = 1U + c->tag_blocks + block_index;
    enum micros_vfs_result r = crypt_read_phys_block(state, io, c, tag_blk, vfs_blk_tag_buf);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    micros_blk_crypt_decode_tag_entry(&vfs_blk_tag_buf[tag_off], &vfs_blk_tag_prev);
    if (vfs_blk_tag_prev.counter == UINT64_MAX) {
        return MICROS_VFS_RESULT_IO;
    }
    uint64_t new_counter = vfs_blk_tag_prev.counter + 1U;

    if (micros_blk_crypt_encrypt_block(
            c->master_key, c->uuid, block_index, new_counter, in_block, vfs_blk_ct_buf,
            &vfs_blk_tag_next
        ) != MICROS_BLK_CRYPT_OK) {
        return MICROS_VFS_RESULT_IO;
    }
    /* Write ciphertext block first, then commit AEAD tag+counter block. */
    r = crypt_write_phys_block(state, io, c, data_blk, vfs_blk_ct_buf);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    micros_blk_crypt_encode_tag_entry(&vfs_blk_tag_next, &vfs_blk_tag_buf[tag_off]);
    r = crypt_write_phys_block(state, io, c, tag_blk, vfs_blk_tag_buf);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    ++c->writes;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_blk_sync_dev(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool is_crypt,
    uint8_t slot
)
{
    if (!is_crypt) {
        if (slot >= MICROS_VFS_LOOP_CAPACITY || state->loops[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        return backing_node_sync(state, io, state->loops[slot].backing_node);
    }
    if (slot >= MICROS_VFS_CRYPT_CAPACITY || state->crypts[slot].in_use == 0U) {
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
    const struct micros_vfs_crypt_dev *c = &state->crypts[slot];

    if (c->backing_is_loop != 0U) {
        return vfs_blk_sync_dev(state, io, false, c->backing_loop_slot);
    }
    return backing_node_sync(state, io, c->backing_node);
}

/* ---------- Unified 512 B Sector / 4 KiB Block Layer (All Kinds) ---------- */

enum micros_vfs_result vfs_blk_read_sectors(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *out_buf
)
{
    if (state == NULL || out_buf == NULL || sector_count == 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    switch (kind) {
    case MICROS_VFS_BLK_DEV_PART: {
        if (slot >= MICROS_VFS_PART_CAPACITY || state->parts[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        const struct micros_vfs_part_dev *pd = &state->parts[slot];

        if (lba >= pd->sector_count || (uint64_t)sector_count > pd->sector_count - lba) {
            return MICROS_VFS_RESULT_RANGE;
        }
        return vfs_blk_read_sectors(
            state, io, (enum micros_vfs_blk_dev_kind)pd->parent_kind,
            pd->parent_slot, pd->start_lba + lba, sector_count, out_buf
        );
    }
    case MICROS_VFS_BLK_DEV_VDISK: {
        if (slot >= MICROS_VFS_VDISK_CAPACITY || state->vdisks[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        const struct micros_vfs_vdisk_dev *vd = &state->vdisks[slot];

        if (lba >= vd->capacity_sectors || (uint64_t)sector_count > vd->capacity_sectors - lba) {
            return MICROS_VFS_RESULT_RANGE;
        }
        if (io == NULL || io->blk_transfer == NULL) {
            return MICROS_VFS_RESULT_IO;
        }
        uint32_t done = 0U;

        while (done < sector_count) {
            uint32_t step = sector_count - done;

            if (step > MICROS_BLK_MAX_TRANSFER_SECTORS) {
                step = MICROS_BLK_MAX_TRANSFER_SECTORS;
            }
            if (!io->blk_transfer(
                    io->context, vd->device_index, MICROS_BLK_TRANSFER_READ,
                    lba + done, step, out_buf + (size_t)done * MICROS_BLK_SECTOR_SIZE
                )) {
                return MICROS_VFS_RESULT_IO;
            }
            done += step;
        }
        ++vfs_vdisk_reads[slot];
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_VFS_BLK_DEV_LOOP:
    case MICROS_VFS_BLK_DEV_CRYPT: {
        bool is_crypt = kind == MICROS_VFS_BLK_DEV_CRYPT;
        uint64_t total_secs = vfs_blk_dev_size_bytes(state, is_crypt, slot) / MICROS_BLK_SECTOR_SIZE;

        if (total_secs == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        if (lba >= total_secs || (uint64_t)sector_count > total_secs - lba) {
            return MICROS_VFS_RESULT_RANGE;
        }
        uint32_t done = 0U;

        while (done < sector_count) {
            uint64_t cur_lba = lba + done;
            uint64_t blk = cur_lba / MICROS_BLK_SECTORS_PER_BLOCK;
            uint32_t sub = (uint32_t)(cur_lba % MICROS_BLK_SECTORS_PER_BLOCK);
            uint32_t take = MICROS_BLK_SECTORS_PER_BLOCK - sub;

            if (take > sector_count - done) {
                take = sector_count - done;
            }
            enum micros_vfs_result r = vfs_blk_read_block(
                state, io, is_crypt, slot, blk, vfs_blk_sec_buf
            );
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            vfs_copy_bytes(
                out_buf + (size_t)done * MICROS_BLK_SECTOR_SIZE,
                vfs_blk_sec_buf + (size_t)sub * MICROS_BLK_SECTOR_SIZE,
                (size_t)take * MICROS_BLK_SECTOR_SIZE
            );
            done += take;
        }
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_VFS_BLK_DEV_NONE:
    default:
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
}

enum micros_vfs_result vfs_blk_write_sectors(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *in_buf
)
{
    if (state == NULL || in_buf == NULL || sector_count == 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (vfs_blk_dev_is_readonly_ex(state, kind, slot)) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    switch (kind) {
    case MICROS_VFS_BLK_DEV_PART: {
        if (slot >= MICROS_VFS_PART_CAPACITY || state->parts[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        const struct micros_vfs_part_dev *pd = &state->parts[slot];

        if (lba >= pd->sector_count || (uint64_t)sector_count > pd->sector_count - lba) {
            return MICROS_VFS_RESULT_RANGE;
        }
        return vfs_blk_write_sectors(
            state, io, (enum micros_vfs_blk_dev_kind)pd->parent_kind,
            pd->parent_slot, pd->start_lba + lba, sector_count, in_buf
        );
    }
    case MICROS_VFS_BLK_DEV_VDISK: {
        if (slot >= MICROS_VFS_VDISK_CAPACITY || state->vdisks[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        const struct micros_vfs_vdisk_dev *vd = &state->vdisks[slot];

        if (lba >= vd->capacity_sectors || (uint64_t)sector_count > vd->capacity_sectors - lba) {
            return MICROS_VFS_RESULT_RANGE;
        }
        if (io == NULL || io->blk_transfer == NULL) {
            return MICROS_VFS_RESULT_IO;
        }
        uint32_t done = 0U;

        while (done < sector_count) {
            uint32_t step = sector_count - done;

            if (step > MICROS_BLK_MAX_TRANSFER_SECTORS) {
                step = MICROS_BLK_MAX_TRANSFER_SECTORS;
            }
            if (!io->blk_transfer(
                    io->context, vd->device_index, MICROS_BLK_TRANSFER_WRITE,
                    lba + done, step, (uint8_t *)(in_buf + (size_t)done * MICROS_BLK_SECTOR_SIZE)
                )) {
                return MICROS_VFS_RESULT_IO;
            }
            done += step;
        }
        ++vfs_vdisk_writes[slot];
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_VFS_BLK_DEV_LOOP:
    case MICROS_VFS_BLK_DEV_CRYPT: {
        bool is_crypt = kind == MICROS_VFS_BLK_DEV_CRYPT;
        uint64_t total_secs = vfs_blk_dev_size_bytes(state, is_crypt, slot) / MICROS_BLK_SECTOR_SIZE;

        if (total_secs == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        if (lba >= total_secs || (uint64_t)sector_count > total_secs - lba) {
            return MICROS_VFS_RESULT_RANGE;
        }
        uint32_t done = 0U;

        while (done < sector_count) {
            uint64_t cur_lba = lba + done;
            uint64_t blk = cur_lba / MICROS_BLK_SECTORS_PER_BLOCK;
            uint32_t sub = (uint32_t)(cur_lba % MICROS_BLK_SECTORS_PER_BLOCK);
            uint32_t take = MICROS_BLK_SECTORS_PER_BLOCK - sub;

            if (take > sector_count - done) {
                take = sector_count - done;
            }
            if (sub != 0U || take != MICROS_BLK_SECTORS_PER_BLOCK) {
                enum micros_vfs_result rr = vfs_blk_read_block(
                    state, io, is_crypt, slot, blk, vfs_blk_sec_buf
                );
                if (rr != MICROS_VFS_RESULT_OK) {
                    return rr;
                }
            }
            vfs_copy_bytes(
                vfs_blk_sec_buf + (size_t)sub * MICROS_BLK_SECTOR_SIZE,
                in_buf + (size_t)done * MICROS_BLK_SECTOR_SIZE,
                (size_t)take * MICROS_BLK_SECTOR_SIZE
            );
            enum micros_vfs_result wr = vfs_blk_write_block(
                state, io, is_crypt, slot, blk, vfs_blk_sec_buf
            );
            if (wr != MICROS_VFS_RESULT_OK) {
                return wr;
            }
            done += take;
        }
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_VFS_BLK_DEV_NONE:
    default:
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
}

enum micros_vfs_result vfs_blk_read_block_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t block_index,
    uint8_t out_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    if (kind == MICROS_VFS_BLK_DEV_LOOP || kind == MICROS_VFS_BLK_DEV_CRYPT) {
        return vfs_blk_read_block(
            state, io, kind == MICROS_VFS_BLK_DEV_CRYPT, slot, block_index, out_block
        );
    }
    return vfs_blk_read_sectors(
        state, io, kind, slot,
        block_index * MICROS_BLK_SECTORS_PER_BLOCK,
        MICROS_BLK_SECTORS_PER_BLOCK, out_block
    );
}

enum micros_vfs_result vfs_blk_write_block_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t block_index,
    const uint8_t in_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
)
{
    if (kind == MICROS_VFS_BLK_DEV_LOOP || kind == MICROS_VFS_BLK_DEV_CRYPT) {
        return vfs_blk_write_block(
            state, io, kind == MICROS_VFS_BLK_DEV_CRYPT, slot, block_index, in_block
        );
    }
    return vfs_blk_write_sectors(
        state, io, kind, slot,
        block_index * MICROS_BLK_SECTORS_PER_BLOCK,
        MICROS_BLK_SECTORS_PER_BLOCK, in_block
    );
}

enum micros_vfs_result vfs_blk_sync_dev_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
)
{
    switch (kind) {
    case MICROS_VFS_BLK_DEV_LOOP:
    case MICROS_VFS_BLK_DEV_CRYPT:
        return vfs_blk_sync_dev(state, io, kind == MICROS_VFS_BLK_DEV_CRYPT, slot);
    case MICROS_VFS_BLK_DEV_VDISK:
        if (slot >= MICROS_VFS_VDISK_CAPACITY || state->vdisks[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        if (io == NULL || io->blk_flush == NULL) {
            return MICROS_VFS_RESULT_OK;
        }
        return io->blk_flush(io->context, state->vdisks[slot].device_index)
            ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
    case MICROS_VFS_BLK_DEV_PART:
        if (slot >= MICROS_VFS_PART_CAPACITY || state->parts[slot].in_use == 0U) {
            return MICROS_VFS_RESULT_NO_DEVICE;
        }
        return vfs_blk_sync_dev_ex(
            state, io, (enum micros_vfs_blk_dev_kind)state->parts[slot].parent_kind,
            state->parts[slot].parent_slot
        );
    case MICROS_VFS_BLK_DEV_NONE:
    default:
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
}

static enum micros_vfs_blk_dev_kind blk_subkind_to_kind(uint8_t subkind)
{
    switch (subkind) {
    case MICROS_VFS_VIRT_SUB_LOOP: return MICROS_VFS_BLK_DEV_LOOP;
    case MICROS_VFS_VIRT_SUB_CRYPT: return MICROS_VFS_BLK_DEV_CRYPT;
    case MICROS_VFS_VIRT_SUB_VDISK: return MICROS_VFS_BLK_DEV_VDISK;
    case MICROS_VFS_VIRT_SUB_PART: return MICROS_VFS_BLK_DEV_PART;
    default: return MICROS_VFS_BLK_DEV_NONE;
    }
}

/* ---------- Arbitrary-Offset Byte Read/Write on Block Device FDs ---------- */

enum micros_vfs_core_error vfs_blk_handle_rw(
    struct micros_vfs_state *state,
    struct micros_vfs_open_file *file,
    bool is_write,
    bool use_explicit_offset,
    uint64_t explicit_offset,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_blk_dev_kind kind = blk_subkind_to_kind(file->virt_subkind);
    uint8_t slot = (uint8_t)file->special;
    uint64_t cap = vfs_blk_dev_size_bytes_ex(state, kind, slot);
    uint64_t off = use_explicit_offset ? explicit_offset : file->position;
    uint32_t count = request->count;
    bool use_sectors = (kind == MICROS_VFS_BLK_DEV_VDISK || kind == MICROS_VFS_BLK_DEV_PART);
    uint32_t unit = use_sectors ? MICROS_BLK_SECTOR_SIZE : MICROS_BLK_CRYPT_BLOCK_SIZE;

    if (cap == 0U) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (is_write && vfs_blk_dev_is_readonly_ex(state, kind, slot)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (count > MICROS_VFS_TRANSFER_MAX) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (off >= cap) {
        if (is_write && count > 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
        } else {
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = 0U;
        }
        return MICROS_VFS_CORE_OK;
    }
    if ((uint64_t)count > cap - off) {
        count = (uint32_t)(cap - off);
    }
    if (count == 0U) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->transferred_count = 0U;
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_result range_res = MICROS_VFS_RESULT_OK;
    if (vfs_validate_application_range(
            request, io,
            is_write ? MICROS_GRANT_PERMISSION_READ : MICROS_GRANT_PERMISSION_WRITE,
            &range_res
        ) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (range_res != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, range_res, action);
        return MICROS_VFS_CORE_OK;
    }
    if (is_write) {
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            vfs_blk_user_buf, count
        );
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        if (cr != MICROS_VFS_CLIENT_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        uint32_t done = 0U;

        while (done < count) {
            uint64_t cur = off + done;
            uint64_t idx = cur / unit;
            size_t boff = (size_t)(cur % unit);
            size_t take = (size_t)unit - boff;

            if (take > (size_t)(count - done)) {
                take = (size_t)(count - done);
            }
            if (boff != 0U || take != (size_t)unit) {
                enum micros_vfs_result rr = use_sectors
                    ? vfs_blk_read_sectors(state, io, kind, slot, idx, 1U, vfs_blk_io_buf)
                    : vfs_blk_read_block_ex(state, io, kind, slot, idx, vfs_blk_io_buf);
                if (rr != MICROS_VFS_RESULT_OK) {
                    vfs_prepare_result(request, rr, action);
                    return MICROS_VFS_CORE_OK;
                }
            }
            vfs_copy_bytes(&vfs_blk_io_buf[boff], &vfs_blk_user_buf[done], take);
            enum micros_vfs_result wr = use_sectors
                ? vfs_blk_write_sectors(state, io, kind, slot, idx, 1U, vfs_blk_io_buf)
                : vfs_blk_write_block_ex(state, io, kind, slot, idx, vfs_blk_io_buf);
            if (wr != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(request, wr, action);
                return MICROS_VFS_CORE_OK;
            }
            done += (uint32_t)take;
        }
        if (!use_explicit_offset) {
            file->position = off + count;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->transferred_count = count;
        return MICROS_VFS_CORE_OK;
    }

    uint32_t done = 0U;

    while (done < count) {
        uint64_t cur = off + done;
        uint64_t idx = cur / unit;
        size_t boff = (size_t)(cur % unit);
        size_t take = (size_t)unit - boff;

        if (take > (size_t)(count - done)) {
            take = (size_t)(count - done);
        }
        enum micros_vfs_result rr = use_sectors
            ? vfs_blk_read_sectors(state, io, kind, slot, idx, 1U, vfs_blk_io_buf)
            : vfs_blk_read_block_ex(state, io, kind, slot, idx, vfs_blk_io_buf);
        if (rr != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, rr, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_copy_bytes(&vfs_blk_user_buf[done], &vfs_blk_io_buf[boff], take);
        done += (uint32_t)take;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source, request->grant, request->grant_offset,
        vfs_blk_user_buf, count
    );
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (!use_explicit_offset) {
        file->position = off + count;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = count;
    return MICROS_VFS_CORE_OK;
}

/* ---------- MICROS_VFS_MESSAGE_BLKCTL Handler ---------- */

static enum micros_vfs_core_error blk_pin_regular_file(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *proc,
    const char *path,
    uint32_t path_len,
    bool require_writable,
    const struct micros_vfs_io *io,
    uint16_t *vnode_ref_out,
    uint64_t *node_out,
    uint64_t *size_out,
    uint8_t *mount_id_out,
    enum micros_vfs_result *result_out
)
{
    uint8_t path_buf[MICROS_VFS_BLK_PATH_MAX];
    struct micros_vfs_ramfs_response resp;
    uint8_t mid = 0U;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error err;

    vfs_zero_bytes(&resp, sizeof(resp));

    uint8_t saved_unveil_req = state->active_unveil_req;

    state->active_unveil_req = MICROS_UNVEIL_READ | (require_writable ? MICROS_UNVEIL_WRITE : 0U);
    vfs_copy_bytes(path_buf, path, path_len + 1U);
    err = vfs_namespace_lookup_path_ex(
        state, proc, path_buf, path_len + 1U,
        false, 0U, false, false, NULL, io, &resp, &res, &mid
    );
    state->active_unveil_req = saved_unveil_req;
    if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
        *result_out = res;
        return err;
    }
    uint8_t mk = state->mounts[mid].kind;
    uint8_t rmk = (vfs_node_is_tmpfs(resp.node)
                   && vfs_tmpfs_node_mount_id(resp.node) < MICROS_VFS_MOUNT_CAPACITY)
        ? state->mounts[vfs_tmpfs_node_mount_id(resp.node)].kind
        : MICROS_VFS_MOUNT_KIND_FREE;
    bool backed_by_blk_fs = (mk == MICROS_VFS_MOUNT_KIND_MFS_BLK
                             || mk == MICROS_VFS_MOUNT_KIND_VFAT
                             || mk == MICROS_VFS_MOUNT_KIND_EXT2
                             || rmk == MICROS_VFS_MOUNT_KIND_MFS_BLK
                             || rmk == MICROS_VFS_MOUNT_KIND_VFAT
                             || rmk == MICROS_VFS_MOUNT_KIND_EXT2);

    if ((resp.mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_REGULAR
        || backed_by_blk_fs) {
        if (vfs_putnode(state, io, resp.node, 1U) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result_out = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (require_writable && vfs_mount_is_readonly(state, mid)) {
        if (vfs_putnode(state, io, resp.node, 1U) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result_out = MICROS_VFS_RESULT_READ_ONLY;
        return MICROS_VFS_CORE_OK;
    }
    if (
        (state->swap_active && resp.node == state->swap_node)
        || vfs_blk_node_is_pinned(state, resp.node)
    ) {
        if (vfs_putnode(state, io, resp.node, 1U) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result_out = MICROS_VFS_RESULT_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    uint64_t aligned_size = resp.file_size & ~((uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE - 1U);

    if (aligned_size < MICROS_BLK_CRYPT_BLOCK_SIZE) {
        if (vfs_putnode(state, io, resp.node, 1U) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result_out = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    size_t free_vslot = MICROS_VFS_VNODE_CAPACITY;

    for (size_t i = 0U; i < MICROS_VFS_VNODE_CAPACITY; ++i) {
        if (state->vnodes[i].state == MICROS_VFS_VNODE_FREE) {
            free_vslot = i;
            break;
        }
    }
    if (free_vslot >= MICROS_VFS_VNODE_CAPACITY) {
        if (vfs_putnode(state, io, resp.node, 1U) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result_out = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    size_t vslot = 0U;

    if (vfs_namespace_integrate_vnode(state, &resp, free_vslot, io, &vslot)
        != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *vnode_ref_out = (uint16_t)(vslot + 1U);
    *node_out = resp.node;
    *size_out = aligned_size;
    *mount_id_out = mid;
    *result_out = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error blk_write_wire_reply(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_blkctl_wire *wire,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source, request->grant, request->grant_offset,
        (uint8_t *)wire, sizeof(*wire)
    );
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_blk_handle_blkctl(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    struct micros_blkctl_wire *w = &vfs_blk_wire_scratch;
    enum micros_vfs_core_error err = MICROS_VFS_CORE_OK;

    if (
        request->descriptor != 0U || request->open_flags != 0U || request->mode != 0U
        || request->target_descriptor != 0U || request->command != 0U || request->argument != 0U
        || request->seek_offset != 0 || request->flags != 0U
        || request->path_length != sizeof(*w)
        || request->grant == 0U || request->grant == MICROS_GRANT_NONE
        || UINT64_MAX - request->grant_offset < sizeof(*w)
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    micros_blk_crypt_zeroize(w, sizeof(*w));
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset,
        (uint8_t *)w, sizeof(*w)
    );
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }

    bool is_query = (w->op == MICROS_BLKCTL_LOOP_STATUS || w->op == MICROS_BLKCTL_CRYPT_STATUS
                     || w->op == MICROS_BLKCTL_LOOP_FIND);

    if (vfs_process_is_chrooted(state, process_slot)) {
        micros_blk_crypt_zeroize(w, sizeof(*w));
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!is_query) {
        if (proc->euid != MICROS_CRED_UID_ROOT) {
            micros_blk_crypt_zeroize(w, sizeof(*w));
            vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
            return MICROS_VFS_CORE_OK;
        }
        if ((state->shutdown_flags & MICROS_VFS_SHUTDOWN_QUIESCING) != 0U) {
            micros_blk_crypt_zeroize(w, sizeof(*w));
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return MICROS_VFS_CORE_OK;
        }
    }

    switch ((enum micros_blkctl_op)w->op) {
    case MICROS_BLKCTL_LOOP_FIND: {
        uint32_t found = MICROS_VFS_LOOP_CAPACITY;

        for (uint32_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
            if (state->loops[i].in_use == 0U) {
                found = i;
                break;
            }
        }
        if (found >= MICROS_VFS_LOOP_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
            break;
        }
        micros_blk_crypt_zeroize(w, sizeof(*w));
        w->op = MICROS_BLKCTL_LOOP_FIND;
        w->index = found;
        err = blk_write_wire_reply(request, io, w, action);
        break;
    }
    case MICROS_BLKCTL_LOOP_ATTACH: {
        uint32_t slot = w->index;
        bool readonly = (w->flags & MICROS_BLKCTL_FLAG_RDONLY) != 0U;

        if (
            (w->flags & ~MICROS_BLKCTL_FLAG_RDONLY) != 0U
            || !blk_wire_str_valid(w->path, w->path_len, sizeof(w->path))
            || w->path_len == 0U
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        }
        if (slot == MICROS_BLKCTL_LOOP_AUTO) {
            slot = MICROS_VFS_LOOP_CAPACITY;
            for (uint32_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
                if (state->loops[i].in_use == 0U) {
                    slot = i;
                    break;
                }
            }
            if (slot >= MICROS_VFS_LOOP_CAPACITY) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
                break;
            }
        } else if (slot >= MICROS_VFS_LOOP_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        } else if (state->loops[slot].in_use != 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            break;
        }
        uint16_t vref = 0U;
        uint64_t bnode = 0U;
        uint64_t bsize = 0U;
        uint8_t bmid = 0U;
        enum micros_vfs_result pin_res = MICROS_VFS_RESULT_OK;

        err = blk_pin_regular_file(
            state, proc, w->path, w->path_len, !readonly, io,
            &vref, &bnode, &bsize, &bmid, &pin_res
        );
        if (err != MICROS_VFS_CORE_OK) {
            break;
        }
        if (pin_res != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, pin_res, action);
            break;
        }
        struct micros_vfs_loop_dev *lp = &state->loops[slot];

        blk_copy_str(vfs_blk_saved_path, sizeof(vfs_blk_saved_path), w->path);
        micros_blk_crypt_zeroize(w, sizeof(*w));
        w->op = MICROS_BLKCTL_LOOP_ATTACH;
        w->index = slot;
        w->size_bytes = bsize;
        w->flags = (readonly ? MICROS_BLKCTL_FLAG_RDONLY : 0U) | MICROS_BLKCTL_FLAG_ACTIVE;
        blk_copy_str(w->path, sizeof(w->path), vfs_blk_saved_path);
        w->path_len = (uint32_t)blk_str_len(w->path, sizeof(w->path));
        err = blk_write_wire_reply(request, io, w, action);
        if (err != MICROS_VFS_CORE_OK || action->result != MICROS_VFS_RESULT_OK) {
            if (vref != 0U) {
                (void)vfs_release_vnode_reference(state, (size_t)(vref - 1U), io);
            }
            break;
        }
        vfs_zero_bytes(lp, sizeof(*lp));
        lp->in_use = 1U;
        lp->readonly = readonly ? 1U : 0U;
        lp->backing_mount_id = bmid;
        lp->backing_vnode = vref;
        lp->backing_node = bnode;
        lp->size_bytes = bsize;
        blk_copy_str(lp->backing_path, sizeof(lp->backing_path), vfs_blk_saved_path);
        blk_scan_partitions(state, io, MICROS_VFS_BLK_DEV_LOOP, (uint8_t)slot);
        break;
    }
    case MICROS_BLKCTL_LOOP_DETACH: {
        uint32_t slot = w->index;

        if (slot >= MICROS_VFS_LOOP_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        }
        struct micros_vfs_loop_dev *lp = &state->loops[slot];

        if (lp->in_use == 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
            break;
        }
        if (lp->open_refs > 0U || lp->crypt_refs > 0U || lp->mounted != 0U
            || blk_parent_has_busy_parts(state, MICROS_VFS_BLK_DEV_LOOP, (uint8_t)slot)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            break;
        }
        uint16_t vref = lp->backing_vnode;

        (void)backing_node_sync(state, io, lp->backing_node);
        blk_clear_child_parts(state, MICROS_VFS_BLK_DEV_LOOP, (uint8_t)slot);
        vfs_zero_bytes(lp, sizeof(*lp));
        if (vref != 0U) {
            err = vfs_release_vnode_reference(state, (size_t)(vref - 1U), io);
            if (err != MICROS_VFS_CORE_OK) {
                break;
            }
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        break;
    }
    case MICROS_BLKCTL_LOOP_STATUS: {
        uint32_t slot = w->index;

        if (slot >= MICROS_VFS_LOOP_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        }
        const struct micros_vfs_loop_dev *lp = &state->loops[slot];

        if (lp->in_use == 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
            break;
        }
        micros_blk_crypt_zeroize(w, sizeof(*w));
        w->op = MICROS_BLKCTL_LOOP_STATUS;
        w->index = slot;
        w->flags = MICROS_BLKCTL_FLAG_ACTIVE
            | (lp->readonly != 0U ? MICROS_BLKCTL_FLAG_RDONLY : 0U)
            | (lp->mounted != 0U ? MICROS_BLKCTL_FLAG_MOUNTED : 0U);
        w->size_bytes = lp->size_bytes;
        w->data_blocks = lp->size_bytes / MICROS_BLK_CRYPT_BLOCK_SIZE;
        w->sector_size = MICROS_BLK_CRYPT_BLOCK_SIZE;
        w->reads = lp->reads;
        w->writes = lp->writes;
        blk_copy_str(w->path, sizeof(w->path), lp->backing_path);
        w->path_len = (uint32_t)blk_str_len(w->path, sizeof(w->path));
        err = blk_write_wire_reply(request, io, w, action);
        break;
    }
    case MICROS_BLKCTL_CRYPT_OPEN: {
        bool readonly = (w->flags & MICROS_BLKCTL_FLAG_RDONLY) != 0U;

        if (
            (w->flags & ~MICROS_BLKCTL_FLAG_RDONLY) != 0U
            || !blk_wire_str_valid(w->name, w->name_len, sizeof(w->name))
            || !blk_mapper_name_is_valid(w->name, w->name_len)
            || !blk_wire_str_valid(w->path, w->path_len, sizeof(w->path))
            || w->path_len == 0U
            || w->pass_len == 0U || w->pass_len > MICROS_VFS_BLK_PASS_MAX
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        }
        uint32_t free_slot = MICROS_VFS_CRYPT_CAPACITY;

        for (uint32_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
            if (state->crypts[i].in_use != 0U) {
                if (blk_str_eq(state->crypts[i].name, w->name)) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_EXISTS, action);
                    goto done;
                }
            } else if (free_slot == MICROS_VFS_CRYPT_CAPACITY) {
                free_slot = i;
            }
        }
        if (free_slot >= MICROS_VFS_CRYPT_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
            break;
        }
        bool src_is_crypt = false;
        uint8_t loop_slot = 0U;
        bool backed_by_loop = false;
        uint16_t b_vref = 0U;
        uint64_t b_node = 0U;
        uint64_t b_size = 0U;
        uint8_t b_mid = 0U;

        if (vfs_blk_resolve_dev_path(state, w->path, &src_is_crypt, &loop_slot)) {
            enum micros_vfs_result uv_res = MICROS_VFS_RESULT_OK;
            uint8_t uv_req = MICROS_UNVEIL_READ | (readonly ? 0U : MICROS_UNVEIL_WRITE);

            if (!vfs_sandbox_check_virtual_path(
                    state, process_slot, request,
                    (const uint8_t *)w->path, w->path_len + 1U, uv_req, io, &uv_res
                )) {
                vfs_prepare_result(request, uv_res, action);
                break;
            }
            if (src_is_crypt) {
                /* Disallow nested crypt-on-crypt in v1 to keep scratch buffers non-reentrant. */
                vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
                break;
            }
            const struct micros_vfs_loop_dev *lp = &state->loops[loop_slot];

            if (lp->mounted != 0U || lp->crypt_refs > 0U
                || blk_parent_has_busy_parts(state, MICROS_VFS_BLK_DEV_LOOP, loop_slot)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                break;
            }
            if (!readonly && lp->readonly != 0U) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
                break;
            }
            backed_by_loop = true;
            b_size = lp->size_bytes;
        } else {
            enum micros_vfs_result pin_res = MICROS_VFS_RESULT_OK;

            err = blk_pin_regular_file(
                state, proc, w->path, w->path_len, !readonly, io,
                &b_vref, &b_node, &b_size, &b_mid, &pin_res
            );
            if (err != MICROS_VFS_CORE_OK) {
                break;
            }
            if (pin_res != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(request, pin_res, action);
                break;
            }
        }
        uint64_t backing_blocks = b_size / MICROS_BLK_CRYPT_BLOCK_SIZE;
        enum micros_vfs_result r = backed_by_loop
            ? vfs_blk_read_block(state, io, false, loop_slot, 0U, vfs_blk_io_buf)
            : backing_node_read_block(state, io, b_node, b_size, 0U, vfs_blk_io_buf);

        if (r != MICROS_VFS_RESULT_OK) {
            if (!backed_by_loop && b_vref != 0U) {
                (void)vfs_release_vnode_reference(state, (size_t)(b_vref - 1U), io);
            }
            vfs_prepare_result(request, r, action);
            break;
        }
        uint8_t master_key[MICROS_BLK_CRYPT_KEY_BYTES];
        enum micros_blk_crypt_error ce = micros_blk_crypt_unlock_passphrase(
            vfs_blk_io_buf, w->passphrase, w->pass_len, &vfs_blk_hdr_scratch, master_key, NULL
        );

        micros_blk_crypt_zeroize(vfs_blk_io_buf, sizeof(vfs_blk_io_buf));
        if (ce != MICROS_BLK_CRYPT_OK || vfs_blk_hdr_scratch.backing_blocks > backing_blocks) {
            micros_blk_crypt_zeroize(master_key, sizeof(master_key));
            if (!backed_by_loop && b_vref != 0U) {
                (void)vfs_release_vnode_reference(state, (size_t)(b_vref - 1U), io);
            }
            vfs_prepare_result(
                request,
                ce == MICROS_BLK_CRYPT_ERR_AUTH ? MICROS_VFS_RESULT_ACCESS
                                                : MICROS_VFS_RESULT_MALFORMED,
                action
            );
            break;
        }
        blk_copy_str(vfs_blk_saved_name, sizeof(vfs_blk_saved_name), w->name);
        blk_copy_str(vfs_blk_saved_path, sizeof(vfs_blk_saved_path), w->path);
        micros_blk_crypt_zeroize(w, sizeof(*w));
        w->op = MICROS_BLKCTL_CRYPT_OPEN;
        w->index = free_slot;
        w->flags = MICROS_BLKCTL_FLAG_ACTIVE | (readonly ? MICROS_BLKCTL_FLAG_RDONLY : 0U);
        w->size_bytes = vfs_blk_hdr_scratch.data_blocks * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE;
        w->data_blocks = vfs_blk_hdr_scratch.data_blocks;
        w->tag_blocks = vfs_blk_hdr_scratch.tag_blocks;
        w->cipher_id = MICROS_BLK_CRYPT_CIPHER_CHACHA20_POLY1305;
        w->sector_size = MICROS_BLK_CRYPT_BLOCK_SIZE;
        blk_copy_str(w->name, sizeof(w->name), vfs_blk_saved_name);
        w->name_len = (uint32_t)blk_str_len(w->name, sizeof(w->name));
        blk_copy_str(w->path, sizeof(w->path), vfs_blk_saved_path);
        w->path_len = (uint32_t)blk_str_len(w->path, sizeof(w->path));
        err = blk_write_wire_reply(request, io, w, action);
        if (err != MICROS_VFS_CORE_OK || action->result != MICROS_VFS_RESULT_OK) {
            micros_blk_crypt_zeroize(master_key, sizeof(master_key));
            micros_blk_crypt_zeroize(&vfs_blk_hdr_scratch, sizeof(vfs_blk_hdr_scratch));
            if (!backed_by_loop && b_vref != 0U) {
                (void)vfs_release_vnode_reference(state, (size_t)(b_vref - 1U), io);
            }
            break;
        }
        struct micros_vfs_crypt_dev *c = &state->crypts[free_slot];

        vfs_zero_bytes(c, sizeof(*c));
        c->in_use = 1U;
        c->readonly = readonly ? 1U : 0U;
        c->backing_is_loop = backed_by_loop ? 1U : 0U;
        c->backing_loop_slot = backed_by_loop ? loop_slot : 0U;
        c->backing_mount_id = b_mid;
        c->backing_vnode = b_vref;
        c->backing_node = b_node;
        c->backing_blocks = vfs_blk_hdr_scratch.backing_blocks;
        c->tag_blocks = vfs_blk_hdr_scratch.tag_blocks;
        c->data_blocks = vfs_blk_hdr_scratch.data_blocks;
        vfs_copy_bytes(c->uuid, vfs_blk_hdr_scratch.uuid, MICROS_BLK_CRYPT_UUID_BYTES);
        vfs_copy_bytes(c->master_key, master_key, MICROS_BLK_CRYPT_KEY_BYTES);
        blk_copy_str(c->name, sizeof(c->name), vfs_blk_saved_name);
        blk_copy_str(c->backing_path, sizeof(c->backing_path), vfs_blk_saved_path);
        if (backed_by_loop) {
            ++state->loops[loop_slot].crypt_refs;
        }
        micros_blk_crypt_zeroize(master_key, sizeof(master_key));
        micros_blk_crypt_zeroize(&vfs_blk_hdr_scratch, sizeof(vfs_blk_hdr_scratch));
        break;
    }
    case MICROS_BLKCTL_CRYPT_CLOSE: {
        if (!blk_wire_str_valid(w->name, w->name_len, sizeof(w->name)) || w->name_len == 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        }
        uint32_t found = MICROS_VFS_CRYPT_CAPACITY;

        for (uint32_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
            if (state->crypts[i].in_use != 0U && blk_str_eq(state->crypts[i].name, w->name)) {
                found = i;
                break;
            }
        }
        if (found >= MICROS_VFS_CRYPT_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
            break;
        }
        struct micros_vfs_crypt_dev *c = &state->crypts[found];

        if (c->open_refs > 0U || c->mounted != 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            break;
        }
        (void)vfs_blk_sync_dev(state, io, true, (uint8_t)found);
        bool was_loop = c->backing_is_loop != 0U;
        uint8_t lslot = c->backing_loop_slot;
        uint16_t vref = c->backing_vnode;

        micros_blk_crypt_zeroize(c, sizeof(*c));
        micros_blk_crypt_zeroize(vfs_blk_io_buf, sizeof(vfs_blk_io_buf));
        micros_blk_crypt_zeroize(vfs_blk_user_buf, sizeof(vfs_blk_user_buf));
        micros_blk_crypt_zeroize(vfs_blk_grant_page, sizeof(vfs_blk_grant_page));
        micros_blk_crypt_zeroize(vfs_blk_ct_buf, sizeof(vfs_blk_ct_buf));
        micros_blk_crypt_zeroize(vfs_blk_tag_buf, sizeof(vfs_blk_tag_buf));
        if (was_loop && lslot < MICROS_VFS_LOOP_CAPACITY && state->loops[lslot].crypt_refs > 0U) {
            --state->loops[lslot].crypt_refs;
        } else if (!was_loop && vref != 0U) {
            err = vfs_release_vnode_reference(state, (size_t)(vref - 1U), io);
            if (err != MICROS_VFS_CORE_OK) {
                break;
            }
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        break;
    }
    case MICROS_BLKCTL_CRYPT_STATUS: {
        if (!blk_wire_str_valid(w->name, w->name_len, sizeof(w->name)) || w->name_len == 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        }
        uint32_t found = MICROS_VFS_CRYPT_CAPACITY;

        for (uint32_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
            if (state->crypts[i].in_use != 0U && blk_str_eq(state->crypts[i].name, w->name)) {
                found = i;
                break;
            }
        }
        if (found >= MICROS_VFS_CRYPT_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
            break;
        }
        const struct micros_vfs_crypt_dev *c = &state->crypts[found];

        micros_blk_crypt_zeroize(w, sizeof(*w));
        w->op = MICROS_BLKCTL_CRYPT_STATUS;
        w->index = found;
        w->flags = MICROS_BLKCTL_FLAG_ACTIVE
            | (c->readonly != 0U ? MICROS_BLKCTL_FLAG_RDONLY : 0U)
            | (c->mounted != 0U ? MICROS_BLKCTL_FLAG_MOUNTED : 0U);
        w->size_bytes = c->data_blocks * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE;
        w->data_blocks = c->data_blocks;
        w->tag_blocks = c->tag_blocks;
        w->cipher_id = MICROS_BLK_CRYPT_CIPHER_CHACHA20_POLY1305;
        w->sector_size = MICROS_BLK_CRYPT_BLOCK_SIZE;
        w->reads = c->reads;
        w->writes = c->writes;
        w->auth_failures = c->auth_failures;
        blk_copy_str(w->name, sizeof(w->name), c->name);
        w->name_len = (uint32_t)blk_str_len(w->name, sizeof(w->name));
        blk_copy_str(w->path, sizeof(w->path), c->backing_path);
        w->path_len = (uint32_t)blk_str_len(w->path, sizeof(w->path));
        err = blk_write_wire_reply(request, io, w, action);
        break;
    }
    case MICROS_BLKCTL_RESCAN: {
        enum micros_vfs_blk_dev_kind kind = MICROS_VFS_BLK_DEV_NONE;
        uint8_t slot = 0U;
        enum micros_vfs_result uv_res = MICROS_VFS_RESULT_OK;

        if (!blk_wire_str_valid(w->path, w->path_len, sizeof(w->path)) || w->path_len == 0U) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            break;
        }
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request,
                (const uint8_t *)w->path, w->path_len + 1U, MICROS_UNVEIL_READ, io, &uv_res
            )) {
            vfs_prepare_result(request, uv_res, action);
            break;
        }
        if (!vfs_blk_resolve_dev_path_ex(state, w->path, &kind, &slot)
            || (kind != MICROS_VFS_BLK_DEV_VDISK && kind != MICROS_VFS_BLK_DEV_LOOP)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
            break;
        }
        if (vfs_blk_dev_is_busy_for_mount(state, kind, slot)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            break;
        }
        blk_scan_partitions(state, io, kind, slot);
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        break;
    }
    default:
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        break;
    }

done:
    micros_blk_crypt_zeroize(w, sizeof(*w));
    return err;
}

/* ---------- /proc/blk Read-Only Formatter (Never Exposes Keys) ---------- */

size_t vfs_blk_format_proc_blk(
    const struct micros_vfs_state *state,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    pos = blk_append_str(
        buf, cap, pos,
        "#kind\tname\tstate\tsize_bytes\tbacking\tflags\treads\twrites\tauth_fails\n"
    );
    if (state == NULL) {
        return pos;
    }
    for (uint32_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        const struct micros_vfs_loop_dev *lp = &state->loops[i];

        if (lp->in_use == 0U) {
            continue;
        }
        pos = blk_append_str(buf, cap, pos, "loop\tloop");
        pos = blk_append_u64(buf, cap, pos, i);
        pos = blk_append_str(buf, cap, pos, "\tattached\t");
        pos = blk_append_u64(buf, cap, pos, lp->size_bytes);
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_str(buf, cap, pos, lp->backing_path);
        pos = blk_append_str(buf, cap, pos, lp->readonly != 0U ? "\tro" : "\trw");
        if (lp->mounted != 0U) {
            pos = blk_append_str(buf, cap, pos, ",mounted");
        }
        if (lp->crypt_refs > 0U) {
            pos = blk_append_str(buf, cap, pos, ",mapped");
        }
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_u64(buf, cap, pos, lp->reads);
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_u64(buf, cap, pos, lp->writes);
        pos = blk_append_str(buf, cap, pos, "\t0\n");
    }
    for (uint32_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        const struct micros_vfs_crypt_dev *c = &state->crypts[i];

        if (c->in_use == 0U) {
            continue;
        }
        pos = blk_append_str(buf, cap, pos, "crypt\t");
        pos = blk_append_str(buf, cap, pos, c->name);
        pos = blk_append_str(buf, cap, pos, "\tactive\t");
        pos = blk_append_u64(
            buf, cap, pos, c->data_blocks * (uint64_t)MICROS_BLK_CRYPT_BLOCK_SIZE
        );
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_str(buf, cap, pos, c->backing_path);
        pos = blk_append_str(
            buf, cap, pos,
            c->readonly != 0U ? "\tro,chacha20-poly1305" : "\trw,chacha20-poly1305"
        );
        if (c->mounted != 0U) {
            pos = blk_append_str(buf, cap, pos, ",mounted");
        }
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_u64(buf, cap, pos, c->reads);
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_u64(buf, cap, pos, c->writes);
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_u64(buf, cap, pos, c->auth_failures);
        pos = blk_append_str(buf, cap, pos, "\n");
    }
    for (uint32_t i = 0U; i < MICROS_VFS_VDISK_CAPACITY; ++i) {
        const struct micros_vfs_vdisk_dev *vd = &state->vdisks[i];

        if (vd->in_use == 0U) {
            continue;
        }
        char vname[4] = {'v', 'd', (char)vd->name_letter, '\0'};
        pos = blk_append_str(buf, cap, pos, "vdisk\t");
        pos = blk_append_str(buf, cap, pos, vname);
        pos = blk_append_str(buf, cap, pos, "\tonline\t");
        pos = blk_append_u64(buf, cap, pos, vd->capacity_sectors * (uint64_t)MICROS_BLK_SECTOR_SIZE);
        pos = blk_append_str(buf, cap, pos, "\tvirtio-blk[slot=");
        pos = blk_append_u64(buf, cap, pos, vd->slot_index);
        pos = blk_append_str(buf, cap, pos, "]");
        pos = blk_append_str(buf, cap, pos, vd->readonly != 0U ? "\tro" : "\trw");
        if (vd->mounted != 0U) {
            pos = blk_append_str(buf, cap, pos, ",mounted");
        }
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_u64(buf, cap, pos, vfs_vdisk_reads[i]);
        pos = blk_append_str(buf, cap, pos, "\t");
        pos = blk_append_u64(buf, cap, pos, vfs_vdisk_writes[i]);
        pos = blk_append_str(buf, cap, pos, "\t0\n");
    }
    for (uint8_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
        const struct micros_vfs_part_dev *pd = &state->parts[i];

        if (pd->in_use == 0U) {
            continue;
        }
        char pname[16];
        vfs_blk_format_part_name(state, i, pname, sizeof(pname));
        pos = blk_append_str(buf, cap, pos, "part\t");
        pos = blk_append_str(buf, cap, pos, pname);
        pos = blk_append_str(
            buf, cap, pos,
            pd->scheme == MICROS_BLK_PART_GPT ? "\tgpt\t" : "\tmbr\t"
        );
        pos = blk_append_u64(buf, cap, pos, pd->sector_count * (uint64_t)MICROS_BLK_SECTOR_SIZE);
        pos = blk_append_str(buf, cap, pos, "\tlba=");
        pos = blk_append_u64(buf, cap, pos, pd->start_lba);
        pos = blk_append_str(
            buf, cap, pos,
            vfs_blk_dev_is_readonly_ex(state, MICROS_VFS_BLK_DEV_PART, i) ? "\tro" : "\trw"
        );
        if (pd->mounted != 0U) {
            pos = blk_append_str(buf, cap, pos, ",mounted");
        }
        pos = blk_append_str(buf, cap, pos, "\t0\t0\t0\n");
    }
    return pos;
}

bool vfs_blk_quiesce_unmounted(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    bool detached = false;

    for (uint8_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        struct micros_vfs_crypt_dev *c = &state->crypts[i];

        if (c->in_use == 0U || c->mounted != 0U) {
            continue;
        }
        (void)vfs_blk_sync_dev(state, io, true, i);
        bool was_loop = c->backing_is_loop != 0U;
        uint8_t lslot = c->backing_loop_slot;
        uint16_t vref = c->backing_vnode;

        micros_blk_crypt_zeroize(c, sizeof(*c));
        if (was_loop && lslot < MICROS_VFS_LOOP_CAPACITY && state->loops[lslot].crypt_refs > 0U) {
            --state->loops[lslot].crypt_refs;
        } else if (!was_loop && vref != 0U) {
            (void)vfs_release_vnode_reference(state, (size_t)(vref - 1U), io);
        }
        detached = true;
    }
    for (uint8_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        struct micros_vfs_loop_dev *lp = &state->loops[i];

        if (lp->in_use == 0U || lp->mounted != 0U || lp->crypt_refs > 0U
            || blk_parent_has_busy_parts(state, MICROS_VFS_BLK_DEV_LOOP, i)) {
            continue;
        }
        uint16_t vref = lp->backing_vnode;

        (void)backing_node_sync(state, io, lp->backing_node);
        blk_clear_child_parts(state, MICROS_VFS_BLK_DEV_LOOP, i);
        vfs_zero_bytes(lp, sizeof(*lp));
        if (vref != 0U) {
            (void)vfs_release_vnode_reference(state, (size_t)(vref - 1U), io);
        }
        detached = true;
    }
    return detached;
}

enum micros_vfs_core_error vfs_blk_quiesce_all(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    for (uint8_t i = 0U; i < MICROS_VFS_MFS_BLK_CAPACITY; ++i) {
        if (state->mfs_vols[i].in_use != 0U) {
            (void)vfs_mfs_blk_unmount(state, io, i);
        }
    }
    for (uint8_t i = 0U; i < MICROS_VFS_VFAT_CAPACITY; ++i) {
        if (state->vfat_vols[i].in_use != 0U) {
            (void)vfs_vfat_unmount(state, io, i);
        }
    }
    for (uint8_t i = 0U; i < MICROS_VFS_EXT2_CAPACITY; ++i) {
        if (state->ext2_vols[i].in_use != 0U) {
            (void)vfs_ext2_unmount(state, io, i);
        }
    }
    for (uint8_t i = 0U; i < MICROS_VFS_VDISK_CAPACITY; ++i) {
        if (state->vdisks[i].in_use != 0U) {
            (void)vfs_blk_sync_dev_ex(state, io, MICROS_VFS_BLK_DEV_VDISK, i);
        }
    }
    (void)vfs_blk_quiesce_unmounted(state, io);
    micros_blk_crypt_zeroize(vfs_blk_io_buf, sizeof(vfs_blk_io_buf));
    micros_blk_crypt_zeroize(vfs_blk_sec_buf, sizeof(vfs_blk_sec_buf));
    micros_blk_crypt_zeroize(vfs_blk_user_buf, sizeof(vfs_blk_user_buf));
    micros_blk_crypt_zeroize(vfs_blk_grant_page, sizeof(vfs_blk_grant_page));
    micros_blk_crypt_zeroize(vfs_blk_ct_buf, sizeof(vfs_blk_ct_buf));
    micros_blk_crypt_zeroize(vfs_blk_tag_buf, sizeof(vfs_blk_tag_buf));
    return MICROS_VFS_CORE_OK;
}

bool vfs_blk_mount_has_pinned(const struct micros_vfs_state *state, uint8_t mount_id)
{
    if (state == NULL) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        if (state->loops[i].in_use != 0U && state->loops[i].backing_mount_id == mount_id) {
            return true;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        if (state->crypts[i].in_use != 0U && state->crypts[i].backing_is_loop == 0U
            && state->crypts[i].backing_mount_id == mount_id) {
            return true;
        }
    }
    return false;
}

bool vfs_blk_state_is_valid(const struct micros_vfs_state *state)
{
    if (state == NULL) {
        return false;
    }
    uint32_t expected_loop_open[MICROS_VFS_LOOP_CAPACITY];
    uint32_t expected_crypt_open[MICROS_VFS_CRYPT_CAPACITY];
    uint32_t expected_vdisk_open[MICROS_VFS_VDISK_CAPACITY];
    uint32_t expected_part_open[MICROS_VFS_PART_CAPACITY];
    uint32_t expected_loop_crypt[MICROS_VFS_LOOP_CAPACITY];

    vfs_zero_bytes(expected_loop_open, sizeof(expected_loop_open));
    vfs_zero_bytes(expected_crypt_open, sizeof(expected_crypt_open));
    vfs_zero_bytes(expected_vdisk_open, sizeof(expected_vdisk_open));
    vfs_zero_bytes(expected_part_open, sizeof(expected_part_open));
    vfs_zero_bytes(expected_loop_crypt, sizeof(expected_loop_crypt));

    for (size_t f = 0U; f < MICROS_VFS_OPEN_FILE_CAPACITY; ++f) {
        const struct micros_vfs_open_file *of = &state->open_files[f];

        if (of->state != MICROS_VFS_OPEN_FILE_ACTIVE || of->kind != MICROS_VFS_OBJECT_VIRTUAL) {
            continue;
        }
        if (of->virt_subkind == MICROS_VFS_VIRT_SUB_LOOP) {
            if (of->special >= MICROS_VFS_LOOP_CAPACITY || state->loops[of->special].in_use == 0U) {
                return false;
            }
            ++expected_loop_open[of->special];
        } else if (of->virt_subkind == MICROS_VFS_VIRT_SUB_CRYPT) {
            if (of->special >= MICROS_VFS_CRYPT_CAPACITY || state->crypts[of->special].in_use == 0U) {
                return false;
            }
            ++expected_crypt_open[of->special];
        } else if (of->virt_subkind == MICROS_VFS_VIRT_SUB_VDISK) {
            if (of->special >= MICROS_VFS_VDISK_CAPACITY || state->vdisks[of->special].in_use == 0U) {
                return false;
            }
            ++expected_vdisk_open[of->special];
        } else if (of->virt_subkind == MICROS_VFS_VIRT_SUB_PART) {
            if (of->special >= MICROS_VFS_PART_CAPACITY || state->parts[of->special].in_use == 0U) {
                return false;
            }
            ++expected_part_open[of->special];
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        const struct micros_vfs_crypt_dev *c = &state->crypts[i];

        if (c->in_use == 0U) {
            if (!vfs_bytes_are_zero(c, sizeof(*c))) {
                return false;
            }
            continue;
        }
        if (c->open_refs != expected_crypt_open[i] || c->data_blocks == 0U || c->name[0] == '\0') {
            return false;
        }
        if (c->backing_is_loop != 0U) {
            if (c->backing_loop_slot >= MICROS_VFS_LOOP_CAPACITY
                || state->loops[c->backing_loop_slot].in_use == 0U
                || c->backing_vnode != 0U) {
                return false;
            }
            ++expected_loop_crypt[c->backing_loop_slot];
        } else {
            if (!vfs_reference_is_valid(c->backing_vnode, MICROS_VFS_VNODE_CAPACITY)
                || state->vnodes[c->backing_vnode - 1U].state != MICROS_VFS_VNODE_ACTIVE
                || state->vnodes[c->backing_vnode - 1U].node != c->backing_node
                || c->backing_mount_id >= MICROS_VFS_MOUNT_CAPACITY
                || state->mounts[c->backing_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE) {
                return false;
            }
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        const struct micros_vfs_loop_dev *lp = &state->loops[i];

        if (lp->in_use == 0U) {
            if (!vfs_bytes_are_zero(lp, sizeof(*lp))) {
                return false;
            }
            continue;
        }
        if (lp->open_refs != expected_loop_open[i]
            || lp->crypt_refs != expected_loop_crypt[i]
            || lp->size_bytes < MICROS_BLK_CRYPT_BLOCK_SIZE
            || (lp->size_bytes % MICROS_BLK_CRYPT_BLOCK_SIZE) != 0U
            || !vfs_reference_is_valid(lp->backing_vnode, MICROS_VFS_VNODE_CAPACITY)
            || state->vnodes[lp->backing_vnode - 1U].state != MICROS_VFS_VNODE_ACTIVE
            || state->vnodes[lp->backing_vnode - 1U].node != lp->backing_node
            || lp->backing_mount_id >= MICROS_VFS_MOUNT_CAPACITY
            || state->mounts[lp->backing_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_VDISK_CAPACITY; ++i) {
        const struct micros_vfs_vdisk_dev *vd = &state->vdisks[i];

        if (vd->in_use == 0U) {
            if (!vfs_bytes_are_zero(vd, sizeof(*vd))) {
                return false;
            }
            continue;
        }
        if (vd->open_refs != expected_vdisk_open[i] || vd->capacity_sectors == 0U
            || vd->name_letter < 'a' || vd->name_letter > 'e') {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
        const struct micros_vfs_part_dev *pd = &state->parts[i];

        if (pd->in_use == 0U) {
            if (!vfs_bytes_are_zero(pd, sizeof(*pd))) {
                return false;
            }
            continue;
        }
        uint64_t pbytes = vfs_blk_dev_size_bytes_ex(
            state, (enum micros_vfs_blk_dev_kind)pd->parent_kind, pd->parent_slot
        );
        uint64_t psecs = pbytes / MICROS_BLK_SECTOR_SIZE;

        if (pd->open_refs != expected_part_open[i]
            || pd->part_number == 0U || pd->part_number > MICROS_BLK_PART_MAX
            || pd->sector_count == 0U
            || pd->start_lba >= psecs || pd->sector_count > psecs - pd->start_lba) {
            return false;
        }
    }
    uint32_t expected_loop_mounted[MICROS_VFS_LOOP_CAPACITY];
    uint32_t expected_crypt_mounted[MICROS_VFS_CRYPT_CAPACITY];
    uint32_t expected_vdisk_mounted[MICROS_VFS_VDISK_CAPACITY];
    uint32_t expected_part_mounted[MICROS_VFS_PART_CAPACITY];

    vfs_zero_bytes(expected_loop_mounted, sizeof(expected_loop_mounted));
    vfs_zero_bytes(expected_crypt_mounted, sizeof(expected_crypt_mounted));
    vfs_zero_bytes(expected_vdisk_mounted, sizeof(expected_vdisk_mounted));
    vfs_zero_bytes(expected_part_mounted, sizeof(expected_part_mounted));

    #define ACCOUNT_BLK_MOUNT(kind_val, slot_val) \
        do { \
            uint8_t _k = (kind_val); \
            uint8_t _s = (slot_val); \
            if (_k == MICROS_VFS_BLK_DEV_LOOP) { \
                if (_s >= MICROS_VFS_LOOP_CAPACITY || state->loops[_s].in_use == 0U || state->loops[_s].mounted == 0U) { \
                    return false; \
                } \
                ++expected_loop_mounted[_s]; \
            } else if (_k == MICROS_VFS_BLK_DEV_CRYPT) { \
                if (_s >= MICROS_VFS_CRYPT_CAPACITY || state->crypts[_s].in_use == 0U || state->crypts[_s].mounted == 0U) { \
                    return false; \
                } \
                ++expected_crypt_mounted[_s]; \
            } else if (_k == MICROS_VFS_BLK_DEV_VDISK) { \
                if (_s >= MICROS_VFS_VDISK_CAPACITY || state->vdisks[_s].in_use == 0U || state->vdisks[_s].mounted == 0U) { \
                    return false; \
                } \
                ++expected_vdisk_mounted[_s]; \
            } else if (_k == MICROS_VFS_BLK_DEV_PART) { \
                if (_s >= MICROS_VFS_PART_CAPACITY || state->parts[_s].in_use == 0U || state->parts[_s].mounted == 0U) { \
                    return false; \
                } \
                ++expected_part_mounted[_s]; \
            } else { \
                return false; \
            } \
        } while (0)

    for (size_t i = 0U; i < MICROS_VFS_MFS_BLK_CAPACITY; ++i) {
        const struct micros_vfs_mfs_blk_vol *v = &state->mfs_vols[i];

        if (v->in_use == 0U) {
            if (!vfs_bytes_are_zero(v, sizeof(*v))) {
                return false;
            }
            continue;
        }
        if (v->mount_id == 0U || v->mount_id >= MICROS_VFS_MOUNT_CAPACITY
            || state->mounts[v->mount_id].kind != MICROS_VFS_MOUNT_KIND_MFS_BLK
            || state->mounts[v->mount_id].tmpfs_slot != i) {
            return false;
        }
        ACCOUNT_BLK_MOUNT(v->dev_kind, v->dev_slot);
    }
    for (size_t i = 0U; i < MICROS_VFS_VFAT_CAPACITY; ++i) {
        const struct micros_vfs_vfat_vol *v = &state->vfat_vols[i];

        if (v->in_use == 0U) {
            if (!vfs_bytes_are_zero(v, sizeof(*v))) {
                return false;
            }
            continue;
        }
        if (v->mount_id == 0U || v->mount_id >= MICROS_VFS_MOUNT_CAPACITY
            || state->mounts[v->mount_id].kind != MICROS_VFS_MOUNT_KIND_VFAT
            || state->mounts[v->mount_id].tmpfs_slot != i) {
            return false;
        }
        ACCOUNT_BLK_MOUNT(v->dev_kind, v->dev_slot);
    }
    for (size_t i = 0U; i < MICROS_VFS_EXT2_CAPACITY; ++i) {
        const struct micros_vfs_ext2_vol *v = &state->ext2_vols[i];

        if (v->in_use == 0U) {
            if (!vfs_bytes_are_zero(v, sizeof(*v))) {
                return false;
            }
            continue;
        }
        if (v->mount_id == 0U || v->mount_id >= MICROS_VFS_MOUNT_CAPACITY
            || state->mounts[v->mount_id].kind != MICROS_VFS_MOUNT_KIND_EXT2
            || state->mounts[v->mount_id].tmpfs_slot != i) {
            return false;
        }
        ACCOUNT_BLK_MOUNT(v->dev_kind, v->dev_slot);
    }
    #undef ACCOUNT_BLK_MOUNT

    for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        if (state->loops[i].in_use != 0U && state->loops[i].mounted != expected_loop_mounted[i]) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        if (state->crypts[i].in_use != 0U && state->crypts[i].mounted != expected_crypt_mounted[i]) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_VDISK_CAPACITY; ++i) {
        if (state->vdisks[i].in_use != 0U && state->vdisks[i].mounted != expected_vdisk_mounted[i]) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_PART_CAPACITY; ++i) {
        if (state->parts[i].in_use != 0U && state->parts[i].mounted != expected_part_mounted[i]) {
            return false;
        }
    }
    return true;
}
