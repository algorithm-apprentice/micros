#include "servers/vfs/vfs_virtual_internal.h"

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
            } else if (!state->csprng_hw_seeded) {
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


enum micros_vfs_core_error vfs_dev_handle_chardev_write(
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
        uint64_t ticks = vfs_virt_query_monotonic_ticks(io);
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

enum micros_vfs_core_error vfs_dev_handle_chardev_read(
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
    uint64_t ticks = is_rand ? vfs_virt_query_monotonic_ticks(io) : 0U;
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
