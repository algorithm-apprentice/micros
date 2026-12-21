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
    struct journal_record records[MFS_JOURNAL_SLOTS];
    uint64_t checksum;
};

_Static_assert(sizeof(struct journal_header) == 208, "MFS journal header layout");
_Static_assert(sizeof(struct journal_header) <= BLK_SECTOR_SIZE, "journal header fits one sector");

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
    uint64_t hash = MFS_FNV_OFFSET;

    for (size_t i = 0; i < length; ++i) {
        hash = (hash ^ bytes[i]) * MFS_FNV_PRIME;
    }
    return hash;
}

uint32_t mfs_data_end(const struct mfs_state *state)
{
    return state->sb.total_blocks - MFS_JOURNAL_BLOCKS;
}

bool mfs_data_block_valid(const struct mfs_state *state, uint32_t block)
{
    return block >= MFS_FIRST_DATA_BLOCK && block < mfs_data_end(state);
}

static union mfs_block *find_edit(struct mfs_state *state, uint32_t target)
{
    for (size_t i = 0; i < state->edit_count; ++i) {
        if (state->edits[i].target == target) {
            return &state->edits[i].image;
        }
    }
    return NULL;
}

_Static_assert(
    (MFS_DATA_CACHE_HASH_SLOTS & (MFS_DATA_CACHE_HASH_SLOTS - 1U)) == 0U
        && MFS_DATA_CACHE_HASH_SLOTS >= MFS_DATA_CACHE_SLOTS * 2U
        && MFS_DATA_CACHE_HASH_SLOTS <= 1024U,
    "MFS data cache hash table must be a power of two <= 1024 and >= 2x slots"
);

static uint32_t cache_hash_bucket(uint32_t block)
{
    uint64_t x = (uint64_t)block * UINT64_C(11400714819323198485);

    return (uint32_t)(x >> 54) & (uint32_t)(MFS_DATA_CACHE_HASH_SLOTS - 1U);
}

static int16_t cache_hash_find(const struct mfs_state *state, uint32_t block)
{
    uint32_t mask = (uint32_t)(MFS_DATA_CACHE_HASH_SLOTS - 1U);
    uint32_t idx = cache_hash_bucket(block);

    for (uint32_t probe = 0U; probe < (uint32_t)MFS_DATA_CACHE_HASH_SLOTS; ++probe) {
        int16_t slot = state->cache_hash[idx];

        if (slot == MFS_CACHE_INDEX_NONE) {
            return MFS_CACHE_INDEX_NONE;
        }
        if (
            slot >= 0
            && (uint32_t)slot < (uint32_t)MFS_DATA_CACHE_SLOTS
            && state->data_cache[slot].valid
            && state->data_cache[slot].block == block
        ) {
            return slot;
        }
        idx = (idx + 1U) & mask;
    }
    return MFS_CACHE_INDEX_NONE;
}

static void cache_hash_insert(struct mfs_state *state, uint32_t block, int16_t slot)
{
    uint32_t mask = (uint32_t)(MFS_DATA_CACHE_HASH_SLOTS - 1U);
    uint32_t idx = cache_hash_bucket(block);

    for (uint32_t probe = 0U; probe < (uint32_t)MFS_DATA_CACHE_HASH_SLOTS; ++probe) {
        if (state->cache_hash[idx] == MFS_CACHE_INDEX_NONE) {
            state->cache_hash[idx] = slot;
            return;
        }
        idx = (idx + 1U) & mask;
    }
}

static void cache_hash_remove(struct mfs_state *state, uint32_t block)
{
    uint32_t mask = (uint32_t)(MFS_DATA_CACHE_HASH_SLOTS - 1U);
    uint32_t idx = cache_hash_bucket(block);

    for (uint32_t probe = 0U; probe < (uint32_t)MFS_DATA_CACHE_HASH_SLOTS; ++probe) {
        int16_t slot = state->cache_hash[idx];

        if (slot == MFS_CACHE_INDEX_NONE) {
            return;
        }
        if (
            slot >= 0
            && (uint32_t)slot < (uint32_t)MFS_DATA_CACHE_SLOTS
            && state->data_cache[slot].valid
            && state->data_cache[slot].block == block
        ) {
            /* Backward-shift deletion preserves probe chains without tombstones. */
            uint32_t hole = idx;
            uint32_t next = (hole + 1U) & mask;

            while (state->cache_hash[next] != MFS_CACHE_INDEX_NONE) {
                int16_t cand = state->cache_hash[next];
                uint32_t home = cache_hash_bucket(state->data_cache[cand].block);
                uint32_t dist_cand = (next - home) & mask;
                uint32_t dist_hole = (hole - home) & mask;

                if (dist_hole < dist_cand) {
                    state->cache_hash[hole] = cand;
                    hole = next;
                }
                next = (next + 1U) & mask;
            }
            state->cache_hash[hole] = MFS_CACHE_INDEX_NONE;
            return;
        }
        idx = (idx + 1U) & mask;
    }
}

static void cache_lru_detach(struct mfs_state *state, int16_t slot)
{
    struct mfs_cache_slot *entry = &state->data_cache[slot];

    if (entry->lru_prev != MFS_CACHE_INDEX_NONE) {
        state->data_cache[entry->lru_prev].lru_next = entry->lru_next;
    } else if (state->cache_lru_head == slot) {
        state->cache_lru_head = entry->lru_next;
    }
    if (entry->lru_next != MFS_CACHE_INDEX_NONE) {
        state->data_cache[entry->lru_next].lru_prev = entry->lru_prev;
    } else if (state->cache_lru_tail == slot) {
        state->cache_lru_tail = entry->lru_prev;
    }
    entry->lru_prev = MFS_CACHE_INDEX_NONE;
    entry->lru_next = MFS_CACHE_INDEX_NONE;
}

static void cache_lru_push_head(struct mfs_state *state, int16_t slot)
{
    struct mfs_cache_slot *entry = &state->data_cache[slot];

    entry->lru_prev = MFS_CACHE_INDEX_NONE;
    entry->lru_next = state->cache_lru_head;
    if (state->cache_lru_head != MFS_CACHE_INDEX_NONE) {
        state->data_cache[state->cache_lru_head].lru_prev = slot;
    } else {
        state->cache_lru_tail = slot;
    }
    state->cache_lru_head = slot;
}

void mfs_invalidate_cache(struct mfs_state *state)
{
    if (state == NULL) {
        return;
    }
    state->cache_lru_head = MFS_CACHE_INDEX_NONE;
    state->cache_lru_tail = MFS_CACHE_INDEX_NONE;
    state->cache_used_count = 0U;
    for (size_t i = 0; i < MFS_DATA_CACHE_HASH_SLOTS; ++i) {
        state->cache_hash[i] = MFS_CACHE_INDEX_NONE;
    }
    for (size_t i = 0; i < MFS_DATA_CACHE_SLOTS; ++i) {
        state->data_cache[i].valid = false;
        state->data_cache[i].lru_prev = MFS_CACHE_INDEX_NONE;
        state->data_cache[i].lru_next = MFS_CACHE_INDEX_NONE;
        state->data_cache[i].block = 0U;
    }
}

static struct mfs_cache_slot *cache_lookup(struct mfs_state *state, uint32_t block)
{
    int16_t slot = cache_hash_find(state, block);

    if (slot == MFS_CACHE_INDEX_NONE) {
        return NULL;
    }
    if (state->cache_lru_head != slot) {
        cache_lru_detach(state, slot);
        cache_lru_push_head(state, slot);
    }
    return &state->data_cache[slot];
}

static void cache_store_raw(
    struct mfs_state *state, uint32_t block, const uint8_t bytes[MFS_BLOCK_SIZE]
)
{
    int16_t slot;

    if (block >= state->device_blocks) {
        return;
    }
    slot = cache_hash_find(state, block);
    if (slot != MFS_CACHE_INDEX_NONE) {
        if (state->cache_lru_head != slot) {
            cache_lru_detach(state, slot);
            cache_lru_push_head(state, slot);
        }
        micros_runtime_memcpy(state->data_cache[slot].data.bytes, bytes, MFS_BLOCK_SIZE);
        return;
    }
    if (state->cache_used_count < (uint16_t)MFS_DATA_CACHE_SLOTS) {
        slot = (int16_t)state->cache_used_count++;
    } else {
        slot = state->cache_lru_tail;
        if (slot == MFS_CACHE_INDEX_NONE) {
            slot = 0;
        }
        cache_lru_detach(state, slot);
        if (state->data_cache[slot].valid) {
            cache_hash_remove(state, state->data_cache[slot].block);
        }
    }
    state->data_cache[slot].valid = true;
    state->data_cache[slot].block = block;
    state->data_cache[slot].lru_prev = MFS_CACHE_INDEX_NONE;
    state->data_cache[slot].lru_next = MFS_CACHE_INDEX_NONE;
    micros_runtime_memcpy(state->data_cache[slot].data.bytes, bytes, MFS_BLOCK_SIZE);
    cache_hash_insert(state, block, slot);
    cache_lru_push_head(state, slot);
}

static void cache_store(
    struct mfs_state *state, uint32_t block, const union mfs_block *data
)
{
    if (!mfs_data_block_valid(state, block)) {
        return;
    }
    cache_store_raw(state, block, data->bytes);
}

bool mfs_cache_read_page(
    struct mfs_request *request, uint32_t page, uint8_t out[MFS_BLOCK_SIZE]
)
{
    struct mfs_state *state = request->state;
    struct mfs_cache_slot *cached;

    if (page >= state->device_blocks || out == NULL) {
        return false;
    }
    cached = cache_lookup(state, page);
    if (cached != NULL) {
        ++state->cache_hits;
        micros_runtime_memcpy(out, cached->data.bytes, MFS_BLOCK_SIZE);
        return true;
    }
    ++state->cache_misses;
    if (!request->backend->read_block(request->backend->context, page, out)) {
        return false;
    }
    cache_store_raw(state, page, out);
    return true;
}

bool mfs_cache_write_page(
    struct mfs_request *request, uint32_t page, const uint8_t in[MFS_BLOCK_SIZE], bool fua
)
{
    struct mfs_state *state = request->state;

    if (page >= state->device_blocks || in == NULL) {
        return false;
    }
    if (!request->backend->write_block(request->backend->context, page, in, fua)) {
        state->failed = true;
        return false;
    }
    cache_store_raw(state, page, in);
    return true;
}

const union mfs_block *mfs_read_block(
    struct mfs_request *request, uint32_t block, union mfs_block *scratch
)
{
    struct mfs_state *state = request->state;
    const union mfs_block *edit = find_edit(state, block);
    struct mfs_cache_slot *cached;

    if (edit != NULL) {
        return edit;
    }
    if (block > 0 && block < MFS_FIRST_DATA_BLOCK) {
        return &state->metadata[block - 1];
    }
    if (!mfs_data_block_valid(state, block) || scratch == NULL) {
        return NULL;
    }
    cached = cache_lookup(state, block);
    if (cached != NULL) {
        ++state->cache_hits;
        micros_runtime_memcpy(scratch->bytes, cached->data.bytes, MFS_BLOCK_SIZE);
        return scratch;
    }
    ++state->cache_misses;
    if (!request->backend->read_block(request->backend->context, block, scratch->bytes)) {
        return NULL;
    }
    cache_store(state, block, scratch);
    return scratch;
}

static union mfs_block *new_edit(struct mfs_state *state, uint32_t block)
{
    if (state->edit_count == MFS_JOURNAL_SLOTS || block == 0 || block >= mfs_data_end(state)) {
        return NULL;
    }
    state->edits[state->edit_count].target = block;
    return &state->edits[state->edit_count++].image;
}

union mfs_block *mfs_edit_block(struct mfs_request *request, uint32_t block)
{
    union mfs_block *edit = find_edit(request->state, block);
    const union mfs_block *original;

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

union mfs_block *mfs_zero_block(struct mfs_request *request, uint32_t block)
{
    union mfs_block *edit = find_edit(request->state, block);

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
    struct mfs_state *state = request->state;
    const struct mfs_backend *backend = request->backend;

    for (size_t i = 0; i < state->edit_count; ++i) {
        const struct mfs_edit *edit = &state->edits[i];

        if (!backend->write_block(backend->context, edit->target, edit->image.bytes, false)) {
            return false;
        }
    }
    if (!backend->flush(backend->context)) {
        return false;
    }
    micros_runtime_memset(state->scratch.bytes, 0, MFS_BLOCK_SIZE);
    if (!backend->write_block(backend->context, mfs_data_end(state), state->scratch.bytes, true)) {
        return false;
    }
    for (size_t i = 0; i < state->edit_count; ++i) {
        const struct mfs_edit *edit = &state->edits[i];

        if (edit->target < MFS_FIRST_DATA_BLOCK) {
            micros_runtime_memcpy(
                &state->metadata[edit->target - 1], &edit->image, sizeof(edit->image)
            );
            if (edit->target >= MFS_INODE_TABLE_BLOCK) {
                state->pending_atime &= ~(UINT32_C(1) << (edit->target - MFS_INODE_TABLE_BLOCK));
            }
        } else {
            cache_store(state, edit->target, &edit->image);
        }
    }
    state->edit_count = 0;
    return true;
}

static enum mfs_result write_failed(struct mfs_state *state)
{
    state->failed = true;
    return MFS_RESULT_IO;
}

enum mfs_result mfs_commit(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    const struct mfs_backend *backend = request->backend;
    uint32_t journal_block = mfs_data_end(state);
    struct journal_header header;

    if (state->edit_count == 0) {
        return MFS_RESULT_OK;
    }
    micros_runtime_memset(&header, 0, sizeof(header));
    header.magic = MFS_JOURNAL_MAGIC;
    header.count = (uint32_t)state->edit_count;
    for (size_t i = 0; i < state->edit_count; ++i) {
        const struct mfs_edit *edit = &state->edits[i];

        header.records[i].target = edit->target;
        header.records[i].checksum = mfs_checksum(edit->image.bytes, MFS_BLOCK_SIZE);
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
    micros_runtime_memset(state->scratch.bytes, 0, MFS_BLOCK_SIZE);
    micros_runtime_memcpy(state->scratch.bytes, &header, sizeof(header));
    if (!backend->write_block(backend->context, journal_block, state->scratch.bytes, true)
        || !install_edits(request)) {
        return write_failed(state);
    }
    return MFS_RESULT_OK;
}

enum mfs_result mfs_replay(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    const struct mfs_backend *backend = request->backend;
    uint32_t journal_block = mfs_data_end(state);
    struct journal_header header;

    if (!backend->read_block(backend->context, journal_block, state->scratch.bytes)) {
        return MFS_RESULT_IO;
    }
    if (mfs_bytes_are_zero(state->scratch.bytes, MFS_BLOCK_SIZE)) {
        return MFS_RESULT_OK;
    }
    micros_runtime_memcpy(&header, state->scratch.bytes, sizeof(header));
    if (state->sb.mount_state != MFS_STATE_DIRTY || header.magic != MFS_JOURNAL_MAGIC
        || header.count == 0 || header.count > MFS_JOURNAL_SLOTS
        || !mfs_bytes_are_zero(header.records + header.count,
                               (MFS_JOURNAL_SLOTS - header.count) * sizeof(header.records[0]))
        || header.checksum != mfs_checksum(&header, offsetof(struct journal_header, checksum))
        || !mfs_bytes_are_zero(state->scratch.bytes + sizeof(header),
                               MFS_BLOCK_SIZE - sizeof(header))) {
        return MFS_RESULT_CORRUPT;
    }
    for (uint32_t i = 0; i < header.count; ++i) {
        const struct journal_record *record = &header.records[i];
        union mfs_block *image;

        if (record->reserved != 0 || find_edit(state, record->target) != NULL) {
            return MFS_RESULT_CORRUPT;
        }
        image = new_edit(state, record->target);
        if (image == NULL) {
            return MFS_RESULT_CORRUPT;
        }
        if (!backend->read_block(backend->context, journal_block + 1 + i, image->bytes)) {
            return MFS_RESULT_IO;
        }
        if (record->checksum != mfs_checksum(image->bytes, sizeof(image->bytes))) {
            return MFS_RESULT_CORRUPT;
        }
    }
    /* The caller first checks the volume through this in-memory overlay. */
    return MFS_RESULT_OK;
}

enum mfs_result mfs_finish_replay(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    const struct mfs_backend *backend = request->backend;

    /* A failed header FUA may leave the committed header or its clear only
       in BLK's cache. On a dirty mount make the observed header durable
       before writing home blocks or reusing the journal for repairs. */
    if (state->sb.mount_state == MFS_STATE_DIRTY && !backend->flush(backend->context)) {
        return write_failed(state);
    }
    if (state->edit_count != 0 && !install_edits(request)) {
        return write_failed(state);
    }
    return MFS_RESULT_OK;
}

bool mfs_load_metadata(struct mfs_request *request)
{
    const struct mfs_backend *backend = request->backend;

    for (uint32_t block = 1; block < MFS_FIRST_DATA_BLOCK; ++block) {
        if (!backend->read_block(backend->context, block, request->state->metadata[block - 1].bytes)) {
            return false;
        }
    }
    return true;
}
