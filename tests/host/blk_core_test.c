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

#define EXPECT_TRUE(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

#define TEST_EVICT_BLOCKS (MICROS_BLK_CACHE_BLOCK_CAPACITY + 4U)
#define TEST_TAIL_LBA (TEST_EVICT_BLOCKS * 8U)
#define TEST_SECTORS (TEST_TAIL_LBA + 5U) /* intentionally non-multiple of 8 (full blocks + 5 tail sectors) */

static uint32_t read_u32(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static uint64_t read_u64(const uint8_t *b)
{
    return (uint64_t)read_u32(b) | ((uint64_t)read_u32(b + 4) << 32);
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

struct mock_blk_env {
    uint8_t disk[TEST_SECTORS * MICROS_BLK_SECTOR_SIZE];
    uint8_t caller_buf[MICROS_BLK_MAX_TRANSFER_BYTES];
    bool fail_grant_from;
    bool fail_grant_to;
    bool fail_hw_read;
    bool fail_hw_write;
    bool fail_hw_flush;
    size_t hw_reads;
    size_t hw_writes;
    size_t hw_flushes;
};

static bool mock_copy_from(
    void *ctx,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *dst,
    size_t len
)
{
    struct mock_blk_env *env = ctx;

    (void)caller;
    (void)grant;
    if (env->fail_grant_from || len > sizeof(env->caller_buf)) {
        return false;
    }
    memcpy(dst, env->caller_buf, len);
    return true;
}

static bool mock_copy_to(
    void *ctx,
    micros_endpoint_t caller,
    micros_grant_t grant,
    const uint8_t *src,
    size_t len
)
{
    struct mock_blk_env *env = ctx;

    (void)caller;
    (void)grant;
    if (env->fail_grant_to || len > sizeof(env->caller_buf)) {
        return false;
    }
    memcpy(env->caller_buf, src, len);
    return true;
}

static bool mock_hw_read(void *ctx, uint64_t lba, uint32_t cnt, uint8_t *dst)
{
    struct mock_blk_env *env = ctx;

    ++env->hw_reads;
    if (env->fail_hw_read || lba + cnt > TEST_SECTORS) {
        return false;
    }
    memcpy(dst, &env->disk[lba * MICROS_BLK_SECTOR_SIZE], (size_t)cnt * MICROS_BLK_SECTOR_SIZE);
    return true;
}

static bool mock_hw_write(void *ctx, uint64_t lba, uint32_t cnt, const uint8_t *src)
{
    struct mock_blk_env *env = ctx;

    ++env->hw_writes;
    if (env->fail_hw_write || lba + cnt > TEST_SECTORS) {
        return false;
    }
    memcpy(&env->disk[lba * MICROS_BLK_SECTOR_SIZE], src, (size_t)cnt * MICROS_BLK_SECTOR_SIZE);
    return true;
}

static bool mock_hw_flush(void *ctx)
{
    struct mock_blk_env *env = ctx;

    ++env->hw_flushes;
    return !env->fail_hw_flush;
}

static struct micros_blk_backend make_backend(struct mock_blk_env *env)
{
    return (struct micros_blk_backend){
        .context = env,
        .copy_from_caller = mock_copy_from,
        .copy_to_caller = mock_copy_to,
        .hw_read = mock_hw_read,
        .hw_write = mock_hw_write,
        .hw_flush = mock_hw_flush,
    };
}

static int32_t rep_res(const struct micros_ipc_message *rep)
{
    return (int32_t)read_u32(&rep->payload[8]);
}

static bool test_info_rw_cache_eviction_and_tail_block(void)
{
    static struct micros_blk_state st;
    static struct mock_blk_env env;
    struct micros_blk_backend backend = make_backend(&env);
    struct micros_blk_device_info info = {
        .version = MICROS_BLK_DEVICE_INFO_VERSION,
        .flags = MICROS_BLK_INFO_FLAG_FLUSH,
        .capacity_sectors = TEST_SECTORS,
        .sector_size = MICROS_BLK_SECTOR_SIZE,
        .max_transfer_sectors = MICROS_BLK_MAX_TRANSFER_SECTORS,
        .reserved = 0,
    };
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    uint32_t blk;
    size_t i;

    memset(&env, 0, sizeof(env));
    EXPECT_TRUE(micros_blk_state_initialize(&st, &info));

    /* INFO */
    memset(&req, 0, sizeof(req));
    req.source = 0x1005;
    req.type = MICROS_BLK_MESSAGE_INFO;
    write_u32(&req.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_OK);
    EXPECT_TRUE(read_u64(&rep.payload[16]) == TEST_SECTORS);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == MICROS_BLK_SECTOR_SIZE);
    EXPECT_TRUE(read_u64(&rep.payload[32]) == MICROS_BLK_BLOCK_SIZE);
    EXPECT_TRUE(read_u64(&rep.payload[40]) == MICROS_BLK_CACHE_BLOCK_CAPACITY);

    /* Write capacity+4 full 4 KiB blocks to exercise dirty LRU eviction */
    for (blk = 0; blk < TEST_EVICT_BLOCKS; ++blk) {
        for (i = 0; i < MICROS_BLK_BLOCK_SIZE; ++i) {
            env.caller_buf[i] = (uint8_t)((blk * 19u + i) & 0xffu);
        }
        memset(&req, 0, sizeof(req));
        req.source = 0x1005;
        req.type = MICROS_BLK_MESSAGE_WRITE;
        write_u32(&req.payload[0], MICROS_BLK_PROTOCOL_VERSION);
        write_u64(&req.payload[8], (uint64_t)blk * 8u);
        write_u32(&req.payload[16], 8);
        write_u32(&req.payload[20], 1);
        micros_blk_handle_request(&st, &backend, &req, &rep);
        EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_OK);
    }
    /* Full-block writes skip hw_read; 4 dirty blocks evicted to disk */
    EXPECT_TRUE(env.hw_reads == 0);
    EXPECT_TRUE(env.hw_writes == 4);
    EXPECT_TRUE(st.used_count == MICROS_BLK_CACHE_BLOCK_CAPACITY);
    EXPECT_TRUE(st.dirty_count == MICROS_BLK_CACHE_BLOCK_CAPACITY);

    /* Regression check (ADR-0263 review): Fibonacci hash spreads across all 128 buckets */
    {
        size_t hi_occupied = 0;

        for (i = 64; i < MICROS_BLK_CACHE_HASH_CAPACITY; ++i) {
            if (st.hash_table[i] >= 0) {
                ++hi_occupied;
            }
        }
        EXPECT_TRUE(hi_occupied >= 16);
    }

    /* Unaligned write spanning blocks 0 and 1 (LBA 6, count 4) + FUA */
    for (i = 0; i < 4 * MICROS_BLK_SECTOR_SIZE; ++i) {
        env.caller_buf[i] = (uint8_t)(0xa5u ^ (i & 0xffu));
    }
    memset(&req, 0, sizeof(req));
    req.source = 0x1005;
    req.type = MICROS_BLK_MESSAGE_WRITE;
    write_u32(&req.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    write_u32(&req.payload[4], MICROS_BLK_WRITE_FLAG_FUA);
    write_u64(&req.payload[8], 6);
    write_u32(&req.payload[16], 4);
    write_u32(&req.payload[20], 1);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_OK);
    EXPECT_TRUE(st.dirty_count == 0);
    EXPECT_TRUE(env.hw_flushes == 1);

    /* Tail partial block write (TEST_TAIL_LBA..TEST_TAIL_LBA+4 = 5 sectors) */
    for (i = 0; i < 5 * MICROS_BLK_SECTOR_SIZE; ++i) {
        env.caller_buf[i] = (uint8_t)(0x5au ^ (i & 0xffu));
    }
    memset(&req, 0, sizeof(req));
    req.source = 0x1005;
    req.type = MICROS_BLK_MESSAGE_WRITE;
    write_u32(&req.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    write_u64(&req.payload[8], TEST_TAIL_LBA);
    write_u32(&req.payload[16], 5);
    write_u32(&req.payload[20], 1);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_OK);

    /* FLUSH flushes tail block to disk */
    memset(&req, 0, sizeof(req));
    req.source = 0x1005;
    req.type = MICROS_BLK_MESSAGE_FLUSH;
    write_u32(&req.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_OK);
    EXPECT_TRUE(read_u32(&rep.payload[12]) == 1);
    EXPECT_TRUE(st.dirty_count == 0);

    /* Read back unaligned span (LBA 6, count 4) and verify exact bytes */
    memset(env.caller_buf, 0, sizeof(env.caller_buf));
    memset(&req, 0, sizeof(req));
    req.source = 0x1005;
    req.type = MICROS_BLK_MESSAGE_READ;
    write_u32(&req.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    write_u64(&req.payload[8], 6);
    write_u32(&req.payload[16], 4);
    write_u32(&req.payload[20], 2);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_OK);
    for (i = 0; i < 4 * MICROS_BLK_SECTOR_SIZE; ++i) {
        EXPECT_TRUE(env.caller_buf[i] == (uint8_t)(0xa5u ^ (i & 0xffu)));
    }

    /* Read back tail partial block (TEST_TAIL_LBA, count 5) */
    memset(env.caller_buf, 0, sizeof(env.caller_buf));
    write_u64(&req.payload[8], TEST_TAIL_LBA);
    write_u32(&req.payload[16], 5);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_OK);
    for (i = 0; i < 5 * MICROS_BLK_SECTOR_SIZE; ++i) {
        EXPECT_TRUE(env.caller_buf[i] == (uint8_t)(0x5au ^ (i & 0xffu)));
    }

    /* Out-of-range, overflow, grant failure, and read-only checks */
    write_u64(&req.payload[8], TEST_TAIL_LBA + 1U);
    write_u32(&req.payload[16], 5);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_RANGE);

    write_u64(&req.payload[8], UINT64_MAX);
    write_u32(&req.payload[16], 1);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_RANGE);

    env.fail_grant_from = true;
    req.type = MICROS_BLK_MESSAGE_WRITE;
    write_u64(&req.payload[8], 0);
    write_u32(&req.payload[16], 1);
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_GRANT);
    env.fail_grant_from = false;

    /* Read-only device rejects WRITE */
    info.flags |= MICROS_BLK_INFO_FLAG_READ_ONLY;
    EXPECT_TRUE(micros_blk_state_initialize(&st, &info));
    micros_blk_handle_request(&st, &backend, &req, &rep);
    EXPECT_TRUE(rep_res(&rep) == MICROS_BLK_RESULT_READ_ONLY);
    return true;
}

int main(void)
{
    if (!test_info_rw_cache_eviction_and_tail_block()) {
        return 1;
    }
    return 0;
}
