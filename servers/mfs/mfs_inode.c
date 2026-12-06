#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"

enum { INODES_PER_BLOCK = MICROS_MFS_BLOCK_SIZE / sizeof(struct micros_mfs_disk_inode) };

const struct micros_mfs_disk_inode *mfs_inode(struct mfs_request *request, uint32_t ino)
{
    const union micros_mfs_block *block = mfs_read_block(
        request, MICROS_MFS_INODE_TABLE_BLOCK + ino / INODES_PER_BLOCK, NULL
    );

    return &block->inodes[ino % INODES_PER_BLOCK];
}

struct micros_mfs_disk_inode *mfs_edit_inode(struct mfs_request *request, uint32_t ino)
{
    union micros_mfs_block *block = mfs_edit_block(
        request, MICROS_MFS_INODE_TABLE_BLOCK + ino / INODES_PER_BLOCK
    );

    return block == NULL ? NULL : &block->inodes[ino % INODES_PER_BLOCK];
}

bool mfs_inode_allocated(struct mfs_request *request, uint32_t ino)
{
    const union micros_mfs_block *imap = mfs_read_block(request, MICROS_MFS_IMAP_BLOCK, NULL);

    return ino >= MICROS_MFS_ROOT_INODE && ino < MICROS_MFS_INODE_CAPACITY
        && mfs_bitmap_get(imap->bytes, ino);
}

void mfs_note_access(struct micros_mfs_state *state, uint32_t ino, uint64_t timestamp)
{
    uint32_t index = ino / INODES_PER_BLOCK;
    struct micros_mfs_disk_inode *inode =
        &state->metadata[MICROS_MFS_INODE_TABLE_BLOCK - 1 + index].inodes[ino % INODES_PER_BLOCK];

    if (inode->atime != timestamp) {
        inode->atime = timestamp;
        state->pending_atime |= UINT32_C(1) << index;
    }
}

enum micros_mfs_result mfs_sync_access(struct mfs_request *request)
{
    for (uint32_t i = 0; i < MICROS_MFS_INODE_TABLE_BLOCKS; ++i) {
        if ((request->state->pending_atime & (UINT32_C(1) << i)) != 0
            && mfs_edit_block(request, MICROS_MFS_INODE_TABLE_BLOCK + i) == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
    }
    return mfs_commit(request);
}

enum micros_mfs_result mfs_get_node(struct mfs_request *request, size_t offset, uint32_t *ino)
{
    const uint8_t *payload = request->message->payload;
    uint32_t number = mfs_read_u32_le(payload + offset);
    uint32_t generation = mfs_read_u32_le(payload + offset + 4);

    if (!mfs_inode_allocated(request, number)
        || request->state->open_refs[number] == 0 || generation == 0
        || mfs_inode(request, number)->generation != generation) {
        return MICROS_MFS_RESULT_NODE;
    }
    *ino = number;
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_alloc_inode(struct mfs_request *request, uint32_t *ino)
{
    struct micros_mfs_state *state = request->state;
    union micros_mfs_block *map = mfs_edit_block(request, MICROS_MFS_IMAP_BLOCK);
    const uint32_t first = MICROS_MFS_ROOT_INODE + 1;
    uint32_t candidate = state->inode_alloc_hint;

    if (map == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    for (uint32_t left = MICROS_MFS_INODE_CAPACITY - first; left != 0; --left) {
        const struct micros_mfs_disk_inode *inode = mfs_inode(request, candidate);
        uint32_t next = candidate + 1 == MICROS_MFS_INODE_CAPACITY ? first : candidate + 1;

        if (!mfs_bitmap_get(map->bytes, candidate) && inode->generation != UINT32_MAX) {
            mfs_bitmap_set(map->bytes, candidate);
            state->inode_alloc_hint = next;
            *ino = candidate;
            return MICROS_MFS_RESULT_OK;
        }
        candidate = next;
    }
    return MICROS_MFS_RESULT_NO_SPACE;
}

static enum micros_mfs_result allocate_block(struct mfs_request *request, uint32_t *physical)
{
    struct micros_mfs_state *state = request->state;
    union micros_mfs_block *map = mfs_edit_block(request, MICROS_MFS_ZMAP_BLOCK);
    const uint32_t end = mfs_data_end(state);
    uint32_t candidate = state->block_alloc_hint;

    if (map == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    for (uint32_t left = end - MICROS_MFS_FIRST_DATA_BLOCK; left != 0; --left) {
        uint32_t next = candidate + 1 == end ? MICROS_MFS_FIRST_DATA_BLOCK : candidate + 1;

        if (!mfs_bitmap_get(map->bytes, candidate)) {
            if (mfs_zero_block(request, candidate) == NULL) {
                return MICROS_MFS_RESULT_IO;
            }
            mfs_bitmap_set(map->bytes, candidate);
            state->block_alloc_hint = next;
            *physical = candidate;
            return MICROS_MFS_RESULT_OK;
        }
        candidate = next;
    }
    return MICROS_MFS_RESULT_NO_SPACE;
}

static bool data_block_allocated(struct mfs_request *request, uint32_t block)
{
    const union micros_mfs_block *zmap = mfs_read_block(request, MICROS_MFS_ZMAP_BLOCK, NULL);

    return mfs_data_block_valid(request->state, block) && mfs_bitmap_get(zmap->bytes, block);
}

enum micros_mfs_result mfs_get_file_block(
    struct mfs_request *request, uint32_t ino, uint32_t logical, uint32_t *physical
)
{
    const struct micros_mfs_disk_inode *inode = mfs_inode(request, ino);
    const union micros_mfs_block *indirect;

    if (logical < MICROS_MFS_DIRECT_BLOCKS) {
        *physical = inode->direct[logical];
        return *physical == 0 || data_block_allocated(request, *physical)
            ? MICROS_MFS_RESULT_OK : MICROS_MFS_RESULT_CORRUPT;
    }
    if (logical >= MICROS_MFS_DIRECT_BLOCKS + MICROS_MFS_INDIRECT_ENTRIES) {
        return MICROS_MFS_RESULT_RANGE;
    }
    if (inode->indirect == 0) {
        *physical = 0;
        return MICROS_MFS_RESULT_OK;
    }
    if (!data_block_allocated(request, inode->indirect)) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    indirect = mfs_read_block(request, inode->indirect, &request->state->indirect_scratch);
    if (indirect == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    *physical = indirect->indirect[logical - MICROS_MFS_DIRECT_BLOCKS];
    return *physical == 0 || (*physical != inode->indirect && data_block_allocated(request, *physical))
        ? MICROS_MFS_RESULT_OK : MICROS_MFS_RESULT_CORRUPT;
}

enum micros_mfs_result mfs_ensure_file_block(
    struct mfs_request *request, uint32_t ino, uint32_t logical, uint32_t *physical
)
{
    enum micros_mfs_result result = mfs_get_file_block(request, ino, logical, physical);
    struct micros_mfs_disk_inode *inode;
    union micros_mfs_block *indirect;

    if (result != MICROS_MFS_RESULT_OK || *physical != 0) {
        return result;
    }
    inode = mfs_edit_inode(request, ino);
    if (inode == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    if (logical < MICROS_MFS_DIRECT_BLOCKS) {
        result = allocate_block(request, &inode->direct[logical]);
        *physical = inode->direct[logical];
        return result;
    }
    if (inode->indirect == 0) {
        result = allocate_block(request, &inode->indirect);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    indirect = mfs_edit_block(request, inode->indirect);
    if (indirect == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    uint32_t *entry = &indirect->indirect[logical - MICROS_MFS_DIRECT_BLOCKS];
    result = allocate_block(request, entry);
    *physical = *entry;
    return result;
}

static bool release_block(struct mfs_request *request, uint8_t *map, uint32_t block)
{
    if (block != 0) {
        if (!mfs_data_block_valid(request->state, block) || !mfs_bitmap_get(map, block)) {
            return false;
        }
        mfs_bitmap_clear(map, block);
        if (block < request->state->block_alloc_hint) {
            request->state->block_alloc_hint = block;
        }
    }
    return true;
}

static enum micros_mfs_result trim_indirect(
    struct mfs_request *request, uint8_t *map, struct micros_mfs_disk_inode *inode,
    uint32_t keep, uint32_t old_blocks
)
{
    union micros_mfs_block *indirect;
    const uint32_t end = old_blocks - MICROS_MFS_DIRECT_BLOCKS;
    const uint32_t start = keep > MICROS_MFS_DIRECT_BLOCKS ? keep - MICROS_MFS_DIRECT_BLOCKS : 0;
    bool retained = false;

    if (!data_block_allocated(request, inode->indirect)) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    indirect = mfs_edit_block(request, inode->indirect);
    if (indirect == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    for (uint32_t i = start; i < end; ++i) {
        if (indirect->indirect[i] == inode->indirect || !release_block(request, map, indirect->indirect[i])) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
    }
    for (uint32_t i = 0; i < start; ++i) {
        uint32_t block = indirect->indirect[i];

        if (block != 0 && (block == inode->indirect || !data_block_allocated(request, block))) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        retained |= block != 0;
    }
    if (!retained) {
        if (!release_block(request, map, inode->indirect)) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        inode->indirect = 0;
    } else {
        micros_runtime_memset(&indirect->indirect[start], 0, (end - start) * sizeof(uint32_t));
    }
    return MICROS_MFS_RESULT_OK;
}

static enum micros_mfs_result zero_tail(struct mfs_request *request, uint32_t ino, uint64_t size)
{
    size_t offset = (size_t)(size % MICROS_MFS_BLOCK_SIZE);
    uint32_t physical = 0;
    enum micros_mfs_result result;
    union micros_mfs_block *edit;

    if (offset == 0) {
        return MICROS_MFS_RESULT_OK;
    }
    result = mfs_get_file_block(request, ino, (uint32_t)(size / MICROS_MFS_BLOCK_SIZE), &physical);
    if (result != MICROS_MFS_RESULT_OK || physical == 0) {
        return result;
    }
    edit = mfs_edit_block(request, physical);
    if (edit == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    micros_runtime_memset(edit->bytes + offset, 0, MICROS_MFS_BLOCK_SIZE - offset);
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_trim_file(struct mfs_request *request, uint32_t ino, uint64_t size)
{
    struct micros_mfs_disk_inode *inode = mfs_edit_inode(request, ino);
    union micros_mfs_block *map;
    uint32_t keep;
    uint32_t old_blocks;
    enum micros_mfs_result result;

    if (inode == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    if (size >= inode->size) {
        inode->size = size;
        return MICROS_MFS_RESULT_OK;
    }
    map = mfs_edit_block(request, MICROS_MFS_ZMAP_BLOCK);
    if (map == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    keep = (uint32_t)((size + MICROS_MFS_BLOCK_SIZE - 1) / MICROS_MFS_BLOCK_SIZE);
    old_blocks = (uint32_t)((inode->size + MICROS_MFS_BLOCK_SIZE - 1) / MICROS_MFS_BLOCK_SIZE);
    for (uint32_t i = keep; i < MICROS_MFS_DIRECT_BLOCKS && i < old_blocks; ++i) {
        if (!release_block(request, map->bytes, inode->direct[i])) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        inode->direct[i] = 0;
    }
    if (inode->indirect != 0 && keep < old_blocks) {
        result = trim_indirect(request, map->bytes, inode, keep, old_blocks);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    result = zero_tail(request, ino, size);
    if (result == MICROS_MFS_RESULT_OK) {
        inode->size = size;
    }
    return result;
}

enum micros_mfs_result mfs_reclaim_inode(struct mfs_request *request, uint32_t ino)
{
    enum micros_mfs_result result = mfs_trim_file(request, ino, 0);
    union micros_mfs_block *map;
    struct micros_mfs_disk_inode *inode;
    uint32_t generation;

    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    map = mfs_edit_block(request, MICROS_MFS_IMAP_BLOCK);
    if (map == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    inode = mfs_edit_inode(request, ino);
    generation = inode->generation;
    *inode = (struct micros_mfs_disk_inode){.generation = generation};
    mfs_bitmap_clear(map->bytes, ino);
    if (ino < request->state->inode_alloc_hint) {
        request->state->inode_alloc_hint = ino;
    }
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_count_inode_blocks(
    struct mfs_request *request, uint32_t ino, uint64_t *count
)
{
    const struct micros_mfs_disk_inode *inode = mfs_inode(request, ino);
    uint64_t blocks = 0;

    for (size_t i = 0; i < MICROS_MFS_DIRECT_BLOCKS; ++i) {
        blocks += inode->direct[i] != 0;
    }
    if (inode->indirect != 0) {
        const union micros_mfs_block *indirect = mfs_read_block(
            request, inode->indirect, &request->state->indirect_scratch
        );
        uint64_t extent = (inode->size + MICROS_MFS_BLOCK_SIZE - 1) / MICROS_MFS_BLOCK_SIZE;

        if (indirect == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
        ++blocks;
        for (uint64_t i = MICROS_MFS_DIRECT_BLOCKS; i < extent; ++i) {
            uint32_t physical = indirect->indirect[i - MICROS_MFS_DIRECT_BLOCKS];

            if (physical != 0 && (physical == inode->indirect || !data_block_allocated(request, physical))) {
                return MICROS_MFS_RESULT_CORRUPT;
            }
            blocks += physical != 0;
        }
    }
    *count = blocks;
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_read_file(
    struct mfs_request *request, uint32_t ino, uint64_t offset, size_t length
)
{
    for (size_t copied = 0; copied < length;) {
        size_t within = (size_t)(offset % MICROS_MFS_BLOCK_SIZE);
        size_t chunk = MICROS_MFS_BLOCK_SIZE - within;
        uint32_t physical = 0;
        enum micros_mfs_result result = mfs_get_file_block(
            request, ino, (uint32_t)(offset / MICROS_MFS_BLOCK_SIZE), &physical
        );

        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
        if (chunk > length - copied) {
            chunk = length - copied;
        }
        if (physical == 0) {
            micros_runtime_memset(request->state->bounce + copied, 0, chunk);
        } else {
            const union micros_mfs_block *block = mfs_read_block(request, physical, &request->state->scratch);

            if (block == NULL) {
                return MICROS_MFS_RESULT_IO;
            }
            micros_runtime_memcpy(request->state->bounce + copied, block->bytes + within, chunk);
        }
        copied += chunk;
        offset += chunk;
    }
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_write_file(
    struct mfs_request *request, uint32_t ino, uint64_t offset, size_t length, uint64_t timestamp
)
{
    struct micros_mfs_disk_inode *inode = mfs_edit_inode(request, ino);

    if (inode == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    if (offset > inode->size) {
        /* Imported files may have nonzero data between EOF and the block end. */
        enum micros_mfs_result result = zero_tail(request, ino, inode->size);

        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    for (size_t copied = 0; copied < length;) {
        size_t within = (size_t)(offset % MICROS_MFS_BLOCK_SIZE);
        size_t chunk = MICROS_MFS_BLOCK_SIZE - within;
        uint32_t physical = 0;
        enum micros_mfs_result result = mfs_ensure_file_block(
            request, ino, (uint32_t)(offset / MICROS_MFS_BLOCK_SIZE), &physical
        );
        union micros_mfs_block *block;

        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
        block = mfs_edit_block(request, physical);
        if (block == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
        if (chunk > length - copied) {
            chunk = length - copied;
        }
        micros_runtime_memcpy(block->bytes + within, request->state->bounce + copied, chunk);
        copied += chunk;
        offset += chunk;
    }
    if (offset > inode->size) {
        inode->size = offset;
    }
    inode->mtime = timestamp;
    inode->ctime = timestamp;
    return MICROS_MFS_RESULT_OK;
}
