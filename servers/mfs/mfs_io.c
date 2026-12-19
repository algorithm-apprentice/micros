#include "servers/mfs/mfs_internal.h"

#include "micros/blk.h"

struct file_transfer {
    uint32_t ino;
    uint32_t length;
    uint64_t offset;
    uint64_t timestamp;
    micros_grant_t grant;
};

static enum mfs_result decode_transfer(struct mfs_request *request, struct file_transfer *transfer)
{
    const uint8_t *payload = request->message->payload;
    enum mfs_result result;

    transfer->offset = mfs_read_u64_le(payload + 16);
    transfer->length = mfs_read_u32_le(payload + 24);
    transfer->grant = mfs_read_u32_le(payload + 28);
    transfer->timestamp = mfs_read_u64_le(payload + 32);
    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 40, 8)
        || transfer->grant == MICROS_GRANT_NONE || transfer->length == 0
        || transfer->length > MFS_TRANSFER_MAX) {
        return MFS_RESULT_MALFORMED;
    }
    result = mfs_get_node(request, 8, &transfer->ino);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    switch (mfs_dirent_type(mfs_inode(request, transfer->ino)->mode)) {
    case MICROS_MFS_DTYPE_REG: return MFS_RESULT_OK;
    case MICROS_MFS_DTYPE_DIR: return MFS_RESULT_IS_DIRECTORY;
    default: return MFS_RESULT_INVALID_OP;
    }
}

static enum mfs_result read_to_grant(
    struct mfs_request *request, uint32_t ino, uint64_t offset, uint32_t length, micros_grant_t grant
)
{
    enum mfs_result result = mfs_read_file(request, ino, offset, length);

    if (result != MFS_RESULT_OK) {
        return result;
    }
    if (!request->backend->copy_to_caller(request->backend->context, request->message->source,
                                        grant, request->state->bounce, length)) {
        return MFS_RESULT_GRANT;
    }
    request->reply.aux[0] = length;
    return MFS_RESULT_OK;
}

enum mfs_result mfs_read(struct mfs_request *request)
{
    struct file_transfer transfer;
    enum mfs_result result = decode_transfer(request, &transfer);
    uint64_t size;
    uint64_t remaining;

    if (result != MFS_RESULT_OK) {
        return result;
    }
    size = mfs_inode(request, transfer.ino)->size;
    if (transfer.offset >= size) {
        return MFS_RESULT_OK;
    }
    remaining = size - transfer.offset;
    if (transfer.length > remaining) {
        transfer.length = (uint32_t)remaining;
    }
    result = read_to_grant(request, transfer.ino, transfer.offset, transfer.length, transfer.grant);
    if (result == MFS_RESULT_OK) {
        mfs_note_access(request->state, transfer.ino, transfer.timestamp);
    }
    return result;
}

enum mfs_result mfs_write(struct mfs_request *request)
{
    struct file_transfer transfer;
    enum mfs_result result = decode_transfer(request, &transfer);

    if (result != MFS_RESULT_OK) {
        return result;
    }
    if (request->state->swap_pinned_ino != 0U && transfer.ino == request->state->swap_pinned_ino) {
        return MFS_RESULT_BUSY;
    }
    if (transfer.offset > MICROS_MFS_FILE_SIZE_MAX - transfer.length) {
        return MFS_RESULT_RANGE;
    }
    if (!request->backend->copy_from_caller(request->backend->context, request->message->source,
            transfer.grant, request->state->bounce, transfer.length)) {
        return MFS_RESULT_GRANT;
    }
    result = mfs_write_file(request, transfer.ino, transfer.offset, transfer.length, transfer.timestamp);
    request->reply.aux[0] = transfer.length;
    return result;
}

enum mfs_result mfs_readlink(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    micros_grant_t grant = mfs_read_u32_le(payload + 16);
    uint32_t length = mfs_read_u32_le(payload + 20);
    uint32_t ino;
    uint64_t size;
    enum mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 24, 24)
        || grant == MICROS_GRANT_NONE || length == 0 || length > MFS_TRANSFER_MAX) {
        return MFS_RESULT_MALFORMED;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    if (mfs_dirent_type(mfs_inode(request, ino)->mode) != MICROS_MFS_DTYPE_SYMLINK) {
        return MFS_RESULT_INVALID_OP;
    }
    size = mfs_inode(request, ino)->size;
    return read_to_grant(request, ino, 0, size < length ? (uint32_t)size : length, grant);
}

enum mfs_result mfs_truncate(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint64_t size = mfs_read_u64_le(payload + 16);
    uint64_t timestamp = mfs_read_u64_le(payload + 24);
    uint32_t ino;
    enum mfs_result result;
    struct mfs_disk_inode *inode;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 32, 16)) {
        return MFS_RESULT_MALFORMED;
    }
    if (size > MICROS_MFS_FILE_SIZE_MAX) {
        return MFS_RESULT_RANGE;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    switch (mfs_dirent_type(mfs_inode(request, ino)->mode)) {
    case MICROS_MFS_DTYPE_REG: break;
    case MICROS_MFS_DTYPE_DIR: return MFS_RESULT_IS_DIRECTORY;
    default: return MFS_RESULT_INVALID_OP;
    }
    if (request->state->swap_pinned_ino != 0U && ino == request->state->swap_pinned_ino) {
        return MFS_RESULT_BUSY;
    }
    result = mfs_trim_file(request, ino, size);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    inode = mfs_edit_inode(request, ino);
    inode->mtime = timestamp;
    inode->ctime = timestamp;
    return MFS_RESULT_OK;
}

enum mfs_result mfs_stat(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    micros_grant_t grant = mfs_read_u32_le(payload + 16);
    uint32_t ino;
    uint64_t blocks;
    struct micros_mfs_stat stat;
    const struct mfs_disk_inode *inode;
    enum mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 24, 24)
        || grant == MICROS_GRANT_NONE || mfs_read_u32_le(payload + 20) != sizeof(stat)) {
        return MFS_RESULT_MALFORMED;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result == MFS_RESULT_OK) {
        result = mfs_count_inode_blocks(request, ino, &blocks);
    }
    if (result != MFS_RESULT_OK) {
        return result;
    }
    inode = mfs_inode(request, ino);
    stat = (struct micros_mfs_stat){
        .ino = ino, .generation = inode->generation, .mode = inode->mode, .nlink = inode->nlink,
        .uid = inode->uid, .gid = inode->gid, .size = inode->size,
        .blocks = blocks * (MFS_BLOCK_SIZE / BLK_SECTOR_SIZE),
        .atime = inode->atime, .mtime = inode->mtime, .ctime = inode->ctime,
    };
    return request->backend->copy_to_caller(request->backend->context, request->message->source,
            grant, (const uint8_t *)&stat, sizeof(stat)) ? MFS_RESULT_OK : MFS_RESULT_GRANT;
}

enum mfs_result mfs_statvfs(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    const struct mfs_state *state = request->state;
    const uint8_t *imap = state->metadata[MFS_IMAP_BLOCK - 1].bytes;
    const uint8_t *zmap = state->metadata[MFS_ZMAP_BLOCK - 1].bytes;
    uint32_t data_end;
    uint32_t total_blocks;
    uint32_t free_blocks = 0;
    uint32_t total_files;
    uint32_t free_files = 0;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 8, 40)) {
        return MFS_RESULT_MALFORMED;
    }
    data_end = mfs_data_end(state);
    total_blocks = data_end - MFS_FIRST_DATA_BLOCK;
    for (uint32_t block = MFS_FIRST_DATA_BLOCK; block < data_end; ++block) {
        if (!mfs_bitmap_get(zmap, block)) {
            ++free_blocks;
        }
    }
    total_files = state->sb.inode_count - 1U;
    for (uint32_t ino = 1; ino < state->sb.inode_count; ++ino) {
        if (!mfs_bitmap_get(imap, ino)) {
            ++free_files;
        }
    }
    request->reply.aux[0] = state->sb.block_size;
    request->reply.aux[1] = MICROS_MFS_NAME_MAX;
    request->reply.aux[2] = MFS_FSID;
    request->reply.value[0] = (uint64_t)total_blocks | ((uint64_t)free_blocks << 32);
    request->reply.value[1] = (uint64_t)total_files | ((uint64_t)free_files << 32);
    request->reply.value[2] = 0;
    return MFS_RESULT_OK;
}

enum mfs_result mfs_setattr(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t mask = mfs_read_u32_le(payload + 4);
    uint32_t mode = mfs_read_u32_le(payload + 16);
    uint32_t ino;
    struct mfs_disk_inode *inode;
    enum mfs_result result;

    if ((mask & ~MFS_SETATTR_DEFINED_MASK) != 0 || !mfs_bytes_are_zero(payload + 28, 4)
        || ((mask & MFS_SETATTR_CTIME) != 0
            && ((mask & (MFS_SETATTR_MODE | MFS_SETATTR_UID | MFS_SETATTR_GID)) != 0
                || !mfs_bytes_are_zero(payload + 24, 4)))
        || ((mask & MFS_SETATTR_MODE) && (mode & ~MFS_MODE_PERMISSIONS))) {
        return MFS_RESULT_MALFORMED;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result != MFS_RESULT_OK || mask == 0) {
        return result;
    }
    inode = mfs_edit_inode(request, ino);
    if (inode == NULL) {
        return MFS_RESULT_IO;
    }
    if (mask & MFS_SETATTR_CTIME) {
        inode->ctime = mfs_read_u64_le(payload + 16);
    } else {
        if (mask & MFS_SETATTR_MODE) {
            inode->mode = (inode->mode & MICROS_MFS_MODE_TYPE_MASK) | mode;
        }
        if (mask & MFS_SETATTR_UID) {
            inode->uid = mfs_read_u32_le(payload + 20);
        }
    }
    if (mask & MFS_SETATTR_GID) {
        inode->gid = mfs_read_u32_le(payload + 24);
    }
    if (mask & MFS_SETATTR_ATIME) {
        inode->atime = mfs_read_u64_le(payload + 32);
    }
    if (mask & MFS_SETATTR_MTIME) {
        inode->mtime = mfs_read_u64_le(payload + 40);
    }
    return MFS_RESULT_OK;
}

enum mfs_result mfs_swap_map(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t chunk_pages = mfs_read_u32_le(payload + 16);
    micros_grant_t grant = mfs_read_u32_le(payload + 20);
    uint32_t byte_len = mfs_read_u32_le(payload + 24);
    uint32_t start_slot = mfs_read_u32_le(payload + 28);
    uint32_t total_slots = mfs_read_u32_le(payload + 32);
    uint32_t ino;
    enum mfs_result result;
    const struct mfs_disk_inode *inode;
    bool is_final_chunk;

    if (mfs_read_u32_le(payload + 4) != 0
        || !mfs_bytes_are_zero(payload + 36, 12)
        || grant == MICROS_GRANT_NONE
        || chunk_pages == 0U
        || byte_len != chunk_pages * 4U) {
        return MFS_RESULT_MALFORMED;
    }
    if (start_slot == 0U && total_slots == 0U) {
        if (chunk_pages > 512U) {
            return MFS_RESULT_MALFORMED;
        }
        total_slots = chunk_pages;
    } else {
        if (
            chunk_pages > MFS_SWAP_MAP_MAX_CHUNK
            || total_slots == 0U
            || total_slots > 16384U
            || start_slot >= total_slots
            || chunk_pages > total_slots - start_slot
        ) {
            return MFS_RESULT_MALFORMED;
        }
    }
    if (request->state->swap_pinned_ino != 0U) {
        return MFS_RESULT_BUSY;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    inode = mfs_inode(request, ino);
    if (mfs_dirent_type(inode->mode) != MICROS_MFS_DTYPE_REG) {
        return MFS_RESULT_INVALID_OP;
    }
    if (inode->size < (uint64_t)(total_slots + 1U) * MFS_BLOCK_SIZE) {
        return MFS_RESULT_RANGE;
    }
    for (uint32_t i = 0U; i < chunk_pages; ++i) {
        uint32_t physical = 0U;

        result = mfs_get_file_block(request, ino, start_slot + i + 1U, &physical);
        if (result != MFS_RESULT_OK) {
            return result;
        }
        if (physical == 0U || !mfs_data_block_valid(request->state, physical)) {
            return MFS_RESULT_INVALID_OP;
        }
        mfs_write_u32_le(request->state->bounce + (size_t)i * 4U, physical);
    }
    is_final_chunk = (start_slot + chunk_pages == total_slots);
    if (is_final_chunk) {
        if (!request->backend->flush(request->backend->context)) {
            request->state->failed = true;
            return MFS_RESULT_IO;
        }
        mfs_invalidate_cache(request->state);
    }
    if (!request->backend->copy_to_caller(
            request->backend->context, request->message->source,
            grant, request->state->bounce, byte_len)) {
        return MFS_RESULT_GRANT;
    }
    if (is_final_chunk) {
        request->state->swap_pinned_ino = ino;
    }
    request->reply.aux[0] = chunk_pages;
    return MFS_RESULT_OK;
}

enum mfs_result mfs_swap_unpin(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t ino;
    enum mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 16, 32)) {
        return MFS_RESULT_MALFORMED;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    if (request->state->swap_pinned_ino != ino) {
        return MFS_RESULT_STATE;
    }
    request->state->swap_pinned_ino = 0U;
    mfs_invalidate_cache(request->state);
    return MFS_RESULT_OK;
}
