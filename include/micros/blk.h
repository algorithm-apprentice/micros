#ifndef MICROS_BLK_H
#define MICROS_BLK_H

#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_BLK_PROTOCOL_VERSION = 1,
    MICROS_BLK_DEVICE_INFO_VERSION = 1,
    MICROS_BLK_SECTOR_SIZE = 512,
    MICROS_BLK_BLOCK_SIZE = 4096,
    MICROS_BLK_SECTORS_PER_BLOCK = 8,
    MICROS_BLK_MAX_TRANSFER_SECTORS = 8,
    MICROS_BLK_MAX_TRANSFER_BYTES = 4096,
    MICROS_BLK_CACHE_BLOCK_CAPACITY = 64,
    MICROS_BLK_CACHE_HASH_CAPACITY = 128,
    MICROS_BLK_RESIDENT_PAGE_LIMIT = 96,
};

/* Kernel BLK_CONTROL syscall (operation 17) commands */
enum micros_blk_control_command {
    MICROS_BLK_CONTROL_IDENTIFY = 1,
    MICROS_BLK_CONTROL_TRANSFER = 2,
    MICROS_BLK_CONTROL_FLUSH = 3,
    MICROS_BLK_CONTROL_IRQ_INFO = 4,
    MICROS_BLK_CONTROL_SUBMIT_READ = 5,
    MICROS_BLK_CONTROL_COMPLETE_READ = 6,
};

enum micros_blk_transfer_direction {
    MICROS_BLK_TRANSFER_READ = 1,
    MICROS_BLK_TRANSFER_WRITE = 2,
};

#define MICROS_BLK_INFO_FLAG_READ_ONLY UINT32_C(0x00000001)
#define MICROS_BLK_INFO_FLAG_FLUSH UINT32_C(0x00000002)

struct micros_blk_device_info {
    uint32_t version;
    uint32_t flags;
    uint64_t capacity_sectors;
    uint32_t sector_size;
    uint32_t max_transfer_sectors;
    uint64_t reserved;
};

_Static_assert(
    sizeof(struct micros_blk_device_info) == 32,
    "micros_blk_device_info must be exactly 32 bytes"
);

/* User-space BLK IPC protocol (0x00090001..0x00090006) */
#define MICROS_BLK_MESSAGE_INFO UINT32_C(0x00090001)
#define MICROS_BLK_MESSAGE_READ UINT32_C(0x00090002)
#define MICROS_BLK_MESSAGE_WRITE UINT32_C(0x00090003)
#define MICROS_BLK_MESSAGE_FLUSH UINT32_C(0x00090004)
#define MICROS_BLK_MESSAGE_STATS UINT32_C(0x00090005)
#define MICROS_BLK_MESSAGE_RESULT UINT32_C(0x00090006)

#define MICROS_BLK_WRITE_FLAG_FUA UINT32_C(0x00000001)

enum micros_blk_result {
    MICROS_BLK_RESULT_OK = 0,
    MICROS_BLK_RESULT_BAD_TYPE = -1,
    MICROS_BLK_RESULT_BAD_VERSION = -2,
    MICROS_BLK_RESULT_MALFORMED = -3,
    MICROS_BLK_RESULT_RANGE = -4,
    MICROS_BLK_RESULT_GRANT = -5,
    MICROS_BLK_RESULT_READ_ONLY = -6,
    MICROS_BLK_RESULT_IO = -7,
    MICROS_BLK_RESULT_NOT_READY = -8,
};

#endif
