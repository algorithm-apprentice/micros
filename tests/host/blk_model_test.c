#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/blk.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "servers/blk/blk_core.h"

#define MODEL_STEPS 16384
#define MODEL_SECTORS 253 /* non-4KiB-aligned disk (31 full blocks + 5 tail sectors) */

static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static uint32_t read_u32(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void write_u32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void write_u64(uint8_t *b, uint64_t v)
{
    write_u32(b, (uint32_t)v);
    write_u32(b + 4, (uint32_t)(v >> 32));
}

struct model_env {
    uint8_t hw_disk[MODEL_SECTORS * MICROS_BLK_SECTOR_SIZE];
    uint8_t caller_buf[MICROS_BLK_MAX_TRANSFER_BYTES];
    uint8_t fail_mode; /* 0=none, 1=hw_read, 2=hw_write, 3=hw_flush */
};

static bool m_copy_from(
    void *ctx,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *dst,
    size_t len
)
{
    struct model_env *e = ctx;

    (void)caller;
    (void)grant;
    memcpy(dst, e->caller_buf, len);
    return true;
}

static bool m_copy_to(
    void *ctx,
    micros_endpoint_t caller,
    micros_grant_t grant,
    const uint8_t *src,
    size_t len
)
{
    struct model_env *e = ctx;

    (void)caller;
    (void)grant;
    memcpy(e->caller_buf, src, len);
    return true;
}

static bool m_hw_read(void *ctx, uint64_t lba, uint32_t cnt, uint8_t *dst)
{
    struct model_env *e = ctx;

    if (e->fail_mode == 1 || lba + cnt > MODEL_SECTORS) {
        return false;
    }
    memcpy(dst, &e->hw_disk[lba * MICROS_BLK_SECTOR_SIZE], (size_t)cnt * MICROS_BLK_SECTOR_SIZE);
    return true;
}

static bool m_hw_write(void *ctx, uint64_t lba, uint32_t cnt, const uint8_t *src)
{
    struct model_env *e = ctx;

    if (e->fail_mode == 2 || lba + cnt > MODEL_SECTORS) {
        return false;
    }
    memcpy(&e->hw_disk[lba * MICROS_BLK_SECTOR_SIZE], src, (size_t)cnt * MICROS_BLK_SECTOR_SIZE);
    return true;
}

static bool m_hw_flush(void *ctx)
{
    struct model_env *e = ctx;

    return e->fail_mode != 3;
}

static bool check_invariants(
    const struct micros_blk_state *sut,
    const struct model_env *env,
    const uint8_t oracle[MODEL_SECTORS * MICROS_BLK_SECTOR_SIZE],
    uint64_t seed,
    size_t step
)
{
    bool seen[MICROS_BLK_CACHE_BLOCK_CAPACITY];
    size_t lru_count = 0;
    size_t dirty_observed = 0;
    size_t hash_entries = 0;
    int16_t cur;
    int16_t prev = -1;
    size_t i;

    memset(seen, 0, sizeof(seen));
    if (sut->used_count > MICROS_BLK_CACHE_BLOCK_CAPACITY) {
        fprintf(stderr, "seed=%llu step=%zu used_count overflow\n", (unsigned long long)seed, step);
        return false;
    }

    /* 1. Verify LRU doubly-linked list matches valid slots [0..used_count-1] */
    cur = sut->lru_head;
    while (cur != -1) {
        if (
            cur < 0
            || cur >= (int16_t)sut->used_count
            || seen[cur]
            || !sut->cache[cur].valid
            || sut->cache[cur].lru_prev != prev
        ) {
            fprintf(stderr, "seed=%llu step=%zu corrupt LRU chain at %d\n", (unsigned long long)seed, step, (int)cur);
            return false;
        }
        seen[cur] = true;
        ++lru_count;
        if (sut->cache[cur].dirty) {
            ++dirty_observed;
        }
        prev = cur;
        cur = sut->cache[cur].lru_next;
    }
    if (lru_count != sut->used_count || prev != sut->lru_tail || dirty_observed != sut->dirty_count) {
        fprintf(stderr, "seed=%llu step=%zu lru/dirty count mismatch\n", (unsigned long long)seed, step);
        return false;
    }
    for (i = sut->used_count; i < MICROS_BLK_CACHE_BLOCK_CAPACITY; ++i) {
        if (sut->cache[i].valid || sut->cache[i].dirty) {
            fprintf(stderr, "seed=%llu step=%zu non-empty unused slot %zu\n", (unsigned long long)seed, step, i);
            return false;
        }
    }

    /* 2. Verify hash table bijection (zero duplicates, exact count == used_count) */
    for (i = 0; i < MICROS_BLK_CACHE_HASH_CAPACITY; ++i) {
        int16_t slot = sut->hash_table[i];

        if (slot != -1) {
            if (slot < 0 || slot >= (int16_t)sut->used_count || !sut->cache[slot].valid) {
                fprintf(stderr, "seed=%llu step=%zu bad hash slot %d at %zu\n", (unsigned long long)seed, step, (int)slot, i);
                return false;
            }
            ++hash_entries;
        }
    }
    if (hash_entries != sut->used_count) {
        fprintf(stderr, "seed=%llu step=%zu hash count %zu != used %u\n", (unsigned long long)seed, step, hash_entries, (unsigned)sut->used_count);
        return false;
    }

    /* 3. Verify every cached block matches oracle, and if clean matches hw_disk */
    for (i = 0; i < sut->used_count; ++i) {
        uint64_t lba = sut->cache[i].block_index * MICROS_BLK_SECTORS_PER_BLOCK;
        uint64_t rem = MODEL_SECTORS - lba;
        size_t bytes = (size_t)(rem < 8 ? rem : 8) * MICROS_BLK_SECTOR_SIZE;

        if (memcmp(sut->cache[i].data, &oracle[lba * MICROS_BLK_SECTOR_SIZE], bytes) != 0) {
            fprintf(stderr, "seed=%llu step=%zu cached block %llu diverges from oracle\n", (unsigned long long)seed, step, (unsigned long long)sut->cache[i].block_index);
            return false;
        }
        if (!sut->cache[i].dirty) {
            if (memcmp(sut->cache[i].data, &env->hw_disk[lba * MICROS_BLK_SECTOR_SIZE], bytes) != 0) {
                fprintf(stderr, "seed=%llu step=%zu clean block %llu diverges from hw_disk\n", (unsigned long long)seed, step, (unsigned long long)sut->cache[i].block_index);
                return false;
            }
        }
    }

    /* 4. When dirty_count == 0, entire hw_disk must equal oracle */
    if (sut->dirty_count == 0) {
        if (memcmp(env->hw_disk, oracle, sizeof(env->hw_disk)) != 0) {
            fprintf(stderr, "seed=%llu step=%zu clean state hw_disk != oracle\n", (unsigned long long)seed, step);
            return false;
        }
    }
    return true;
}

int main(void)
{
    static struct micros_blk_state sut;
    static struct model_env env;
    static uint8_t oracle[MODEL_SECTORS * MICROS_BLK_SECTOR_SIZE];
    const uint64_t seed = UINT64_C(0x424c4b4d4f44454c);
    uint64_t rng = seed;
    const struct micros_blk_device_info info = {
        .version = MICROS_BLK_DEVICE_INFO_VERSION,
        .flags = MICROS_BLK_INFO_FLAG_FLUSH,
        .capacity_sectors = MODEL_SECTORS,
        .sector_size = MICROS_BLK_SECTOR_SIZE,
        .max_transfer_sectors = MICROS_BLK_MAX_TRANSFER_SECTORS,
        .reserved = 0,
    };
    const struct micros_blk_backend backend = {
        .context = &env,
        .copy_from_caller = m_copy_from,
        .copy_to_caller = m_copy_to,
        .hw_read = m_hw_read,
        .hw_write = m_hw_write,
        .hw_flush = m_hw_flush,
    };
    size_t step;

    memset(&env, 0, sizeof(env));
    memset(oracle, 0, sizeof(oracle));
    if (!micros_blk_state_initialize(&sut, &info)) {
        return 1;
    }

    for (step = 0; step < MODEL_STEPS; ++step) {
        uint64_t op = rng_next(&rng) % 10;
        uint64_t fault = rng_next(&rng) % 32;
        struct micros_ipc_message req;
        struct micros_ipc_message rep;
        int32_t res;

        env.fail_mode = (fault >= 1 && fault <= 3) ? (uint8_t)fault : 0;
        memset(&req, 0, sizeof(req));
        req.source = 0x1005;
        write_u32(&req.payload[0], MICROS_BLK_PROTOCOL_VERSION);

        if (op < 4) {
            /* READ */
            uint32_t cnt = (uint32_t)(1 + (rng_next(&rng) % 8));
            uint64_t lba = rng_next(&rng) % (MODEL_SECTORS - cnt + 1);

            req.type = MICROS_BLK_MESSAGE_READ;
            write_u64(&req.payload[8], lba);
            write_u32(&req.payload[16], cnt);
            write_u32(&req.payload[20], 1);
            micros_blk_handle_request(&sut, &backend, &req, &rep);
            res = (int32_t)read_u32(&rep.payload[8]);
            if (res == MICROS_BLK_RESULT_OK) {
                if (
                    memcmp(
                        env.caller_buf,
                        &oracle[lba * MICROS_BLK_SECTOR_SIZE],
                        (size_t)cnt * MICROS_BLK_SECTOR_SIZE
                    ) != 0
                ) {
                    fprintf(stderr, "seed=%llu step=%zu READ data mismatch lba=%llu cnt=%u\n", (unsigned long long)seed, step, (unsigned long long)lba, cnt);
                    return 1;
                }
            } else if (res != MICROS_BLK_RESULT_IO) {
                fprintf(stderr, "seed=%llu step=%zu READ unexpected res=%d\n", (unsigned long long)seed, step, res);
                return 1;
            }
        } else if (op < 8) {
            /* WRITE */
            uint32_t cnt = (uint32_t)(1 + (rng_next(&rng) % 8));
            uint64_t lba = rng_next(&rng) % (MODEL_SECTORS - cnt + 1);
            bool fua = (rng_next(&rng) % 5) == 0;
            size_t i;

            for (i = 0; i < (size_t)cnt * MICROS_BLK_SECTOR_SIZE; ++i) {
                env.caller_buf[i] = (uint8_t)((step * 13u + i * 7u) & 0xffu);
            }
            req.type = MICROS_BLK_MESSAGE_WRITE;
            write_u32(&req.payload[4], fua ? MICROS_BLK_WRITE_FLAG_FUA : 0);
            write_u64(&req.payload[8], lba);
            write_u32(&req.payload[16], cnt);
            write_u32(&req.payload[20], 1);
            {
                uint64_t writes_before = sut.write_ops;

                micros_blk_handle_request(&sut, &backend, &req, &rep);
                res = (int32_t)read_u32(&rep.payload[8]);
                if (sut.write_ops > writes_before) {
                    memcpy(
                        &oracle[lba * MICROS_BLK_SECTOR_SIZE],
                        env.caller_buf,
                        (size_t)cnt * MICROS_BLK_SECTOR_SIZE
                    );
                }
                if (res != MICROS_BLK_RESULT_OK && res != MICROS_BLK_RESULT_IO) {
                    fprintf(stderr, "seed=%llu step=%zu WRITE unexpected res=%d\n", (unsigned long long)seed, step, res);
                    return 1;
                }
            }
        } else if (op == 8) {
            /* FLUSH */
            req.type = MICROS_BLK_MESSAGE_FLUSH;
            micros_blk_handle_request(&sut, &backend, &req, &rep);
            res = (int32_t)read_u32(&rep.payload[8]);
            if (res == MICROS_BLK_RESULT_OK) {
                if (sut.dirty_count != 0) {
                    fprintf(stderr, "seed=%llu step=%zu FLUSH left dirty blocks\n", (unsigned long long)seed, step);
                    return 1;
                }
            } else if (res != MICROS_BLK_RESULT_IO) {
                fprintf(stderr, "seed=%llu step=%zu FLUSH unexpected res=%d\n", (unsigned long long)seed, step, res);
                return 1;
            }
        } else {
            /* Simulated cold reboot after clean FLUSH */
            env.fail_mode = 0;
            req.type = MICROS_BLK_MESSAGE_FLUSH;
            micros_blk_handle_request(&sut, &backend, &req, &rep);
            if ((int32_t)read_u32(&rep.payload[8]) != MICROS_BLK_RESULT_OK) {
                fprintf(stderr, "seed=%llu step=%zu reboot FLUSH failed\n", (unsigned long long)seed, step);
                return 1;
            }
            if (!micros_blk_state_initialize(&sut, &info)) {
                return 1;
            }
        }

        if (!check_invariants(&sut, &env, oracle, seed, step)) {
            return 1;
        }
    }
    return 0;
}
