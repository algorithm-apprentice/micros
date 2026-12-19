#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"
#include "micros/blk.h"

#define MFS_JOURNAL_MAGIC UINT32_C(0x314a464d)

struct journal_record {
    uint32_t target;
    uint32_t reserved;
    uint64_t checksum;
};

struct journal_header {
    uint32_t magic;
    uint32_t count;
    struct journal_record records[MICROS_MFS_JOURNAL_SLOTS];
    uint64_t checksum;
};

_Static_assert(sizeof(struct journal_header) == 208, "MFS journal header layout");
_Static_assert(sizeof(struct journal_header) <= MICROS_BLK_SECTOR_SIZE, "journal header fits one sector");

bool mfs_bitmap_get(const uint8_t *map, uint32_t bit)
{
    return (map[bit / 8] & (1u << (bit % 8))) != 0;
}

void mfs_bitmap_set(uint8_t *map, uint32_t bit)
{
    map[bit / 8] |= (uint8_t)(1u << (bit % 8));
}

void mfs_bitmap_clear(uint8_t *map, uint32_t bit)
{
    map[bit / 8] &= (uint8_t)~(1u << (bit % 8));
}

uint64_t mfs_checksum(const void *storage, size_t length)
{
    const uint8_t *bytes = storage;
    uint64_t hash = MICROS_MFS_FNV_OFFSET;

    for (size_t i = 0; i < length; ++i) {
        hash = (hash ^ bytes[i]) * MICROS_MFS_FNV_PRIME;
    }
    return hash;
}

uint32_t mfs_data_end(const struct micros_mfs_state *state)
{
    return state->sb.total_blocks - MICROS_MFS_JOURNAL_BLOCKS;
}

bool mfs_data_block_valid(const struct micros_mfs_state *state, uint32_t block)
{
    return block >= MICROS_MFS_FIRST_DATA_BLOCK && block < mfs_data_end(state);
}

static union micros_mfs_block *find_edit(struct micros_mfs_state *state, uint32_t target)
{
    for (size_t i = 0; i < state->edit_count; ++i) {
        if (state->edits[i].target == target) {
            return &state->edits[i].image;
        }
    }
    return NULL;
}

void micros_mfs_invalidate_cache(struct micros_mfs_state *state)
{
    if (state == NULL) {
        return;
    }
    for (size_t i = 0; i < MICROS_MFS_DATA_CACHE_SLOTS; ++i) {
        state->data_cache[i].valid = false;
        state->data_cache[i].block = 0;
        state->data_cache[i].stamp = 0;
    }
}

static struct micros_mfs_cache_slot *cache_lookup(struct micros_mfs_state *state, uint32_t block)
{
    for (size_t i = 0; i < MICROS_MFS_DATA_CACHE_SLOTS; ++i) {
        if (state->data_cache[i].valid && state->data_cache[i].block == block) {
            state->data_cache[i].stamp = ++state->cache_clock;
            return &state->data_cache[i];
        }
    }
    return NULL;
}

static void cache_store(
    struct micros_mfs_state *state, uint32_t block, const union micros_mfs_block *data
)
{
    size_t victim = 0;
    uint64_t oldest = UINT64_MAX;

    if (!mfs_data_block_valid(state, block)) {
        return;
    }
    for (size_t i = 0; i < MICROS_MFS_DATA_CACHE_SLOTS; ++i) {
        if (state->data_cache[i].valid && state->data_cache[i].block == block) {
            victim = i;
            break;
        }
        if (!state->data_cache[i].valid) {
            victim = i;
            oldest = 0;
            continue;
        }
        if (state->data_cache[i].stamp < oldest) {
            oldest = state->data_cache[i].stamp;
            victim = i;
        }
    }
    state->data_cache[victim].valid = true;
    state->data_cache[victim].block = block;
    state->data_cache[victim].stamp = ++state->cache_clock;
    micros_runtime_memcpy(state->data_cache[victim].data.bytes, data->bytes, MICROS_MFS_BLOCK_SIZE);
}

const union micros_mfs_block *mfs_read_block(
    struct mfs_request *request, uint32_t block, union micros_mfs_block *scratch
)
{
    struct micros_mfs_state *state = request->state;
    const union micros_mfs_block *edit = find_edit(state, block);
    struct micros_mfs_cache_slot *cached;

    if (edit != NULL) {
        return edit;
    }
    if (block > 0 && block < MICROS_MFS_FIRST_DATA_BLOCK) {
        return &state->metadata[block - 1];
    }
    if (!mfs_data_block_valid(state, block) || scratch == NULL) {
        return NULL;
    }
    cached = cache_lookup(state, block);
    if (cached != NULL) {
        ++state->cache_hits;
        micros_runtime_memcpy(scratch->bytes, cached->data.bytes, MICROS_MFS_BLOCK_SIZE);
        return scratch;
    }
    ++state->cache_misses;
    if (!request->backend->read_block(request->backend->context, block, scratch->bytes)) {
        return NULL;
    }
    cache_store(state, block, scratch);
    return scratch;
}

static union micros_mfs_block *new_edit(struct micros_mfs_state *state, uint32_t block)
{
    if (state->edit_count == MICROS_MFS_JOURNAL_SLOTS || block == 0 || block >= mfs_data_end(state)) {
        return NULL;
    }
    state->edits[state->edit_count].target = block;
    return &state->edits[state->edit_count++].image;
}

union micros_mfs_block *mfs_edit_block(struct mfs_request *request, uint32_t block)
{
    union micros_mfs_block *edit = find_edit(request->state, block);
    const union micros_mfs_block *original;

    if (edit != NULL) {
        return edit;
    }
    original = mfs_read_block(request, block, &request->state->scratch);
    if (original == NULL) {
        return NULL;
    }
    edit = new_edit(request->state, block);
    if (edit != NULL) {
        micros_runtime_memcpy(edit->bytes, original->bytes, sizeof(edit->bytes));
    }
    return edit;
}

union micros_mfs_block *mfs_zero_block(struct mfs_request *request, uint32_t block)
{
    union micros_mfs_block *edit = find_edit(request->state, block);

    if (edit == NULL) {
        edit = new_edit(request->state, block);
    }
    if (edit != NULL) {
        micros_runtime_memset(edit->bytes, 0, sizeof(edit->bytes));
    }
    return edit;
}

static bool install_edits(struct mfs_request *request)
{
    struct micros_mfs_state *state = request->state;
    const struct micros_mfs_backend *backend = request->backend;

    for (size_t i = 0; i < state->edit_count; ++i) {
        const struct micros_mfs_edit *edit = &state->edits[i];

        if (!backend->write_block(backend->context, edit->target, edit->image.bytes, false)) {
            return false;
        }
    }
    if (!backend->flush(backend->context)) {
        return false;
    }
    micros_runtime_memset(state->scratch.bytes, 0, MICROS_MFS_BLOCK_SIZE);
    if (!backend->write_block(backend->context, mfs_data_end(state), state->scratch.bytes, true)) {
        return false;
    }
    for (size_t i = 0; i < state->edit_count; ++i) {
        const struct micros_mfs_edit *edit = &state->edits[i];

        if (edit->target < MICROS_MFS_FIRST_DATA_BLOCK) {
            micros_runtime_memcpy(
                &state->metadata[edit->target - 1], &edit->image, sizeof(edit->image)
            );
            if (edit->target >= MICROS_MFS_INODE_TABLE_BLOCK) {
                state->pending_atime &= ~(UINT32_C(1) << (edit->target - MICROS_MFS_INODE_TABLE_BLOCK));
            }
        } else {
            cache_store(state, edit->target, &edit->image);
        }
    }
    state->edit_count = 0;
    return true;
}

static enum micros_mfs_result write_failed(struct micros_mfs_state *state)
{
    state->failed = true;
    return MICROS_MFS_RESULT_IO;
}

enum micros_mfs_result mfs_commit(struct mfs_request *request)
{
    struct micros_mfs_state *state = request->state;
    const struct micros_mfs_backend *backend = request->backend;
    uint32_t journal_block = mfs_data_end(state);
    struct journal_header header;

    if (state->edit_count == 0) {
        return MICROS_MFS_RESULT_OK;
    }
    micros_runtime_memset(&header, 0, sizeof(header));
    header.magic = MFS_JOURNAL_MAGIC;
    header.count = (uint32_t)state->edit_count;
    for (size_t i = 0; i < state->edit_count; ++i) {
        const struct micros_mfs_edit *edit = &state->edits[i];

        header.records[i].target = edit->target;
        header.records[i].checksum = mfs_checksum(edit->image.bytes, MICROS_MFS_BLOCK_SIZE);
        if (!backend->write_block(backend->context, journal_block + 1 + (uint32_t)i,
                                  edit->image.bytes, false)) {
            return write_failed(state);
        }
    }
    /* The header is the commit point. No home write may precede it. */
    if (!backend->flush(backend->context)) {
        return write_failed(state);
    }
    header.checksum = mfs_checksum(&header, offsetof(struct journal_header, checksum));
    micros_runtime_memset(state->scratch.bytes, 0, MICROS_MFS_BLOCK_SIZE);
    micros_runtime_memcpy(state->scratch.bytes, &header, sizeof(header));
    if (!backend->write_block(backend->context, journal_block, state->scratch.bytes, true)
        || !install_edits(request)) {
        return write_failed(state);
    }
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_replay(struct mfs_request *request)
{
    struct micros_mfs_state *state = request->state;
    const struct micros_mfs_backend *backend = request->backend;
    uint32_t journal_block = mfs_data_end(state);
    struct journal_header header;

    if (!backend->read_block(backend->context, journal_block, state->scratch.bytes)) {
        return MICROS_MFS_RESULT_IO;
    }
    if (mfs_bytes_are_zero(state->scratch.bytes, MICROS_MFS_BLOCK_SIZE)) {
        return MICROS_MFS_RESULT_OK;
    }
    micros_runtime_memcpy(&header, state->scratch.bytes, sizeof(header));
    if (state->sb.mount_state != MICROS_MFS_STATE_DIRTY || header.magic != MFS_JOURNAL_MAGIC
        || header.count == 0 || header.count > MICROS_MFS_JOURNAL_SLOTS
        || !mfs_bytes_are_zero(header.records + header.count,
                               (MICROS_MFS_JOURNAL_SLOTS - header.count) * sizeof(header.records[0]))
        || header.checksum != mfs_checksum(&header, offsetof(struct journal_header, checksum))
        || !mfs_bytes_are_zero(state->scratch.bytes + sizeof(header),
                               MICROS_MFS_BLOCK_SIZE - sizeof(header))) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    for (uint32_t i = 0; i < header.count; ++i) {
        const struct journal_record *record = &header.records[i];
        union micros_mfs_block *image;

        if (record->reserved != 0 || find_edit(state, record->target) != NULL) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        image = new_edit(state, record->target);
        if (image == NULL) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        if (!backend->read_block(backend->context, journal_block + 1 + i, image->bytes)) {
            return MICROS_MFS_RESULT_IO;
        }
        if (record->checksum != mfs_checksum(image->bytes, sizeof(image->bytes))) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
    }
    /* The caller first checks the volume through this in-memory overlay. */
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_finish_replay(struct mfs_request *request)
{
    struct micros_mfs_state *state = request->state;
    const struct micros_mfs_backend *backend = request->backend;

    /* A failed header FUA may leave the committed header or its clear only
       in BLK's cache. On a dirty mount make the observed header durable
       before writing home blocks or reusing the journal for repairs. */
    if (state->sb.mount_state == MICROS_MFS_STATE_DIRTY && !backend->flush(backend->context)) {
        return write_failed(state);
    }
    if (state->edit_count != 0 && !install_edits(request)) {
        return write_failed(state);
    }
    return MICROS_MFS_RESULT_OK;
}

bool mfs_load_metadata(struct mfs_request *request)
{
    const struct micros_mfs_backend *backend = request->backend;

    for (uint32_t block = 1; block < MICROS_MFS_FIRST_DATA_BLOCK; ++block) {
        if (!backend->read_block(backend->context, block, request->state->metadata[block - 1].bytes)) {
            return false;
        }
    }
    return true;
}
