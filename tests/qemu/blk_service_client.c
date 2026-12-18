#include "lib/runtime/raw_syscall.h"
#include "micros/blk.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/device_control.h"
#include "micros/ds.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "tests/qemu/blk_service_protocol.h"
#include "tests/qemu/ds_service_client.h"

extern void micros_blk_service_test_report(uint64_t code, uint64_t detail);

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct ds_test_client blk_ds_client;
static micros_endpoint_t blk_endpoint;
static uint8_t io_buf[MICROS_BLK_MAX_TRANSFER_BYTES];
static volatile uint64_t blk_client_data = UINT64_C(0x424c4b434c490001);

static bool wait_bootstrap_sealed(void)
{
    struct micros_ipc_message msg;

    for (;;) {
        ds_test_clear(&msg, sizeof(msg));
        if (
            micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg)
                != MICROS_SYSCALL_ABI_OK
        ) {
            return false;
        }
        if (
            msg.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
            && (
                ds_test_read_u64(&msg.payload[0])
                & MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED
            ) != 0
        ) {
            return true;
        }
    }
}

static uint8_t pattern_byte_evict(uint64_t lba, size_t offset)
{
    return (uint8_t)(((lba * 31u) + (offset * 7u) + 0x3du) & 0xffu);
}

static uint8_t pattern_byte_fua(uint64_t lba, size_t offset)
{
    return (uint8_t)(((lba * 53u) ^ (offset * 11u) ^ 0xa5u) & 0xffu);
}

static uint8_t pattern_byte_tail(size_t offset)
{
    return (uint8_t)((0x5au ^ (offset * 13u)) & 0xffu);
}

static bool blk_call_info(
    uint32_t *flags_out,
    uint64_t *cap_out,
    uint64_t *sec_size_out,
    uint64_t *blk_size_out,
    uint64_t *cache_blks_out
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_BLK_MESSAGE_INFO;
    ds_test_write_u32(&msg.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    if (
        micros_runtime_call(blk_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != blk_endpoint
        || msg.type != MICROS_BLK_MESSAGE_RESULT
        || (int32_t)ds_test_read_u32(&msg.payload[8]) != MICROS_BLK_RESULT_OK
    ) {
        return false;
    }
    *flags_out = ds_test_read_u32(&msg.payload[12]);
    *cap_out = ds_test_read_u64(&msg.payload[16]);
    *sec_size_out = ds_test_read_u64(&msg.payload[24]);
    *blk_size_out = ds_test_read_u64(&msg.payload[32]);
    *cache_blks_out = ds_test_read_u64(&msg.payload[40]);
    return true;
}

static bool blk_call_stats(
    uint32_t *dirty_out,
    uint64_t *reads_out,
    uint64_t *writes_out,
    uint64_t *hits_out,
    uint64_t *misses_out
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_BLK_MESSAGE_STATS;
    ds_test_write_u32(&msg.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    if (
        micros_runtime_call(blk_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != blk_endpoint
        || msg.type != MICROS_BLK_MESSAGE_RESULT
        || (int32_t)ds_test_read_u32(&msg.payload[8]) != MICROS_BLK_RESULT_OK
    ) {
        return false;
    }
    *dirty_out = ds_test_read_u32(&msg.payload[12]);
    *reads_out = ds_test_read_u64(&msg.payload[16]);
    *writes_out = ds_test_read_u64(&msg.payload[24]);
    *hits_out = ds_test_read_u64(&msg.payload[32]);
    *misses_out = ds_test_read_u64(&msg.payload[40]);
    return true;
}

static bool blk_call_flush(uint32_t *flushed_out)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_BLK_MESSAGE_FLUSH;
    ds_test_write_u32(&msg.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    if (
        micros_runtime_call(blk_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != blk_endpoint
        || msg.type != MICROS_BLK_MESSAGE_RESULT
        || (int32_t)ds_test_read_u32(&msg.payload[8]) != MICROS_BLK_RESULT_OK
    ) {
        return false;
    }
    if (flushed_out != NULL) {
        *flushed_out = ds_test_read_u32(&msg.payload[12]);
    }
    return true;
}

static bool blk_call_rw(
    uint32_t msg_type,
    uint32_t flags,
    uint64_t lba,
    uint32_t sector_count,
    uint32_t grant_perm,
    int32_t expected_res
)
{
    micros_grant_t g = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    if (
        micros_runtime_grant_create(
            blk_endpoint,
            (uintptr_t)io_buf,
            (size_t)sector_count * MICROS_BLK_SECTOR_SIZE,
            grant_perm,
            &g
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = msg_type;
    ds_test_write_u32(&msg.payload[0], MICROS_BLK_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[4], flags);
    ds_test_write_u64(&msg.payload[8], lba);
    ds_test_write_u32(&msg.payload[16], sector_count);
    ds_test_write_u32(&msg.payload[20], g);
    ok = micros_runtime_call(blk_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == blk_endpoint
        && msg.type == MICROS_BLK_MESSAGE_RESULT
        && (int32_t)ds_test_read_u32(&msg.payload[8]) == expected_res;
    if (micros_runtime_grant_revoke(g) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static void run_boot1(void)
{
    uint32_t blk;
    uint32_t dirty = 0;
    uint32_t flushed = 0;
    uint64_t r = 0, w = 0, h = 0, m = 0;
    size_t i;

    /* 1. Write capacity+4 full 4 KiB blocks -> triggers 4 real dirty LRU evictions */
    for (blk = 1; blk <= MICROS_BLK_TEST_EVICT_BLOCKS; ++blk) {
        uint64_t base_lba = (uint64_t)blk * 8u;
        uint32_t s;

        for (s = 0; s < 8; ++s) {
            for (i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
                io_buf[(size_t)s * MICROS_BLK_SECTOR_SIZE + i] =
                    pattern_byte_evict(base_lba + s, i);
            }
        }
        if (
            !blk_call_rw(
                MICROS_BLK_MESSAGE_WRITE,
                0,
                base_lba,
                8,
                MICROS_GRANT_PERMISSION_READ,
                MICROS_BLK_RESULT_OK
            )
        ) {
            micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 1);
            __builtin_trap();
        }
    }
    if (
        !blk_call_stats(&dirty, &r, &w, &h, &m)
        || dirty != MICROS_BLK_CACHE_BLOCK_CAPACITY
        || w < 4u
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 9);
        __builtin_trap();
    }

    /* 2. Unaligned multi-block write at LBA 14..17 (spans block 1 -> block 2) with FUA */
    for (uint32_t s = 0; s < 4; ++s) {
        for (i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
            io_buf[(size_t)s * MICROS_BLK_SECTOR_SIZE + i] =
                pattern_byte_fua(14u + s, i);
        }
    }
    if (
        !blk_call_rw(
            MICROS_BLK_MESSAGE_WRITE,
            MICROS_BLK_WRITE_FLAG_FUA,
            14,
            4,
            MICROS_GRANT_PERMISSION_READ,
            MICROS_BLK_RESULT_OK
        )
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 2);
        __builtin_trap();
    }
    if (!blk_call_stats(&dirty, &r, &w, &h, &m) || dirty != 0) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 3);
        __builtin_trap();
    }

    /* 3. Write dirty tail sector, verify dirty==1, then explicit FLUSH */
    for (i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
        io_buf[i] = pattern_byte_tail(i);
    }
    if (
        !blk_call_rw(
            MICROS_BLK_MESSAGE_WRITE,
            0,
            MICROS_BLK_TEST_TAIL_LBA,
            1,
            MICROS_GRANT_PERMISSION_READ,
            MICROS_BLK_RESULT_OK
        )
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 4);
        __builtin_trap();
    }
    if (!blk_call_stats(&dirty, &r, &w, &h, &m) || dirty != 1) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 5);
        __builtin_trap();
    }
    if (!blk_call_flush(&flushed) || flushed != 1) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 6);
        __builtin_trap();
    }
    if (!blk_call_stats(&dirty, &r, &w, &h, &m) || dirty != 0) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 7);
        __builtin_trap();
    }

    /* 4. Commit Boot 1 superblock marker at LBA 0 with FUA */
    ds_test_clear(io_buf, MICROS_BLK_SECTOR_SIZE);
    ds_test_write_u64(&io_buf[0], MICROS_BLK_TEST_SUPERBLOCK_MAGIC);
    ds_test_write_u64(&io_buf[8], 1);
    if (
        !blk_call_rw(
            MICROS_BLK_MESSAGE_WRITE,
            MICROS_BLK_WRITE_FLAG_FUA,
            0,
            1,
            MICROS_GRANT_PERMISSION_READ,
            MICROS_BLK_RESULT_OK
        )
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT1, 8);
        __builtin_trap();
    }

    micros_blk_service_test_report(MICROS_BLK_TEST_REPORT_BOOT1_MAGIC, 0);
    __builtin_trap();
}

static void run_boot2(void)
{
    uint32_t blk;
    uint32_t dirty = 0;
    uint64_t r = 0, w = 0, h_before = 0, h_after = 0, m = 0;
    size_t i;

    /* 1. Verify all evicted+cached blocks, including FUA overwrite at LBA 14..17 */
    for (blk = 1; blk <= MICROS_BLK_TEST_EVICT_BLOCKS; ++blk) {
        uint64_t base_lba = (uint64_t)blk * 8u;
        uint32_t s;

        ds_test_clear(io_buf, MICROS_BLK_BLOCK_SIZE);
        if (
            !blk_call_rw(
                MICROS_BLK_MESSAGE_READ,
                0,
                base_lba,
                8,
                MICROS_GRANT_PERMISSION_WRITE,
                MICROS_BLK_RESULT_OK
            )
        ) {
            micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 1);
            __builtin_trap();
        }
        for (s = 0; s < 8; ++s) {
            uint64_t lba = base_lba + s;

            for (i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
                uint8_t exp = (lba >= 14 && lba <= 17)
                    ? pattern_byte_fua(lba, i)
                    : pattern_byte_evict(lba, i);

                if (io_buf[(size_t)s * MICROS_BLK_SECTOR_SIZE + i] != exp) {
                    micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 2);
                    __builtin_trap();
                }
            }
        }
    }

    /* 2. Verify flushed tail sector */
    ds_test_clear(io_buf, MICROS_BLK_SECTOR_SIZE);
    if (
        !blk_call_rw(
            MICROS_BLK_MESSAGE_READ,
            0,
            MICROS_BLK_TEST_TAIL_LBA,
            1,
            MICROS_GRANT_PERMISSION_WRITE,
            MICROS_BLK_RESULT_OK
        )
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 3);
        __builtin_trap();
    }
    for (i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
        if (io_buf[i] != pattern_byte_tail(i)) {
            micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 4);
            __builtin_trap();
        }
    }

    /* 3. Verify cache hit on immediate re-read of tail sector */
    if (!blk_call_stats(&dirty, &r, &w, &h_before, &m)) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 5);
        __builtin_trap();
    }
    if (
        !blk_call_rw(
            MICROS_BLK_MESSAGE_READ,
            0,
            MICROS_BLK_TEST_TAIL_LBA,
            1,
            MICROS_GRANT_PERMISSION_WRITE,
            MICROS_BLK_RESULT_OK
        )
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 6);
        __builtin_trap();
    }
    if (!blk_call_stats(&dirty, &r, &w, &h_after, &m) || h_after <= h_before) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 7);
        __builtin_trap();
    }

    /* 4. Negative contracts: out-of-range LBA + wrong grant direction */
    if (
        !blk_call_rw(
            MICROS_BLK_MESSAGE_READ,
            0,
            MICROS_BLK_TEST_DISK_SECTORS,
            1,
            MICROS_GRANT_PERMISSION_WRITE,
            MICROS_BLK_RESULT_RANGE
        )
        || !blk_call_rw(
            MICROS_BLK_MESSAGE_READ,
            0,
            0,
            1,
            MICROS_GRANT_PERMISSION_READ,
            MICROS_BLK_RESULT_GRANT
        )
        || !blk_call_rw(
            MICROS_BLK_MESSAGE_WRITE,
            0,
            0,
            1,
            MICROS_GRANT_PERMISSION_WRITE,
            MICROS_BLK_RESULT_GRANT
        )
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_BOOT2, 8);
        __builtin_trap();
    }

    micros_blk_service_test_report(MICROS_BLK_TEST_REPORT_BOOT2_MAGIC, 0);
    __builtin_trap();
}

void micros_service_main(void)
{
    struct ds_test_reply ds_rep;
    struct micros_blk_device_info dummy_info;
    uint32_t info_flags = 0;
    uint64_t cap = 0, sec_sz = 0, blk_sz = 0, cache_blks = 0;

    if (
        blk_client_data != UINT64_C(0x424c4b434c490001)
        || micros_bootstrap_service_config.service_id
            != MICROS_BLK_TEST_CLIENT_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            != MICROS_BLK_TEST_SERVICE_COUNT
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_CONFIG, 1);
        __builtin_trap();
    }
    blk_ds_client.ds_endpoint = micros_bootstrap_service_config
        .services[MICROS_BLK_TEST_DS_SERVICE_ID - 1].endpoint;

    if (!ds_test_send_ready(MICROS_BLK_TEST_CLIENT_SERVICE_ID)) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_READY, 1);
        __builtin_trap();
    }
    if (!wait_bootstrap_sealed()) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_SEAL, 1);
        __builtin_trap();
    }

    /* Retired BLK_CONTROL (17) returns ARGUMENT, and non-BLK DEVICE_CONTROL is UNAUTHORIZED */
    ds_test_clear(&dummy_info, sizeof(dummy_info));
    if (
        micros_runtime_raw_syscall(
            MICROS_BLK_CONTROL_IDENTIFY,
            (uintptr_t)&dummy_info,
            0, 0, 0, 0, 0,
            MICROS_SYSCALL_ABI_BLK_CONTROL
        ) != MICROS_SYSCALL_ABI_ARGUMENT
        || micros_runtime_raw_syscall(
            MICROS_BLK_CONTROL_FLUSH,
            0, 0, 0, 0, 0, 0,
            MICROS_SYSCALL_ABI_BLK_CONTROL
        ) != MICROS_SYSCALL_ABI_ARGUMENT
        || micros_runtime_raw_syscall(
            MICROS_DEVICE_CONTROL_QUERY_SLOTS,
            (uintptr_t)&dummy_info,
            sizeof(struct micros_device_slot_snapshot),
            0, 0, 0, 0,
            MICROS_SYSCALL_ABI_DEVICE_CONTROL
        ) != MICROS_SYSCALL_ABI_UNAUTHORIZED
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_AUTH, 1);
        __builtin_trap();
    }

    /* Discover BLK via DS "service.blk" */
    if (
        !ds_test_retrieve(&blk_ds_client, "service.blk", 0, &ds_rep)
        || ds_rep.result != MICROS_DS_RESULT_OK
        || (micros_endpoint_t)ds_rep.scalar_value
            != micros_bootstrap_service_config
                .services[MICROS_BLK_TEST_BLK_SERVICE_ID - 1].endpoint
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_DISCOVERY, 1);
        __builtin_trap();
    }
    blk_endpoint = (micros_endpoint_t)ds_rep.scalar_value;

    /* Check BLK INFO matches real QEMU VirtIO-blk drive */
    if (
        !blk_call_info(&info_flags, &cap, &sec_sz, &blk_sz, &cache_blks)
        || (info_flags & MICROS_BLK_INFO_FLAG_READ_ONLY) != 0
        || (info_flags & MICROS_BLK_INFO_FLAG_FLUSH) == 0
        || cap != MICROS_BLK_TEST_DISK_SECTORS
        || sec_sz != MICROS_BLK_SECTOR_SIZE
        || blk_sz != MICROS_BLK_BLOCK_SIZE
        || cache_blks != MICROS_BLK_CACHE_BLOCK_CAPACITY
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_INFO, 1);
        __builtin_trap();
    }

    /* Read LBA 0 to determine Boot 1 (zeroed) vs Boot 2 (persisted superblock) */
    ds_test_clear(io_buf, MICROS_BLK_SECTOR_SIZE);
    if (
        !blk_call_rw(
            MICROS_BLK_MESSAGE_READ,
            0,
            0,
            1,
            MICROS_GRANT_PERMISSION_WRITE,
            MICROS_BLK_RESULT_OK
        )
    ) {
        micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_INFO, 2);
        __builtin_trap();
    }
    if (ds_test_read_u64(&io_buf[0]) == MICROS_BLK_TEST_SUPERBLOCK_MAGIC) {
        run_boot2();
    } else if (ds_test_read_u64(&io_buf[0]) == 0) {
        run_boot1();
    }
    micros_blk_service_test_report(MICROS_BLK_TEST_FAILURE_INFO, 3);
    __builtin_trap();
}
