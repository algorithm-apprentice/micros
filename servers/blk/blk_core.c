#include "servers/blk/blk_core.h"

enum {
    BLK_INDEX_NONE = -1,
};

static void blk_clear_bytes(void *dst, size_t len)
{
    uint8_t *bytes = dst;
    size_t i;

    for (i = 0; i < len; ++i) {
        bytes[i] = 0;
    }
}

static void blk_copy_bytes(void *dst, const void *src, size_t len)
{
    uint8_t *out = dst;
    const uint8_t *in = src;
    size_t i;

    for (i = 0; i < len; ++i) {
        out[i] = in[i];
    }
}

static bool blk_bytes_are_zero(const uint8_t *bytes, size_t len)
{
    size_t i;

    for (i = 0; i < len; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

static uint32_t blk_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static uint64_t blk_read_u64_le(const uint8_t *b)
{
    return (uint64_t)blk_read_u32_le(b)
        | ((uint64_t)blk_read_u32_le(b + 4) << 32);
}

static void blk_write_u32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void blk_write_u64_le(uint8_t *b, uint64_t v)
{
    blk_write_u32_le(b, (uint32_t)v);
    blk_write_u32_le(b + 4, (uint32_t)(v >> 32));
}

_Static_assert(
    MICROS_BLK_CACHE_HASH_CAPACITY == 128,
    "blk_hash_block Fibonacci shift (>> 57) must match MICROS_BLK_CACHE_HASH_CAPACITY"
);

static uint32_t blk_hash_block(uint64_t block_index)
{
    uint64_t x = block_index * UINT64_C(11400714819323198485);

    return (uint32_t)(x >> 57) & (MICROS_BLK_CACHE_HASH_CAPACITY - 1);
}

static uint32_t blk_valid_sectors(
    const struct micros_blk_state *state,
    uint64_t block_index
)
{
    uint64_t base_lba = block_index * MICROS_BLK_SECTORS_PER_BLOCK;
    uint64_t remaining;

    if (base_lba >= state->device_info.capacity_sectors) {
        return 0;
    }
    remaining = state->device_info.capacity_sectors - base_lba;
    return remaining < MICROS_BLK_SECTORS_PER_BLOCK
        ? (uint32_t)remaining
        : (uint32_t)MICROS_BLK_SECTORS_PER_BLOCK;
}

static int16_t blk_hash_find(
    const struct micros_blk_state *state,
    uint64_t block_index
)
{
    uint32_t mask = MICROS_BLK_CACHE_HASH_CAPACITY - 1;
    uint32_t pos = blk_hash_block(block_index);
    size_t probe;

    for (probe = 0; probe < MICROS_BLK_CACHE_HASH_CAPACITY; ++probe) {
        int16_t slot = state->hash_table[(pos + probe) & mask];

        if (slot == BLK_INDEX_NONE) {
            return BLK_INDEX_NONE;
        }
        if (
            slot >= 0
            && slot < MICROS_BLK_CACHE_BLOCK_CAPACITY
            && state->cache[slot].valid
            && state->cache[slot].block_index == block_index
        ) {
            return slot;
        }
    }
    return BLK_INDEX_NONE;
}

static void blk_hash_insert(
    struct micros_blk_state *state,
    uint64_t block_index,
    int16_t slot
)
{
    uint32_t mask = MICROS_BLK_CACHE_HASH_CAPACITY - 1;
    uint32_t pos = blk_hash_block(block_index);
    size_t probe;

    for (probe = 0; probe < MICROS_BLK_CACHE_HASH_CAPACITY; ++probe) {
        uint32_t idx = (pos + probe) & mask;

        if (state->hash_table[idx] == BLK_INDEX_NONE) {
            state->hash_table[idx] = slot;
            return;
        }
    }
}

/* Linear-probe backward-shift deletion (guarantees zero tombstones) */
static void blk_hash_remove(
    struct micros_blk_state *state,
    uint64_t block_index
)
{
    uint32_t mask = MICROS_BLK_CACHE_HASH_CAPACITY - 1;
    uint32_t pos = blk_hash_block(block_index);
    size_t probe;

    for (probe = 0; probe < MICROS_BLK_CACHE_HASH_CAPACITY; ++probe) {
        uint32_t hole = (pos + probe) & mask;
        int16_t slot = state->hash_table[hole];

        if (slot == BLK_INDEX_NONE) {
            return;
        }
        if (
            slot >= 0
            && slot < MICROS_BLK_CACHE_BLOCK_CAPACITY
            && state->cache[slot].valid
            && state->cache[slot].block_index == block_index
        ) {
            uint32_t curr = (hole + 1u) & mask;

            state->hash_table[hole] = BLK_INDEX_NONE;
            for (;;) {
                int16_t cand = state->hash_table[curr];
                uint32_t home;
                uint32_t dist_curr;
                uint32_t dist_hole;

                if (cand == BLK_INDEX_NONE) {
                    return;
                }
                home = blk_hash_block(state->cache[cand].block_index);
                dist_curr = (curr - home) & mask;
                dist_hole = (hole - home) & mask;
                if (dist_hole < dist_curr) {
                    state->hash_table[hole] = cand;
                    state->hash_table[curr] = BLK_INDEX_NONE;
                    hole = curr;
                }
                curr = (curr + 1u) & mask;
            }
        }
    }
}

static void blk_lru_detach(struct micros_blk_state *state, int16_t slot)
{
    struct micros_blk_cache_slot *entry = &state->cache[slot];

    if (entry->lru_prev != BLK_INDEX_NONE) {
        state->cache[entry->lru_prev].lru_next = entry->lru_next;
    } else if (state->lru_head == slot) {
        state->lru_head = entry->lru_next;
    }
    if (entry->lru_next != BLK_INDEX_NONE) {
        state->cache[entry->lru_next].lru_prev = entry->lru_prev;
    } else if (state->lru_tail == slot) {
        state->lru_tail = entry->lru_prev;
    }
    entry->lru_prev = BLK_INDEX_NONE;
    entry->lru_next = BLK_INDEX_NONE;
}

static void blk_lru_push_front(struct micros_blk_state *state, int16_t slot)
{
    struct micros_blk_cache_slot *entry = &state->cache[slot];

    entry->lru_prev = BLK_INDEX_NONE;
    entry->lru_next = state->lru_head;
    if (state->lru_head != BLK_INDEX_NONE) {
        state->cache[state->lru_head].lru_prev = slot;
    } else {
        state->lru_tail = slot;
    }
    state->lru_head = slot;
}

static void blk_lru_touch(struct micros_blk_state *state, int16_t slot)
{
    if (state->lru_head == slot) {
        return;
    }
    blk_lru_detach(state, slot);
    blk_lru_push_front(state, slot);
}

static bool blk_flush_slot(
    struct micros_blk_state *state,
    const struct micros_blk_backend *backend,
    int16_t slot
)
{
    struct micros_blk_cache_slot *entry = &state->cache[slot];
    uint32_t sectors;

    if (!entry->valid || !entry->dirty) {
        return true;
    }
    sectors = blk_valid_sectors(state, entry->block_index);
    if (
        sectors == 0
        || !backend->hw_write(
            backend->context,
            entry->block_index * MICROS_BLK_SECTORS_PER_BLOCK,
            sectors,
            entry->data
        )
    ) {
        return false;
    }
    entry->dirty = false;
    if (state->dirty_count > 0) {
        --state->dirty_count;
    }
    return true;
}

static bool blk_fetch_block(
    struct micros_blk_state *state,
    const struct micros_blk_backend *backend,
    uint64_t block_index,
    bool skip_disk_read,
    int16_t *slot_out
)
{
    int16_t slot = blk_hash_find(state, block_index);
    uint32_t valid_sectors;

    if (slot != BLK_INDEX_NONE) {
        ++state->cache_hits;
        blk_lru_touch(state, slot);
        *slot_out = slot;
        return true;
    }

    valid_sectors = blk_valid_sectors(state, block_index);
    if (valid_sectors == 0) {
        return false;
    }

    if (state->used_count < MICROS_BLK_CACHE_BLOCK_CAPACITY) {
        slot = (int16_t)state->used_count;
        if (!skip_disk_read) {
            blk_clear_bytes(state->cache[slot].data, MICROS_BLK_BLOCK_SIZE);
            if (
                !backend->hw_read(
                    backend->context,
                    block_index * MICROS_BLK_SECTORS_PER_BLOCK,
                    valid_sectors,
                    state->cache[slot].data
                )
            ) {
                return false;
            }
        } else {
            blk_clear_bytes(state->cache[slot].data, MICROS_BLK_BLOCK_SIZE);
        }
        state->cache[slot].valid = true;
        state->cache[slot].dirty = false;
        state->cache[slot].block_index = block_index;
        state->cache[slot].lru_prev = BLK_INDEX_NONE;
        state->cache[slot].lru_next = BLK_INDEX_NONE;
        ++state->used_count;
        blk_hash_insert(state, block_index, slot);
        blk_lru_push_front(state, slot);
        ++state->cache_misses;
        *slot_out = slot;
        return true;
    }

    /* Evict LRU tail (flushing if dirty) before reading new block */
    slot = state->lru_tail;
    if (slot == BLK_INDEX_NONE) {
        return false;
    }
    if (!blk_flush_slot(state, backend, slot)) {
        return false;
    }

    /*
     * Load into a temporary read target only if skip_disk_read is false;
     * use state->cache[slot].data directly after detaching only on success,
     * OR read first via a clean rollback? Since the slot is already clean on
     * disk, if hw_read fails we simply invalidate the evicted clean slot so
     * no stale/corrupt block remains cached!
     */
    blk_hash_remove(state, state->cache[slot].block_index);
    blk_lru_detach(state, slot);
    state->cache[slot].valid = false;
    state->cache[slot].dirty = false;
    state->cache[slot].block_index = 0;

    if (!skip_disk_read) {
        blk_clear_bytes(state->cache[slot].data, MICROS_BLK_BLOCK_SIZE);
        if (
            !backend->hw_read(
                backend->context,
                block_index * MICROS_BLK_SECTORS_PER_BLOCK,
                valid_sectors,
                state->cache[slot].data
            )
        ) {
            /* Move vacated slot to free end by shifting used_count? Simpler: keep LRU list intact?
             * Wait: if slot is not in LRU list and used_count stays 16, it would be leaked!
             * Fix: compact vacated slot into lru_tail? Even cleaner: swap with cache[used_count - 1]!
             */
            uint16_t last = (uint16_t)(state->used_count - 1u);

            if ((uint16_t)slot != last) {
                uint64_t moved_blk = state->cache[last].block_index;
                int16_t prev = state->cache[last].lru_prev;
                int16_t next = state->cache[last].lru_next;

                blk_hash_remove(state, moved_blk);
                blk_copy_bytes(&state->cache[slot], &state->cache[last], sizeof(state->cache[slot]));
                if (prev != BLK_INDEX_NONE) {
                    state->cache[prev].lru_next = slot;
                } else if (state->lru_head == (int16_t)last) {
                    state->lru_head = slot;
                }
                if (next != BLK_INDEX_NONE) {
                    state->cache[next].lru_prev = slot;
                } else if (state->lru_tail == (int16_t)last) {
                    state->lru_tail = slot;
                }
                blk_hash_insert(state, moved_blk, slot);
                blk_clear_bytes(&state->cache[last], sizeof(state->cache[last]));
                state->cache[last].lru_prev = BLK_INDEX_NONE;
                state->cache[last].lru_next = BLK_INDEX_NONE;
            }
            state->used_count = last;
            return false;
        }
    } else {
        blk_clear_bytes(state->cache[slot].data, MICROS_BLK_BLOCK_SIZE);
    }

    state->cache[slot].valid = true;
    state->cache[slot].dirty = false;
    state->cache[slot].block_index = block_index;
    blk_hash_insert(state, block_index, slot);
    blk_lru_push_front(state, slot);
    ++state->cache_misses;
    *slot_out = slot;
    return true;
}

static bool blk_flush_all(
    struct micros_blk_state *state,
    const struct micros_blk_backend *backend,
    uint32_t *flushed_out
)
{
    uint32_t flushed = 0;
    int16_t cursor = state->lru_tail;

    while (cursor != BLK_INDEX_NONE) {
        int16_t prev = state->cache[cursor].lru_prev;

        if (state->cache[cursor].valid && state->cache[cursor].dirty) {
            if (!blk_flush_slot(state, backend, cursor)) {
                return false;
            }
            ++flushed;
        }
        cursor = prev;
    }
    if (!backend->hw_flush(backend->context)) {
        return false;
    }
    ++state->flush_ops;
    if (flushed_out != NULL) {
        *flushed_out = flushed;
    }
    return true;
}

static void blk_format_reply(
    struct micros_ipc_message *response,
    uint32_t request_type,
    enum micros_blk_result result,
    uint32_t aux0,
    uint64_t val0,
    uint64_t val1,
    uint64_t val2,
    uint64_t val3
)
{
    blk_clear_bytes(response, sizeof(*response));
    response->type = MICROS_BLK_MESSAGE_RESULT;
    blk_write_u32_le(&response->payload[0], MICROS_BLK_PROTOCOL_VERSION);
    blk_write_u32_le(&response->payload[4], request_type);
    blk_write_u32_le(&response->payload[8], (uint32_t)(int32_t)result);
    blk_write_u32_le(&response->payload[12], aux0);
    blk_write_u64_le(&response->payload[16], val0);
    blk_write_u64_le(&response->payload[24], val1);
    blk_write_u64_le(&response->payload[32], val2);
    blk_write_u64_le(&response->payload[40], val3);
}

bool micros_blk_state_initialize(
    struct micros_blk_state *state,
    const struct micros_blk_device_info *info
)
{
    size_t i;

    if (
        state == NULL
        || info == NULL
        || info->version != MICROS_BLK_DEVICE_INFO_VERSION
        || info->capacity_sectors == 0
        || info->sector_size != MICROS_BLK_SECTOR_SIZE
        || info->max_transfer_sectors != MICROS_BLK_MAX_TRANSFER_SECTORS
    ) {
        return false;
    }
    blk_clear_bytes(state, sizeof(*state));
    state->initialized = true;
    state->device_info = *info;
    state->lru_head = BLK_INDEX_NONE;
    state->lru_tail = BLK_INDEX_NONE;
    for (i = 0; i < MICROS_BLK_CACHE_BLOCK_CAPACITY; ++i) {
        state->cache[i].lru_prev = BLK_INDEX_NONE;
        state->cache[i].lru_next = BLK_INDEX_NONE;
    }
    for (i = 0; i < MICROS_BLK_CACHE_HASH_CAPACITY; ++i) {
        state->hash_table[i] = BLK_INDEX_NONE;
    }
    return true;
}

static void blk_handle_read(
    struct micros_blk_state *state,
    const struct micros_blk_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t flags = blk_read_u32_le(&request->payload[4]);
    uint64_t lba = blk_read_u64_le(&request->payload[8]);
    uint32_t sector_count = blk_read_u32_le(&request->payload[16]);
    micros_grant_t grant = (micros_grant_t)blk_read_u32_le(&request->payload[20]);
    uint64_t blk0;
    uint32_t off0;
    uint32_t cnt0;
    uint32_t cnt1;
    int16_t slot0 = BLK_INDEX_NONE;
    int16_t slot1 = BLK_INDEX_NONE;
    size_t total_bytes;

    if (
        flags != 0
        || sector_count == 0
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
        || grant == MICROS_GRANT_NONE
        || !blk_bytes_are_zero(&request->payload[24], 24)
    ) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_READ, MICROS_BLK_RESULT_MALFORMED, 0, 0, 0, 0, 0);
        return;
    }
    if (
        lba > state->device_info.capacity_sectors
        || (uint64_t)sector_count > state->device_info.capacity_sectors - lba
    ) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_READ, MICROS_BLK_RESULT_RANGE, 0, 0, 0, 0, 0);
        return;
    }

    blk0 = lba / MICROS_BLK_SECTORS_PER_BLOCK;
    off0 = (uint32_t)(lba % MICROS_BLK_SECTORS_PER_BLOCK);
    cnt0 = MICROS_BLK_SECTORS_PER_BLOCK - off0;
    if (cnt0 > sector_count) {
        cnt0 = sector_count;
    }
    cnt1 = sector_count - cnt0;

    if (!blk_fetch_block(state, backend, blk0, false, &slot0)) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_READ, MICROS_BLK_RESULT_IO, 0, 0, 0, 0, 0);
        return;
    }
    if (cnt1 > 0) {
        if (!blk_fetch_block(state, backend, blk0 + 1u, false, &slot1)) {
            blk_format_reply(response, MICROS_BLK_MESSAGE_READ, MICROS_BLK_RESULT_IO, 0, 0, 0, 0, 0);
            return;
        }
    }

    blk_copy_bytes(
        state->bounce,
        &state->cache[slot0].data[(size_t)off0 * MICROS_BLK_SECTOR_SIZE],
        (size_t)cnt0 * MICROS_BLK_SECTOR_SIZE
    );
    if (cnt1 > 0) {
        blk_copy_bytes(
            &state->bounce[(size_t)cnt0 * MICROS_BLK_SECTOR_SIZE],
            state->cache[slot1].data,
            (size_t)cnt1 * MICROS_BLK_SECTOR_SIZE
        );
    }

    total_bytes = (size_t)sector_count * MICROS_BLK_SECTOR_SIZE;
    if (
        !backend->copy_to_caller(
            backend->context,
            request->source,
            grant,
            state->bounce,
            total_bytes
        )
    ) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_READ, MICROS_BLK_RESULT_GRANT, 0, 0, 0, 0, 0);
        return;
    }

    ++state->read_ops;
    blk_format_reply(
        response,
        MICROS_BLK_MESSAGE_READ,
        MICROS_BLK_RESULT_OK,
        sector_count,
        lba,
        (uint64_t)total_bytes,
        0,
        0
    );
}

static void blk_handle_write(
    struct micros_blk_state *state,
    const struct micros_blk_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t flags = blk_read_u32_le(&request->payload[4]);
    uint64_t lba = blk_read_u64_le(&request->payload[8]);
    uint32_t sector_count = blk_read_u32_le(&request->payload[16]);
    micros_grant_t grant = (micros_grant_t)blk_read_u32_le(&request->payload[20]);
    uint64_t blk0;
    uint32_t off0;
    uint32_t cnt0;
    uint32_t cnt1;
    bool skip_read0;
    bool skip_read1;
    int16_t slot0 = BLK_INDEX_NONE;
    int16_t slot1 = BLK_INDEX_NONE;
    size_t total_bytes;

    if (
        (flags & ~MICROS_BLK_WRITE_FLAG_FUA) != 0
        || sector_count == 0
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
        || grant == MICROS_GRANT_NONE
        || !blk_bytes_are_zero(&request->payload[24], 24)
    ) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_WRITE, MICROS_BLK_RESULT_MALFORMED, 0, 0, 0, 0, 0);
        return;
    }
    if ((state->device_info.flags & MICROS_BLK_INFO_FLAG_READ_ONLY) != 0) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_WRITE, MICROS_BLK_RESULT_READ_ONLY, 0, 0, 0, 0, 0);
        return;
    }
    if (
        lba > state->device_info.capacity_sectors
        || (uint64_t)sector_count > state->device_info.capacity_sectors - lba
    ) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_WRITE, MICROS_BLK_RESULT_RANGE, 0, 0, 0, 0, 0);
        return;
    }

    total_bytes = (size_t)sector_count * MICROS_BLK_SECTOR_SIZE;
    if (
        !backend->copy_from_caller(
            backend->context,
            request->source,
            grant,
            state->bounce,
            total_bytes
        )
    ) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_WRITE, MICROS_BLK_RESULT_GRANT, 0, 0, 0, 0, 0);
        return;
    }

    blk0 = lba / MICROS_BLK_SECTORS_PER_BLOCK;
    off0 = (uint32_t)(lba % MICROS_BLK_SECTORS_PER_BLOCK);
    cnt0 = MICROS_BLK_SECTORS_PER_BLOCK - off0;
    if (cnt0 > sector_count) {
        cnt0 = sector_count;
    }
    cnt1 = sector_count - cnt0;

    skip_read0 = (off0 == 0 && cnt0 == blk_valid_sectors(state, blk0));
    if (!blk_fetch_block(state, backend, blk0, skip_read0, &slot0)) {
        blk_format_reply(response, MICROS_BLK_MESSAGE_WRITE, MICROS_BLK_RESULT_IO, 0, 0, 0, 0, 0);
        return;
    }
    if (cnt1 > 0) {
        skip_read1 = (cnt1 == blk_valid_sectors(state, blk0 + 1u));
        if (!blk_fetch_block(state, backend, blk0 + 1u, skip_read1, &slot1)) {
            blk_format_reply(response, MICROS_BLK_MESSAGE_WRITE, MICROS_BLK_RESULT_IO, 0, 0, 0, 0, 0);
            return;
        }
    }

    /* Both slots resident: commit write slices atomically */
    blk_copy_bytes(
        &state->cache[slot0].data[(size_t)off0 * MICROS_BLK_SECTOR_SIZE],
        state->bounce,
        (size_t)cnt0 * MICROS_BLK_SECTOR_SIZE
    );
    if (!state->cache[slot0].dirty) {
        state->cache[slot0].dirty = true;
        ++state->dirty_count;
    }
    if (cnt1 > 0) {
        blk_copy_bytes(
            state->cache[slot1].data,
            &state->bounce[(size_t)cnt0 * MICROS_BLK_SECTOR_SIZE],
            (size_t)cnt1 * MICROS_BLK_SECTOR_SIZE
        );
        if (!state->cache[slot1].dirty) {
            state->cache[slot1].dirty = true;
            ++state->dirty_count;
        }
    }
    ++state->write_ops;

    if ((flags & MICROS_BLK_WRITE_FLAG_FUA) != 0) {
        if (!blk_flush_all(state, backend, NULL)) {
            blk_format_reply(response, MICROS_BLK_MESSAGE_WRITE, MICROS_BLK_RESULT_IO, 0, 0, 0, 0, 0);
            return;
        }
    }

    blk_format_reply(
        response,
        MICROS_BLK_MESSAGE_WRITE,
        MICROS_BLK_RESULT_OK,
        sector_count,
        lba,
        (uint64_t)total_bytes,
        0,
        0
    );
}

void micros_blk_handle_request(
    struct micros_blk_state *state,
    const struct micros_blk_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t version;

    if (state == NULL || backend == NULL || request == NULL || response == NULL) {
        return;
    }
    if (!state->initialized) {
        blk_format_reply(response, request->type, MICROS_BLK_RESULT_NOT_READY, 0, 0, 0, 0, 0);
        return;
    }
    version = blk_read_u32_le(&request->payload[0]);
    if (version != MICROS_BLK_PROTOCOL_VERSION) {
        blk_format_reply(response, request->type, MICROS_BLK_RESULT_BAD_VERSION, 0, 0, 0, 0, 0);
        return;
    }

    switch (request->type) {
    case MICROS_BLK_MESSAGE_INFO:
        if (!blk_bytes_are_zero(&request->payload[4], 44)) {
            blk_format_reply(response, MICROS_BLK_MESSAGE_INFO, MICROS_BLK_RESULT_MALFORMED, 0, 0, 0, 0, 0);
            return;
        }
        blk_format_reply(
            response,
            MICROS_BLK_MESSAGE_INFO,
            MICROS_BLK_RESULT_OK,
            state->device_info.flags,
            state->device_info.capacity_sectors,
            state->device_info.sector_size,
            MICROS_BLK_BLOCK_SIZE,
            MICROS_BLK_CACHE_BLOCK_CAPACITY
        );
        return;
    case MICROS_BLK_MESSAGE_READ:
        blk_handle_read(state, backend, request, response);
        return;
    case MICROS_BLK_MESSAGE_WRITE:
        blk_handle_write(state, backend, request, response);
        return;
    case MICROS_BLK_MESSAGE_FLUSH: {
        uint32_t flushed = 0;

        if (!blk_bytes_are_zero(&request->payload[4], 44)) {
            blk_format_reply(response, MICROS_BLK_MESSAGE_FLUSH, MICROS_BLK_RESULT_MALFORMED, 0, 0, 0, 0, 0);
            return;
        }
        if (!blk_flush_all(state, backend, &flushed)) {
            blk_format_reply(response, MICROS_BLK_MESSAGE_FLUSH, MICROS_BLK_RESULT_IO, 0, 0, 0, 0, 0);
            return;
        }
        blk_format_reply(response, MICROS_BLK_MESSAGE_FLUSH, MICROS_BLK_RESULT_OK, flushed, 0, 0, 0, 0);
        return;
    }
    case MICROS_BLK_MESSAGE_STATS:
        if (!blk_bytes_are_zero(&request->payload[4], 44)) {
            blk_format_reply(response, MICROS_BLK_MESSAGE_STATS, MICROS_BLK_RESULT_MALFORMED, 0, 0, 0, 0, 0);
            return;
        }
        blk_format_reply(
            response,
            MICROS_BLK_MESSAGE_STATS,
            MICROS_BLK_RESULT_OK,
            (uint32_t)state->dirty_count,
            state->read_ops,
            state->write_ops,
            state->cache_hits,
            state->cache_misses
        );
        return;
    default:
        blk_format_reply(response, request->type, MICROS_BLK_RESULT_BAD_TYPE, 0, 0, 0, 0, 0);
        return;
    }
}
