#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"

static enum mfs_result write_superblock(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    struct mfs_superblock *sb = &state->sb;

    sb->checksum = mfs_checksum(sb, offsetof(struct mfs_superblock, checksum));
    if (!request->backend->write_block(request->backend->context, MFS_SUPERBLOCK_BLOCK,
                                       (const uint8_t *)sb, true)) {
        state->failed = true;
        return MFS_RESULT_IO;
    }
    return MFS_RESULT_OK;
}

static bool superblock_valid(const struct mfs_state *state)
{
    const struct mfs_superblock *sb = &state->sb;

    return sb->magic == MFS_MAGIC && sb->version == MFS_ONDISK_VERSION
        && sb->block_size == MFS_BLOCK_SIZE && sb->total_blocks >= MFS_MIN_TOTAL_BLOCKS
        && sb->total_blocks <= MFS_MAX_TOTAL_BLOCKS
        && sb->total_blocks <= state->device_blocks && sb->inode_count == MFS_INODE_CAPACITY
        && sb->imap_block == MFS_IMAP_BLOCK && sb->zmap_block == MFS_ZMAP_BLOCK
        && sb->inode_table_block == MFS_INODE_TABLE_BLOCK
        && sb->first_data_block == MFS_FIRST_DATA_BLOCK
        && (sb->mount_state == MICROS_MFS_STATE_CLEAN || sb->mount_state == MICROS_MFS_STATE_DIRTY)
        && sb->commit_seq != 0 && mfs_bytes_are_zero(sb->reserved, sizeof(sb->reserved))
        && sb->checksum == mfs_checksum(sb, offsetof(struct mfs_superblock, checksum));
}

enum mfs_result mfs_mkfs(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    const struct mfs_backend *backend = request->backend;
    const uint8_t *payload = request->message->payload;
    uint64_t timestamp = mfs_read_u64_le(payload + 8);
    union mfs_block *imap;
    union mfs_block *zmap;
    struct mfs_disk_inode *root;
    enum mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 16, 32)) {
        return MFS_RESULT_MALFORMED;
    }
    if (state->mounted) {
        return MFS_RESULT_BUSY;
    }
    if (state->device_blocks > MFS_MAX_TOTAL_BLOCKS) {
        return MFS_RESULT_RANGE;
    }
    state->is_ext2 = false;
    if (!backend->read_block(backend->context, MFS_SUPERBLOCK_BLOCK, state->scratch.bytes)) {
        return MFS_RESULT_IO;
    }
    if (!mfs_bytes_are_zero(state->scratch.bytes, MFS_BLOCK_SIZE)) {
        return MFS_RESULT_EXISTS;
    }
    micros_runtime_memset(&state->sb, 0, sizeof(state->sb));
    state->sb.magic = MFS_MAGIC;
    state->sb.version = MFS_ONDISK_VERSION;
    state->sb.block_size = MFS_BLOCK_SIZE;
    state->sb.total_blocks = state->device_blocks;
    state->sb.inode_count = MFS_INODE_CAPACITY;
    state->sb.imap_block = MFS_IMAP_BLOCK;
    state->sb.zmap_block = MFS_ZMAP_BLOCK;
    state->sb.inode_table_block = MFS_INODE_TABLE_BLOCK;
    state->sb.first_data_block = MFS_FIRST_DATA_BLOCK;
    state->sb.mount_state = MICROS_MFS_STATE_CLEAN;
    state->sb.commit_seq = 1;
    state->block_alloc_hint = MFS_FIRST_DATA_BLOCK;
    mfs_invalidate_cache(state);
    micros_runtime_memset(state->metadata, 0, sizeof(state->metadata));
    micros_runtime_memset(state->scratch.bytes, 0, MFS_BLOCK_SIZE);
    /* Zero remaining empty inode-table blocks directly while block 0 is still zero. */
    for (uint32_t block = MFS_INODE_TABLE_BLOCK + 1; block < MFS_FIRST_DATA_BLOCK; ++block) {
        if (!backend->write_block(backend->context, block, state->scratch.bytes, false)) {
            return MFS_RESULT_IO;
        }
    }
    if (mfs_zero_block(request, MFS_IMAP_BLOCK) == NULL
        || mfs_zero_block(request, MFS_ZMAP_BLOCK) == NULL
        || mfs_zero_block(request, MFS_INODE_TABLE_BLOCK) == NULL) {
        return MFS_RESULT_IO;
    }
    imap = mfs_edit_block(request, MFS_IMAP_BLOCK);
    zmap = mfs_edit_block(request, MFS_ZMAP_BLOCK);
    root = mfs_edit_inode(request, MFS_ROOT_INODE);
    mfs_bitmap_set(imap->bytes, 0);
    mfs_bitmap_set(imap->bytes, MFS_ROOT_INODE);
    for (uint32_t block = 0; block < MFS_FIRST_DATA_BLOCK; ++block) {
        mfs_bitmap_set(zmap->bytes, block);
    }
    for (uint32_t block = mfs_data_end(state); block < state->sb.total_blocks; ++block) {
        mfs_bitmap_set(zmap->bytes, block);
    }
    micros_runtime_memset(root, 0, sizeof(*root));
    root->mode = MFS_MODE_DIRECTORY | 0755;
    root->generation = 1;
    root->nlink = 2;
    root->atime = timestamp;
    root->mtime = timestamp;
    root->ctime = timestamp;
    result = mfs_initialize_directory(request, MFS_ROOT_INODE, MFS_ROOT_INODE);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    /* The zero superblock keeps an interrupted format undiscoverable. */
    for (size_t i = 0; i < state->edit_count; ++i) {
        const struct mfs_edit *edit = &state->edits[i];

        if (!backend->write_block(backend->context, edit->target, edit->image.bytes, false)) {
            return MFS_RESULT_IO;
        }
    }
    micros_runtime_memset(state->scratch.bytes, 0, MFS_BLOCK_SIZE);
    if (!backend->write_block(backend->context, mfs_data_end(state), state->scratch.bytes, false)
        || !backend->flush(backend->context)) {
        return MFS_RESULT_IO;
    }
    result = write_superblock(request);
    state->edit_count = 0;
    request->reply.aux[0] = state->sb.total_blocks;
    request->reply.aux[1] = state->sb.inode_count;
    request->reply.value[0] = state->sb.commit_seq;
    return result;
}

enum mfs_result mfs_mount(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    const struct mfs_backend *backend = request->backend;
    enum mfs_result result;
    bool dirty;
    uint32_t mount_flags = mfs_read_u32_le(request->message->payload + 4);
    bool preserve_orphans = (mount_flags & MFS_MOUNT_REQ_LIVE_RECOVERY) != 0U;

    if (
        (mount_flags & ~MFS_MOUNT_REQ_LIVE_RECOVERY) != 0U
        || !mfs_bytes_are_zero(request->message->payload + 8, 40)
    ) {
        return MFS_RESULT_MALFORMED;
    }
    if (state->mounted) {
        return MFS_RESULT_BUSY;
    }
    if (!backend->read_block(backend->context, MFS_SUPERBLOCK_BLOCK, state->scratch.bytes)) {
        return MFS_RESULT_IO;
    }
    if (mfs_bytes_are_zero(state->scratch.bytes, MFS_BLOCK_SIZE)) {
        return MFS_RESULT_NOT_FOUND;
    }
    if (mfs_read_u32_le(state->scratch.bytes) != MFS_MAGIC) {
        uint16_t ext2_magic = (uint16_t)state->scratch.bytes[EXT2_SUPER_OFFSET + 56]
            | ((uint16_t)state->scratch.bytes[EXT2_SUPER_OFFSET + 57] << 8);

        if (ext2_magic == EXT2_MAGIC) {
            return ext2_root_mount(request, state->scratch.bytes);
        }
        return MFS_RESULT_CORRUPT;
    }
    state->is_ext2 = false;
    micros_runtime_memcpy(&state->sb, state->scratch.bytes, sizeof(state->sb));
    if (!superblock_valid(state)) {
        return MFS_RESULT_CORRUPT;
    }
    if (state->sb.mount_generation == UINT64_MAX || state->sb.commit_seq == UINT64_MAX) {
        return MFS_RESULT_RANGE;
    }
    dirty = state->sb.mount_state == MICROS_MFS_STATE_DIRTY;
    mfs_invalidate_cache(state);
    if (!mfs_load_metadata(request)) {
        return MFS_RESULT_IO;
    }
    result = mfs_replay(request);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    result = mfs_check_volume(request, dirty, preserve_orphans);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    state->sb.mount_state = MICROS_MFS_STATE_DIRTY;
    ++state->sb.mount_generation;
    ++state->sb.commit_seq;
    result = write_superblock(request);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    micros_runtime_memset(state->open_refs, 0, sizeof(state->open_refs));
    state->pending_atime = 0;
    state->lock_count = 0;
    state->mounted = true;
    state->open_refs[MFS_ROOT_INODE] = 1;
    state->inode_alloc_hint = MFS_ROOT_INODE + 1;
    state->block_alloc_hint = MFS_FIRST_DATA_BLOCK;
    request->reply.aux[0] = MFS_ROOT_INODE;
    request->reply.aux[1] = mfs_inode(request, MFS_ROOT_INODE)->generation;
    request->reply.aux[2] = dirty ? MFS_MOUNT_FLAG_RECOVERED : 0;
    request->reply.value[2] = state->sb.mount_generation;
    return MFS_RESULT_OK;
}

static enum mfs_result commit_volume(struct mfs_request *request, bool clean)
{
    struct mfs_state *state = request->state;
    enum mfs_result result;

    if (state->sb.commit_seq == UINT64_MAX) {
        return MFS_RESULT_RANGE;
    }
    result = mfs_sync_access(request);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    ++state->sb.commit_seq;
    if (clean) {
        state->sb.mount_state = MICROS_MFS_STATE_CLEAN;
    }
    result = write_superblock(request);
    request->reply.value[0] = state->sb.commit_seq;
    return result;
}

enum mfs_result mfs_unmount(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    enum mfs_result result;

    if (!mfs_bytes_are_zero(request->message->payload + 4, 44)) {
        return MFS_RESULT_MALFORMED;
    }
    if (state->swap_pinned_ino != 0U || state->open_refs[MFS_ROOT_INODE] != 1) {
        return MFS_RESULT_BUSY;
    }
    for (uint32_t ino = MFS_ROOT_INODE + 1; ino < MFS_INODE_CAPACITY; ++ino) {
        if (state->open_refs[ino] != 0) {
            return MFS_RESULT_BUSY;
        }
    }
    result = commit_volume(request, true);
    if (result == MFS_RESULT_OK) {
        state->open_refs[MFS_ROOT_INODE] = 0;
        state->mounted = false;
        mfs_invalidate_cache(state);
    }
    return result;
}

enum mfs_result mfs_reopen(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    const uint8_t *payload = request->message->payload;
    uint32_t ino = mfs_read_u32_le(payload + 8);
    uint32_t generation = mfs_read_u32_le(payload + 12);
    uint32_t ref_count = mfs_read_u32_le(payload + 16);
    const uint8_t *imap = state->metadata[MFS_IMAP_BLOCK - 1].bytes;
    const struct mfs_disk_inode *inode;

    if (
        mfs_read_u32_le(payload + 4) != 0U
        || ref_count == 0U
        || !mfs_bytes_are_zero(payload + 20, 28)
    ) {
        return MFS_RESULT_MALFORMED;
    }
    if (ino == 0U || ino >= MFS_INODE_CAPACITY || generation == 0U) {
        return MFS_RESULT_NODE;
    }
    if (!mfs_bitmap_get(imap, ino)) {
        return MFS_RESULT_NOT_FOUND;
    }
    inode = mfs_inode(request, ino);
    if (inode == NULL || inode->mode == 0U || inode->generation != generation) {
        return MFS_RESULT_NOT_FOUND;
    }
    state->open_refs[ino] = ref_count;
    return MFS_RESULT_OK;
}

enum mfs_result mfs_repin_swap(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t ino = 0U;
    enum mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0U || !mfs_bytes_are_zero(payload + 16, 32)) {
        return MFS_RESULT_MALFORMED;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    request->state->swap_pinned_ino = ino;
    mfs_invalidate_cache(request->state);
    return MFS_RESULT_OK;
}

enum mfs_result mfs_fsync(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t ino = mfs_read_u32_le(payload + 8);
    enum mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 16, 32)
        || (ino == 0 && mfs_read_u32_le(payload + 12) != 0)) {
        return MFS_RESULT_MALFORMED;
    }
    if (ino != 0) {
        result = mfs_get_node(request, 8, &ino);
        if (result != MFS_RESULT_OK) {
            return result;
        }
    }
    return commit_volume(request, false);
}
