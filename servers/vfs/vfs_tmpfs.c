#include "servers/vfs/vfs_internal.h"

#include "micros/mfs.h"

static uint64_t tmpfs_make_node(uint8_t mount_id, uint32_t gen, uint16_t ino_idx)
{
    return MICROS_VFS_TMPFS_NODE_TAG
        | ((uint64_t)(mount_id & 0xfU) << 48)
        | ((uint64_t)gen << 16)
        | (uint64_t)(ino_idx + 1U);
}

bool vfs_node_is_tmpfs(uint64_t node)
{
    return (node & MICROS_VFS_TMPFS_NODE_TAG) != 0U;
}

uint8_t vfs_tmpfs_node_mount_id(uint64_t node)
{
    return (uint8_t)((node >> 48) & 0xfU);
}

static struct micros_vfs_tmpfs_inode *tmpfs_resolve_inode(
    struct micros_vfs_state *state,
    uint64_t node,
    uint16_t *ino_idx_out
)
{
    if (!vfs_node_is_tmpfs(node)) {
        return NULL;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(node);
    uint32_t gen = (uint32_t)((node >> 16) & UINT64_C(0xffffffff));
    uint32_t raw_ino = (uint32_t)(node & UINT64_C(0xffff));

    if (
        mid == 0U || mid >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[mid].kind != MICROS_VFS_MOUNT_KIND_TMPFS
        || gen == 0U || raw_ino == 0U || raw_ino > MICROS_VFS_TMPFS_INODE_CAPACITY
    ) {
        return NULL;
    }
    uint16_t idx = (uint16_t)(raw_ino - 1U);
    struct micros_vfs_tmpfs_inode *in = &state->tmpfs.inodes[idx];

    if (
        !in->in_use
        || in->fs_slot != state->mounts[mid].tmpfs_slot
        || in->generation != gen
    ) {
        return NULL;
    }
    if (ino_idx_out != NULL) {
        *ino_idx_out = idx;
    }
    return in;
}

bool vfs_tmpfs_node_is_valid(const struct micros_vfs_state *state, uint64_t node)
{
    if (state != NULL && vfs_node_is_tmpfs(node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(node);

        if (mid > 0U && mid < MICROS_VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_MFS_BLK) {
                return vfs_mfs_blk_node_is_valid(state, node);
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_9P) {
                return vfs_9p_node_is_valid(state, node);
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_VFAT) {
                return vfs_vfat_node_is_valid(state, node);
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_EXT2) {
                return vfs_ext2_node_is_valid(state, node);
            }
        }
    }
    return tmpfs_resolve_inode((struct micros_vfs_state *)state, node, NULL) != NULL;
}

static uint32_t tmpfs_next_gen(struct micros_vfs_tmpfs_instance *inst)
{
    if (inst->generation_counter == UINT32_MAX) {
        inst->generation_counter = 1U;
    } else {
        ++inst->generation_counter;
    }
    return inst->generation_counter;
}

static void tmpfs_free_inode_blocks(
    struct micros_vfs_state *state,
    struct micros_vfs_tmpfs_instance *inst,
    struct micros_vfs_tmpfs_inode *in,
    size_t start_block
)
{
    for (size_t b = start_block; b < MICROS_VFS_TMPFS_DIRECT_BLOCKS; ++b) {
        if (in->blocks[b] != 0U) {
            uint8_t blk = (uint8_t)(in->blocks[b] - 1U);

            if (blk < MICROS_VFS_TMPFS_BLOCK_CAPACITY && state->tmpfs.block_used[blk] != 0U) {
                state->tmpfs.block_used[blk] = 0U;
                vfs_zero_bytes(state->tmpfs.data_blocks[blk], MICROS_VFS_TRANSFER_MAX);
                if (inst->used_blocks > 0U) {
                    --inst->used_blocks;
                }
            }
            in->blocks[b] = 0U;
        }
    }
}

static void tmpfs_maybe_reclaim_inode(
    struct micros_vfs_state *state,
    struct micros_vfs_tmpfs_inode *in
)
{
    if (!in->in_use || in->nlink != 0U || in->open_refs != 0U) {
        return;
    }
    struct micros_vfs_tmpfs_instance *inst = &state->tmpfs.instances[in->fs_slot];

    tmpfs_free_inode_blocks(state, inst, in, 0U);
    vfs_zero_bytes(in, sizeof(*in));
    if (inst->used_inodes > 0U) {
        --inst->used_inodes;
    }
}

static bool tmpfs_alloc_block(
    struct micros_vfs_state *state,
    struct micros_vfs_tmpfs_instance *inst,
    uint8_t *block_ref_out
)
{
    if (inst->used_blocks >= inst->max_blocks) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_VFS_TMPFS_BLOCK_CAPACITY; ++i) {
        if (state->tmpfs.block_used[i] == 0U) {
            state->tmpfs.block_used[i] = 1U;
            vfs_zero_bytes(state->tmpfs.data_blocks[i], MICROS_VFS_TRANSFER_MAX);
            ++inst->used_blocks;
            *block_ref_out = (uint8_t)(i + 1U);
            return true;
        }
    }
    return false;
}

static bool tmpfs_alloc_inode(
    struct micros_vfs_state *state,
    uint8_t fs_slot,
    uint32_t mode,
    uint32_t uid,
    uint32_t gid,
    uint16_t parent_ino,
    uint16_t *idx_out
)
{
    struct micros_vfs_tmpfs_instance *inst = &state->tmpfs.instances[fs_slot];

    for (uint16_t i = 0U; i < MICROS_VFS_TMPFS_INODE_CAPACITY; ++i) {
        if (!state->tmpfs.inodes[i].in_use) {
            struct micros_vfs_tmpfs_inode *in = &state->tmpfs.inodes[i];

            vfs_zero_bytes(in, sizeof(*in));
            in->in_use = 1U;
            in->fs_slot = fs_slot;
            in->mode = mode;
            in->uid = uid;
            in->gid = gid;
            in->generation = tmpfs_next_gen(inst);
            in->parent_ino = parent_ino;
            in->nlink = vfs_mode_is_directory(mode) ? 2U : 1U;
            ++inst->used_inodes;
            *idx_out = i;
            return true;
        }
    }
    return false;
}

static bool tmpfs_bytes_eq(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0U; i < alen; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static struct micros_vfs_tmpfs_dirent *tmpfs_find_dirent(
    struct micros_vfs_state *state,
    uint8_t fs_slot,
    uint16_t parent_ino,
    const uint8_t *name,
    size_t name_len
)
{
    for (size_t i = 0U; i < MICROS_VFS_TMPFS_DIRENT_CAPACITY; ++i) {
        struct micros_vfs_tmpfs_dirent *de = &state->tmpfs.dirents[i];

        if (
            de->in_use && de->fs_slot == fs_slot && de->parent_ino == parent_ino
            && tmpfs_bytes_eq(de->name, de->name_len, name, name_len)
        ) {
            return de;
        }
    }
    return NULL;
}

static bool tmpfs_add_dirent(
    struct micros_vfs_state *state,
    uint8_t fs_slot,
    uint16_t parent_ino,
    uint16_t child_ino,
    const uint8_t *name,
    size_t name_len
)
{
    if (name_len == 0U || name_len > MICROS_VFS_NAME_MAX) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_VFS_TMPFS_DIRENT_CAPACITY; ++i) {
        struct micros_vfs_tmpfs_dirent *de = &state->tmpfs.dirents[i];

        if (!de->in_use) {
            vfs_zero_bytes(de, sizeof(*de));
            de->in_use = 1U;
            de->fs_slot = fs_slot;
            de->parent_ino = parent_ino;
            de->child_ino = child_ino;
            de->name_len = (uint8_t)name_len;
            vfs_copy_bytes(de->name, name, name_len);
            return true;
        }
    }
    return false;
}

static bool tmpfs_dir_is_empty(
    const struct micros_vfs_state *state,
    uint8_t fs_slot,
    uint16_t dir_ino
)
{
    for (size_t i = 0U; i < MICROS_VFS_TMPFS_DIRENT_CAPACITY; ++i) {
        const struct micros_vfs_tmpfs_dirent *de = &state->tmpfs.dirents[i];

        if (de->in_use && de->fs_slot == fs_slot && de->parent_ino == dir_ino) {
            return false;
        }
    }
    return true;
}

static bool tmpfs_dir_is_ancestor(
    const struct micros_vfs_state *state,
    uint16_t ancestor_ino,
    uint16_t node_ino
)
{
    uint16_t cur = node_ino;

    for (size_t step = 0U; step < MICROS_VFS_TMPFS_INODE_CAPACITY; ++step) {
        if (cur == ancestor_ino) {
            return true;
        }
        const struct micros_vfs_tmpfs_inode *in = &state->tmpfs.inodes[cur];

        if (!in->in_use || in->parent_ino == cur) {
            break;
        }
        cur = in->parent_ino;
    }
    return false;
}

bool vfs_tmpfs_create_instance(
    struct micros_vfs_state *state,
    uint8_t mount_id,
    uint32_t max_bytes,
    uint32_t root_mode,
    uint8_t *slot_out,
    uint64_t *root_node_out,
    uint32_t *mode_out
)
{
    uint32_t max_blocks;

    if (max_bytes == 0U) {
        max_bytes = MICROS_VFS_TMPFS_DEFAULT_BYTES;
    }
    max_blocks = (max_bytes + (MICROS_VFS_TRANSFER_MAX - 1U)) / MICROS_VFS_TRANSFER_MAX;
    if (max_blocks == 0U || max_blocks > MICROS_VFS_TMPFS_BLOCK_CAPACITY) {
        return false;
    }
    for (uint8_t s = 0U; s < MICROS_VFS_TMPFS_CAPACITY; ++s) {
        if (!state->tmpfs.instances[s].in_use) {
            struct micros_vfs_tmpfs_instance *inst = &state->tmpfs.instances[s];
            uint16_t root_ino = 0U;

            vfs_zero_bytes(inst, sizeof(*inst));
            inst->in_use = 1U;
            inst->mount_id = mount_id;
            inst->max_blocks = (uint16_t)max_blocks;
            if (!tmpfs_alloc_inode(
                    state, s, MICROS_RAMFS_MODE_DIRECTORY | (root_mode & MICROS_VFS_MODE_PERMISSIONS),
                    0U, 0U, 0U, &root_ino
                )) {
                vfs_zero_bytes(inst, sizeof(*inst));
                return false;
            }
            state->tmpfs.inodes[root_ino].parent_ino = root_ino;
            state->tmpfs.inodes[root_ino].open_refs = 1U;
            inst->root_ino = root_ino;
            *slot_out = s;
            *root_node_out = tmpfs_make_node(mount_id, state->tmpfs.inodes[root_ino].generation, root_ino);
            *mode_out = state->tmpfs.inodes[root_ino].mode;
            return true;
        }
    }
    return false;
}

bool vfs_tmpfs_resize_instance(
    struct micros_vfs_state *state,
    uint8_t fs_slot,
    uint32_t max_bytes
)
{
    if (fs_slot >= MICROS_VFS_TMPFS_CAPACITY || !state->tmpfs.instances[fs_slot].in_use) {
        return false;
    }
    uint32_t max_blocks = (max_bytes + (MICROS_VFS_TRANSFER_MAX - 1U)) / MICROS_VFS_TRANSFER_MAX;

    if (max_blocks == 0U || max_blocks > MICROS_VFS_TMPFS_BLOCK_CAPACITY) {
        return false;
    }
    if (max_blocks < state->tmpfs.instances[fs_slot].used_blocks) {
        return false;
    }
    state->tmpfs.instances[fs_slot].max_blocks = (uint16_t)max_blocks;
    return true;
}

void vfs_tmpfs_destroy_instance(struct micros_vfs_state *state, uint8_t fs_slot)
{
    if (fs_slot >= MICROS_VFS_TMPFS_CAPACITY || !state->tmpfs.instances[fs_slot].in_use) {
        return;
    }
    struct micros_vfs_tmpfs_instance *inst = &state->tmpfs.instances[fs_slot];

    for (size_t i = 0U; i < MICROS_VFS_TMPFS_DIRENT_CAPACITY; ++i) {
        if (state->tmpfs.dirents[i].in_use && state->tmpfs.dirents[i].fs_slot == fs_slot) {
            vfs_zero_bytes(&state->tmpfs.dirents[i], sizeof(state->tmpfs.dirents[i]));
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_TMPFS_INODE_CAPACITY; ++i) {
        struct micros_vfs_tmpfs_inode *in = &state->tmpfs.inodes[i];

        if (in->in_use && in->fs_slot == fs_slot) {
            tmpfs_free_inode_blocks(state, inst, in, 0U);
            vfs_zero_bytes(in, sizeof(*in));
        }
    }
    vfs_zero_bytes(inst, sizeof(*inst));
}

static void tmpfs_store_u32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xffU);
    dst[1] = (uint8_t)((v >> 8) & 0xffU);
    dst[2] = (uint8_t)((v >> 16) & 0xffU);
    dst[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void tmpfs_store_u64(uint8_t *dst, uint64_t v)
{
    tmpfs_store_u32(dst, (uint32_t)v);
    tmpfs_store_u32(dst + 4, (uint32_t)(v >> 32));
}

static void tmpfs_fill_node_response(
    uint8_t mount_id,
    uint16_t ino_idx,
    const struct micros_vfs_tmpfs_inode *in,
    struct micros_vfs_ramfs_response *resp
)
{
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->node = tmpfs_make_node(mount_id, in->generation, ino_idx);
    resp->mode = in->mode;
    resp->file_size = in->size;
    resp->position = (uint64_t)in->uid | ((uint64_t)in->gid << 32);
    resp->count = 0U;
}

static enum micros_vfs_backend_status tmpfs_handle_lookup(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t start_idx = 0U;
    uint16_t root_idx = 0U;
    struct micros_vfs_tmpfs_inode *cur = tmpfs_resolve_inode(state, req->start, &start_idx);

    if (cur == NULL || req->path == NULL || req->length < 2U) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(req->start);
    uint8_t fs_slot = cur->fs_slot;
    size_t len = (size_t)(req->length - 1U);
    size_t pos = 0U;
    uint16_t cur_idx = start_idx;

    if (req->path[0] != '/' && cur->nlink == 0U) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    if (req->root != 0U && vfs_node_is_tmpfs(req->root)) {
        struct micros_vfs_tmpfs_inode *rt = tmpfs_resolve_inode(state, req->root, &root_idx);

        if (rt == NULL || rt->fs_slot != fs_slot) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (req->path[0] != '/' && !tmpfs_dir_is_ancestor(state, root_idx, start_idx)) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
    }
    if (req->path[0] == '/') {
        cur_idx = (req->root != 0U && vfs_node_is_tmpfs(req->root))
            ? root_idx : state->tmpfs.instances[fs_slot].root_ino;
        cur = &state->tmpfs.inodes[cur_idx];
    }
    while (pos < len) {
        while (pos < len && req->path[pos] == '/') {
            ++pos;
        }
        if (pos == len) {
            break;
        }
        size_t cs = pos;

        while (pos < len && req->path[pos] != '/') {
            ++pos;
        }
        size_t clen = pos - cs;

        if (!vfs_mode_is_directory(cur->mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (cur->nlink == 0U) {
            resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
            return MICROS_VFS_BACKEND_OK;
        }
        if (clen > MICROS_VFS_NAME_MAX) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        if (clen == 1U && req->path[cs] == '.') {
            continue;
        }
        if (clen == 2U && req->path[cs] == '.' && req->path[cs + 1U] == '.') {
            uint64_t cur_handle = tmpfs_make_node(mid, cur->generation, cur_idx);

            if (cur_handle != req->root) {
                uint16_t pidx = cur->parent_ino;

                if (pidx >= MICROS_VFS_TMPFS_INODE_CAPACITY
                    || !state->tmpfs.inodes[pidx].in_use
                    || state->tmpfs.inodes[pidx].fs_slot != fs_slot) {
                    resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
                    return MICROS_VFS_BACKEND_OK;
                }
                cur_idx = pidx;
                cur = &state->tmpfs.inodes[cur_idx];
            }
            continue;
        }
        struct micros_vfs_tmpfs_dirent *de = tmpfs_find_dirent(
            state, fs_slot, cur_idx, &req->path[cs], clen
        );

        if (de == NULL) {
            resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
            return MICROS_VFS_BACKEND_OK;
        }
        cur_idx = de->child_ino;
        cur = &state->tmpfs.inodes[cur_idx];
        if (vfs_mode_is_symlink(cur->mode) && pos < len) {
            resp->result = MICROS_RAMFS_RESULT_SYMLINK;
            return MICROS_VFS_BACKEND_OK;
        }
    }
    if (cur->open_refs == UINT16_MAX) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    ++cur->open_refs;
    tmpfs_fill_node_response(mid, cur_idx, cur, resp);
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_create(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t parent_idx = 0U;
    struct micros_vfs_tmpfs_inode *parent = tmpfs_resolve_inode(state, req->node, &parent_idx);
    const uint8_t *name = req->path != NULL ? req->path : state->client_page;

    if (parent == NULL || req->length < 2U || req->length > MICROS_VFS_NAME_MAX + 1U) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (!vfs_mode_is_directory(parent->mode)) {
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    if (parent->nlink == 0U) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(req->node);
    uint8_t fs_slot = parent->fs_slot;
    size_t name_len = (size_t)(req->length - 1U);

    if (tmpfs_find_dirent(state, fs_slot, parent_idx, name, name_len) != NULL) {
        resp->result = MICROS_RAMFS_RESULT_EXISTS;
        return MICROS_VFS_BACKEND_OK;
    }
    uint16_t child_idx = 0U;

    if (!tmpfs_alloc_inode(state, fs_slot, req->mode, req->uid, req->gid, parent_idx, &child_idx)) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    if (!tmpfs_add_dirent(state, fs_slot, parent_idx, child_idx, name, name_len)) {
        state->tmpfs.inodes[child_idx].nlink = 0U;
        tmpfs_maybe_reclaim_inode(state, &state->tmpfs.inodes[child_idx]);
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    if (req->operation == MICROS_VFS_RAMFS_MKDIR && parent->nlink < UINT16_MAX) {
        ++parent->nlink;
    }
    if (req->operation == MICROS_VFS_RAMFS_CREATE) {
        state->tmpfs.inodes[child_idx].open_refs = 1U;
        tmpfs_fill_node_response(mid, child_idx, &state->tmpfs.inodes[child_idx], resp);
    } else {
        resp->result = MICROS_RAMFS_RESULT_OK;
    }
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_symlink(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t parent_idx = 0U;
    struct micros_vfs_tmpfs_inode *parent = tmpfs_resolve_inode(state, req->node, &parent_idx);
    const uint8_t *buf = req->path != NULL ? req->path : state->backend_page;

    if (parent == NULL || req->length < 2U || req->length > MICROS_VFS_NAME_MAX + 1U
        || req->count == 0U || req->count > MICROS_VFS_SYMLINK_MAX) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (!vfs_mode_is_directory(parent->mode)) {
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    if (parent->nlink == 0U) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    uint8_t fs_slot = parent->fs_slot;
    struct micros_vfs_tmpfs_instance *inst = &state->tmpfs.instances[fs_slot];
    size_t name_len = (size_t)(req->length - 1U);

    if (tmpfs_find_dirent(state, fs_slot, parent_idx, buf, name_len) != NULL) {
        resp->result = MICROS_RAMFS_RESULT_EXISTS;
        return MICROS_VFS_BACKEND_OK;
    }
    uint16_t child_idx = 0U;
    uint8_t blk_ref = 0U;

    if (!tmpfs_alloc_block(state, inst, &blk_ref)) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    if (!tmpfs_alloc_inode(
            state, fs_slot, MICROS_VFS_MODE_SYMLINK | UINT32_C(0777),
            req->uid, req->gid, parent_idx, &child_idx
        )) {
        state->tmpfs.block_used[blk_ref - 1U] = 0U;
        --inst->used_blocks;
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    struct micros_vfs_tmpfs_inode *child = &state->tmpfs.inodes[child_idx];

    child->blocks[0] = blk_ref;
    child->size = req->count;
    vfs_copy_bytes(state->tmpfs.data_blocks[blk_ref - 1U], buf + req->length, req->count);
    if (!tmpfs_add_dirent(state, fs_slot, parent_idx, child_idx, buf, name_len)) {
        child->nlink = 0U;
        tmpfs_maybe_reclaim_inode(state, child);
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    resp->result = MICROS_RAMFS_RESULT_OK;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_read_write(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t idx = 0U;
    struct micros_vfs_tmpfs_inode *in = tmpfs_resolve_inode(state, req->node, &idx);
    uint8_t *buf = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
    bool is_write = req->operation == MICROS_VFS_RAMFS_WRITE;

    if (in == NULL || req->count > MICROS_VFS_TRANSFER_MAX) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (is_write) {
        struct micros_vfs_tmpfs_instance *inst = &state->tmpfs.instances[in->fs_slot];
        uint64_t max_file = (uint64_t)MICROS_VFS_TMPFS_DIRECT_BLOCKS * MICROS_VFS_TRANSFER_MAX;

        if (req->file_offset > max_file || req->count > max_file - req->file_offset) {
            resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
            return MICROS_VFS_BACKEND_OK;
        }
        /* Preflight exact block requirement so cross-block writes are atomic (never short-write). */
        if (req->count > 0U) {
            size_t first_b = (size_t)(req->file_offset / MICROS_VFS_TRANSFER_MAX);
            size_t last_b = (size_t)((req->file_offset + req->count - 1U) / MICROS_VFS_TRANSFER_MAX);
            uint16_t needed = 0U;

            for (size_t b = first_b; b <= last_b; ++b) {
                if (in->blocks[b] == 0U) {
                    ++needed;
                }
            }
            if (needed > 0U) {
                uint16_t pool_free = 0U;

                if ((uint32_t)inst->used_blocks + (uint32_t)needed > (uint32_t)inst->max_blocks) {
                    resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
                    return MICROS_VFS_BACKEND_OK;
                }
                for (size_t p = 0U; p < MICROS_VFS_TMPFS_BLOCK_CAPACITY; ++p) {
                    if (!state->tmpfs.block_used[p]) {
                        if (++pool_free >= needed) {
                            break;
                        }
                    }
                }
                if (pool_free < needed) {
                    resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
                    return MICROS_VFS_BACKEND_OK;
                }
            }
        }
        size_t done = 0U;

        while (done < req->count) {
            uint64_t pos = req->file_offset + done;
            size_t bidx = (size_t)(pos / MICROS_VFS_TRANSFER_MAX);
            size_t boff = (size_t)(pos % MICROS_VFS_TRANSFER_MAX);
            size_t chunk = MICROS_VFS_TRANSFER_MAX - boff;

            if (chunk > req->count - done) {
                chunk = req->count - done;
            }
            if (in->blocks[bidx] == 0U) {
                if (!tmpfs_alloc_block(state, inst, &in->blocks[bidx])) {
                    return MICROS_VFS_BACKEND_INVARIANT;
                }
            }
            vfs_copy_bytes(
                &state->tmpfs.data_blocks[in->blocks[bidx] - 1U][boff],
                buf + done, chunk
            );
            done += chunk;
        }
        if (req->file_offset + done > in->size) {
            in->size = req->file_offset + done;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)done;
        resp->file_size = in->size;
        resp->position = req->file_offset + done;
        return MICROS_VFS_BACKEND_OK;
    }

    /* READ */
    uint64_t avail = req->file_offset < in->size ? (in->size - req->file_offset) : 0U;
    size_t want = avail < req->count ? (size_t)avail : (size_t)req->count;
    size_t done = 0U;

    while (done < want) {
        uint64_t pos = req->file_offset + done;
        size_t bidx = (size_t)(pos / MICROS_VFS_TRANSFER_MAX);
        size_t boff = (size_t)(pos % MICROS_VFS_TRANSFER_MAX);
        size_t chunk = MICROS_VFS_TRANSFER_MAX - boff;

        if (chunk > want - done) {
            chunk = want - done;
        }
        if (bidx < MICROS_VFS_TMPFS_DIRECT_BLOCKS && in->blocks[bidx] != 0U) {
            vfs_copy_bytes(
                buf + done,
                &state->tmpfs.data_blocks[in->blocks[bidx] - 1U][boff], chunk
            );
        } else {
            vfs_zero_bytes(buf + done, chunk);
        }
        done += chunk;
    }
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->count = (uint32_t)done;
    resp->file_size = in->size;
    resp->position = req->file_offset + done;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_getdents(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t dir_idx = 0U;
    struct micros_vfs_tmpfs_inode *dir = tmpfs_resolve_inode(state, req->node, &dir_idx);
    uint8_t *out = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
    size_t rec_size = MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
    uint64_t dir_end = vfs_node_directory_end(state, req->node);

    if (dir == NULL || !vfs_mode_is_directory(dir->mode) || req->count > MICROS_VFS_TRANSFER_MAX) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (dir->nlink == 0U) {
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = 0U;
        resp->position = dir_end;
        return MICROS_VFS_BACKEND_OK;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(req->node);
    uint8_t fs_slot = dir->fs_slot;
    uint64_t cursor = req->cursor;
    size_t written = 0U;
    size_t total_slots = 2U + MICROS_VFS_TMPFS_DIRENT_CAPACITY;

    while (cursor < total_slots && written + rec_size <= req->count) {
        const uint8_t *nm = NULL;
        size_t nlen = 0U;
        uint16_t target_idx = 0U;

        if (cursor == 0U) {
            nm = (const uint8_t *)".";
            nlen = 1U;
            target_idx = dir_idx;
        } else if (cursor == 1U) {
            nm = (const uint8_t *)"..";
            nlen = 2U;
            target_idx = dir->parent_ino;
        } else {
            const struct micros_vfs_tmpfs_dirent *de = &state->tmpfs.dirents[cursor - 2U];

            if (!de->in_use || de->fs_slot != fs_slot || de->parent_ino != dir_idx) {
                ++cursor;
                continue;
            }
            nm = de->name;
            nlen = de->name_len;
            target_idx = de->child_ino;
        }
        const struct micros_vfs_tmpfs_inode *tin = &state->tmpfs.inodes[target_idx];
        uint8_t *rec = out + written;

        vfs_zero_bytes(rec, rec_size);
        tmpfs_store_u64(rec + 0, tmpfs_make_node(mid, tin->generation, target_idx));
        tmpfs_store_u32(rec + 8, tin->mode);
        tmpfs_store_u32(rec + 12, (uint32_t)nlen);
        vfs_copy_bytes(rec + 16, nm, nlen);
        written += rec_size;
        ++cursor;
    }
    while (cursor < total_slots) {
        if (cursor < 2U) {
            break;
        }
        const struct micros_vfs_tmpfs_dirent *de = &state->tmpfs.dirents[cursor - 2U];

        if (de->in_use && de->fs_slot == fs_slot && de->parent_ino == dir_idx) {
            break;
        }
        ++cursor;
    }
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->count = (uint32_t)written;
    resp->position = cursor >= total_slots ? dir_end : cursor;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_unlink_rmdir(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t parent_idx = 0U;
    struct micros_vfs_tmpfs_inode *parent = tmpfs_resolve_inode(state, req->node, &parent_idx);
    const uint8_t *name = req->path != NULL ? req->path : state->client_page;
    bool is_rmdir = req->operation == MICROS_VFS_RAMFS_RMDIR;

    if (parent == NULL || req->length < 2U || req->length > MICROS_VFS_NAME_MAX + 1U) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (!vfs_mode_is_directory(parent->mode)) {
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    if (parent->nlink == 0U) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    size_t name_len = (size_t)(req->length - 1U);
    struct micros_vfs_tmpfs_dirent *de = tmpfs_find_dirent(
        state, parent->fs_slot, parent_idx, name, name_len
    );

    if (de == NULL) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    uint16_t child_idx = de->child_ino;
    struct micros_vfs_tmpfs_inode *child = &state->tmpfs.inodes[child_idx];

    if (is_rmdir) {
        if (!vfs_mode_is_directory(child->mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (!tmpfs_dir_is_empty(state, parent->fs_slot, child_idx)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_EMPTY;
            return MICROS_VFS_BACKEND_OK;
        }
        child->nlink = 0U;
        child->parent_ino = child_idx;
        if (parent->nlink > 2U) {
            --parent->nlink;
        }
    } else {
        if (vfs_mode_is_directory(child->mode)) {
            resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (child->nlink > 0U) {
            --child->nlink;
        }
    }
    vfs_zero_bytes(de, sizeof(*de));
    tmpfs_maybe_reclaim_inode(state, child);
    resp->result = MICROS_RAMFS_RESULT_OK;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_rename(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t old_pidx = 0U;
    uint16_t new_pidx = 0U;
    struct micros_vfs_tmpfs_inode *old_p = tmpfs_resolve_inode(state, req->start, &old_pidx);
    struct micros_vfs_tmpfs_inode *new_p = tmpfs_resolve_inode(state, req->root, &new_pidx);
    const uint8_t *buf = req->path != NULL ? req->path : state->client_page;

    if (old_p == NULL || new_p == NULL || old_p->fs_slot != new_p->fs_slot
        || req->length < 2U || req->length > MICROS_VFS_NAME_MAX + 1U
        || req->count < 2U || req->count > MICROS_VFS_NAME_MAX + 1U) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (!vfs_mode_is_directory(old_p->mode) || !vfs_mode_is_directory(new_p->mode)) {
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    if (old_p->nlink == 0U || new_p->nlink == 0U) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    size_t olen = (size_t)(req->length - 1U);
    size_t nlen = (size_t)(req->count - 1U);
    const uint8_t *oname = buf;
    const uint8_t *nname = buf + req->length;
    struct micros_vfs_tmpfs_dirent *src_de = tmpfs_find_dirent(
        state, old_p->fs_slot, old_pidx, oname, olen
    );

    if (src_de == NULL) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    struct micros_vfs_tmpfs_dirent *dst_de = tmpfs_find_dirent(
        state, new_p->fs_slot, new_pidx, nname, nlen
    );
    uint16_t src_idx = src_de->child_ino;
    struct micros_vfs_tmpfs_inode *src_in = &state->tmpfs.inodes[src_idx];

    if (dst_de == src_de) {
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    if (vfs_mode_is_directory(src_in->mode) && tmpfs_dir_is_ancestor(state, src_idx, new_pidx)) {
        resp->result = MICROS_RAMFS_RESULT_MALFORMED;
        return MICROS_VFS_BACKEND_OK;
    }
    if (dst_de != NULL) {
        uint16_t dst_idx = dst_de->child_ino;
        struct micros_vfs_tmpfs_inode *dst_in = &state->tmpfs.inodes[dst_idx];

        if (dst_idx == src_idx) {
            resp->result = MICROS_RAMFS_RESULT_OK;
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(src_in->mode) != vfs_mode_is_directory(dst_in->mode)) {
            resp->result = vfs_mode_is_directory(dst_in->mode)
                ? MICROS_RAMFS_RESULT_IS_DIRECTORY : MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(dst_in->mode)
            && !tmpfs_dir_is_empty(state, new_p->fs_slot, dst_idx)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_EMPTY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(dst_in->mode)) {
            dst_in->nlink = 0U;
            dst_in->parent_ino = dst_idx;
            if (new_p->nlink > 2U) {
                --new_p->nlink;
            }
        } else if (dst_in->nlink > 0U) {
            --dst_in->nlink;
        }
        dst_de->child_ino = src_idx;
        vfs_zero_bytes(src_de, sizeof(*src_de));
        tmpfs_maybe_reclaim_inode(state, dst_in);
    } else {
        src_de->parent_ino = new_pidx;
        src_de->name_len = (uint8_t)nlen;
        vfs_zero_bytes(src_de->name, sizeof(src_de->name));
        vfs_copy_bytes(src_de->name, nname, nlen);
    }
    if (vfs_mode_is_directory(src_in->mode) && old_pidx != new_pidx) {
        if (old_p->nlink > 2U) {
            --old_p->nlink;
        }
        if (new_p->nlink < UINT16_MAX) {
            ++new_p->nlink;
        }
        src_in->parent_ino = new_pidx;
    }
    resp->result = MICROS_RAMFS_RESULT_OK;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_link(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t parent_idx = 0U;
    uint16_t target_idx = 0U;
    struct micros_vfs_tmpfs_inode *parent = tmpfs_resolve_inode(state, req->node, &parent_idx);
    struct micros_vfs_tmpfs_inode *target = tmpfs_resolve_inode(state, req->start, &target_idx);
    const uint8_t *name = req->path != NULL ? req->path : state->client_page;

    if (parent == NULL || target == NULL || parent->fs_slot != target->fs_slot
        || req->length < 2U || req->length > MICROS_VFS_NAME_MAX + 1U) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (!vfs_mode_is_directory(parent->mode)) {
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    if (parent->nlink == 0U || target->nlink == 0U) {
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return MICROS_VFS_BACKEND_OK;
    }
    if (vfs_mode_is_directory(target->mode)) {
        resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    size_t name_len = (size_t)(req->length - 1U);

    if (tmpfs_find_dirent(state, parent->fs_slot, parent_idx, name, name_len) != NULL) {
        resp->result = MICROS_RAMFS_RESULT_EXISTS;
        return MICROS_VFS_BACKEND_OK;
    }
    if (target->nlink == UINT16_MAX
        || !tmpfs_add_dirent(state, parent->fs_slot, parent_idx, target_idx, name, name_len)) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    ++target->nlink;
    resp->result = MICROS_RAMFS_RESULT_OK;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status tmpfs_handle_truncate(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    uint16_t idx = 0U;
    struct micros_vfs_tmpfs_inode *in = tmpfs_resolve_inode(state, req->node, &idx);
    uint64_t new_size = req->file_offset;
    uint64_t max_file = (uint64_t)MICROS_VFS_TMPFS_DIRECT_BLOCKS * MICROS_VFS_TRANSFER_MAX;

    if (in == NULL) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (new_size > max_file) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    if (new_size < in->size) {
        size_t keep_blocks = (size_t)((new_size + (MICROS_VFS_TRANSFER_MAX - 1U))
                                      / MICROS_VFS_TRANSFER_MAX);
        struct micros_vfs_tmpfs_instance *inst = &state->tmpfs.instances[in->fs_slot];

        tmpfs_free_inode_blocks(state, inst, in, keep_blocks);
        if (keep_blocks > 0U && (new_size % MICROS_VFS_TRANSFER_MAX) != 0U) {
            uint8_t blk_ref = in->blocks[keep_blocks - 1U];

            if (blk_ref != 0U) {
                size_t tail_off = (size_t)(new_size % MICROS_VFS_TRANSFER_MAX);

                vfs_zero_bytes(
                    &state->tmpfs.data_blocks[blk_ref - 1U][tail_off],
                    MICROS_VFS_TRANSFER_MAX - tail_off
                );
            }
        }
    }
    in->size = new_size;
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->file_size = in->size;
    return MICROS_VFS_BACKEND_OK;
}

enum micros_vfs_backend_status vfs_tmpfs_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    if (state == NULL || req == NULL || resp == NULL) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    vfs_zero_bytes(resp, sizeof(*resp));
    switch (req->operation) {
    case MICROS_VFS_RAMFS_LOOKUP:
        return tmpfs_handle_lookup(state, req, resp);
    case MICROS_VFS_RAMFS_CREATE:
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
        return tmpfs_handle_create(state, req, resp);
    case MICROS_VFS_RAMFS_SYMLINK:
        return tmpfs_handle_symlink(state, req, resp);
    case MICROS_VFS_RAMFS_READLINK: {
        uint16_t idx = 0U;
        struct micros_vfs_tmpfs_inode *in = tmpfs_resolve_inode(state, req->node, &idx);
        uint8_t *dst = req->direct_buf != NULL ? req->direct_buf : state->backend_page;

        if (in == NULL || req->count == 0U) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (!vfs_mode_is_symlink(in->mode) || in->blocks[0] == 0U) {
            resp->result = MICROS_RAMFS_RESULT_MALFORMED;
            return MICROS_VFS_BACKEND_OK;
        }
        size_t copy_len = in->size < req->count ? (size_t)in->size : (size_t)req->count;

        vfs_copy_bytes(dst, state->tmpfs.data_blocks[in->blocks[0] - 1U], copy_len);
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)copy_len;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE:
        return tmpfs_handle_read_write(state, req, resp);
    case MICROS_VFS_RAMFS_GETDENTS:
        return tmpfs_handle_getdents(state, req, resp);
    case MICROS_VFS_RAMFS_PUTNODE: {
        uint16_t idx = 0U;
        struct micros_vfs_tmpfs_inode *in = tmpfs_resolve_inode(state, req->node, &idx);

        if (in == NULL || req->count == 0U || in->open_refs < req->count) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        in->open_refs = (uint16_t)(in->open_refs - req->count);
        tmpfs_maybe_reclaim_inode(state, in);
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR:
        return tmpfs_handle_unlink_rmdir(state, req, resp);
    case MICROS_VFS_RAMFS_RENAME:
        return tmpfs_handle_rename(state, req, resp);
    case MICROS_VFS_RAMFS_LINK:
        return tmpfs_handle_link(state, req, resp);
    case MICROS_VFS_RAMFS_TRUNCATE:
        return tmpfs_handle_truncate(state, req, resp);
    case MICROS_VFS_RAMFS_FSYNC:
        if (!vfs_tmpfs_node_is_valid(state, req->node)) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    case MICROS_VFS_RAMFS_SETATTR: {
        uint16_t idx = 0U;
        struct micros_vfs_tmpfs_inode *in = tmpfs_resolve_inode(state, req->node, &idx);

        if (in == NULL) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0U) {
            in->mode = (in->mode & MICROS_RAMFS_MODE_TYPE_MASK)
                | (req->mode & MICROS_VFS_MODE_PERMISSIONS);
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0U) {
            in->uid = req->uid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0U) {
            in->gid = req->gid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_ATIME) != 0U) {
            in->atime_ns = req->atime_ns;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0U) {
            in->mtime_ns = req->mtime_ns;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_CTIME) != 0U) {
            in->ctime_ns = req->ctime_ns;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_STAT_META: {
        uint16_t idx = 0U;
        struct micros_vfs_tmpfs_inode *in = tmpfs_resolve_inode(state, req->node, &idx);

        if (in == NULL) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = in->atime_ns;
        resp->file_size = in->mtime_ns;
        resp->position = in->ctime_ns;
        resp->count = in->nlink;
        resp->mode = in->mode;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_STATVFS: {
        uint8_t mid = vfs_tmpfs_node_mount_id(req->node);

        if (mid == 0U || mid >= MICROS_VFS_MOUNT_CAPACITY
            || state->mounts[mid].kind != MICROS_VFS_MOUNT_KIND_TMPFS) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        const struct micros_vfs_tmpfs_instance *inst =
            &state->tmpfs.instances[state->mounts[mid].tmpfs_slot];
        uint32_t pool_free = 0U;
        uint32_t free_inodes = 0U;

        for (size_t i = 0U; i < MICROS_VFS_TMPFS_BLOCK_CAPACITY; ++i) {
            if (state->tmpfs.block_used[i] == 0U) {
                ++pool_free;
            }
        }
        for (size_t i = 0U; i < MICROS_VFS_TMPFS_INODE_CAPACITY; ++i) {
            if (!state->tmpfs.inodes[i].in_use) {
                ++free_inodes;
            }
        }
        uint32_t quota_free = inst->max_blocks >= inst->used_blocks
            ? (uint32_t)(inst->max_blocks - inst->used_blocks) : 0U;
        uint32_t bfree = quota_free < pool_free ? quota_free : pool_free;
        uint32_t ftotal = (uint32_t)(inst->used_inodes + free_inodes);

        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = (uint64_t)MICROS_VFS_TRANSFER_MAX | ((uint64_t)inst->max_blocks << 32);
        resp->file_size = (uint64_t)bfree | ((uint64_t)bfree << 32);
        resp->position = (uint64_t)ftotal | ((uint64_t)free_inodes << 32);
        resp->count = MICROS_VFS_NAME_MAX;
        resp->mode = (uint32_t)(0x100U + mid);
        return MICROS_VFS_BACKEND_OK;
    }
    default:
        return MICROS_VFS_BACKEND_INVARIANT;
    }
}
