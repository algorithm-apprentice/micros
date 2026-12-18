#ifndef MICROS_PLATFORM_CONTROL_H
#define MICROS_PLATFORM_CONTROL_H

#include <stddef.h>
#include <stdint.h>

#include "micros/fdt.h"

enum {
    MICROS_PLATFORM_CONTROL_VERSION = 1,
    MICROS_PLATFORM_SNAPSHOT_VERSION = 1,
    MICROS_PLATFORM_BLK_INFO_VERSION = 1,
    MICROS_PLATFORM_MAX_P9_DEVICES = 4,
    MICROS_PLATFORM_MAX_BLK_DEVICES = 4,
    MICROS_P9_MOUNT_TAG_MAX = 31,
    MICROS_P9_MOUNT_TAG_BUF = 32,
    MICROS_P9_MIN_MESSAGE_SIZE = 7,
    MICROS_P9_MAX_MESSAGE_SIZE = 8208,
    MICROS_PLATFORM_ENTROPY_MAX_BYTES = 64,
};

enum micros_platform_control_command {
    MICROS_PLATFORM_CONTROL_QUERY_INFO = 1,
    MICROS_PLATFORM_CONTROL_READ_ENTROPY = 2,
    MICROS_PLATFORM_CONTROL_P9_INFO = 3,
    MICROS_PLATFORM_CONTROL_P9_TRANSACT = 4,
    MICROS_PLATFORM_CONTROL_BLK_INFO = 5,
    MICROS_PLATFORM_CONTROL_BLK_TRANSFER = 6,
    MICROS_PLATFORM_CONTROL_BLK_FLUSH = 7,
};

#define MICROS_PLATFORM_BLK_FLAG_READ_ONLY UINT32_C(0x00000001)
#define MICROS_PLATFORM_BLK_FLAG_FLUSH UINT32_C(0x00000002)
#define MICROS_PLATFORM_BLK_FLAG_PRIMARY_PRESENT UINT32_C(0x00000004)

struct micros_platform_blk_info {
    uint32_t version;
    uint32_t device_index;
    uint32_t slot_index;
    uint32_t irq_source;
    uint32_t flags;
    uint32_t sector_size;
    uint32_t max_transfer_sectors;
    uint32_t reserved0;
    uint64_t mmio_base;
    uint64_t capacity_sectors;
};

_Static_assert(
    sizeof(struct micros_platform_blk_info) == 48U,
    "micros_platform_blk_info ABI must remain 48 bytes"
);

#define MICROS_PLATFORM_SNAPSHOT_FLAG_FROM_FDT UINT32_C(0x00000001)
#define MICROS_PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT UINT32_C(0x00000002)
#define MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT UINT32_C(0x00000004)
#define MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_DYNAMIC UINT32_C(0x00000008)

#define MICROS_PLATFORM_VIRTIO_SLOT_FLAG_MAGIC_OK UINT32_C(0x00000001)
#define MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND UINT32_C(0x00000002)

struct micros_p9_device_info {
    uint32_t version;
    uint32_t device_index;
    uint32_t slot_index;
    uint32_t irq_source;
    uint64_t mmio_base;
    uint32_t max_message_size;
    uint32_t tag_len;
    char tag[MICROS_P9_MOUNT_TAG_BUF];
};

_Static_assert(
    sizeof(struct micros_p9_device_info) == 64U,
    "micros_p9_device_info ABI must remain 64 bytes"
);

struct micros_platform_virtio_slot_snapshot {
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    uint32_t version;
    uint32_t device_id;
    uint32_t vendor_id;
    uint32_t flags;
    uint32_t tag_len;
    char tag[MICROS_P9_MOUNT_TAG_BUF];
};

_Static_assert(
    sizeof(struct micros_platform_virtio_slot_snapshot) == 72U,
    "micros_platform_virtio_slot_snapshot ABI must remain 72 bytes"
);

struct micros_platform_snapshot {
    uint32_t version;
    uint32_t size;
    uint32_t flags;
    uint32_t online_harts;
    uint64_t boot_hart_id;
    uint64_t timebase_hz;
    char model[MICROS_FDT_MAX_MODEL_LEN];
    char compatible[MICROS_FDT_MAX_MODEL_LEN];

    uint32_t sv39_cpu_count;
    uint32_t uart_kind;
    uint64_t sv39_hart_ids[MICROS_FDT_MAX_CPUS];

    uint64_t uart_page_base;
    uint32_t uart_page_offset;
    uint32_t uart_mapped_length;
    uint32_t uart_irq_source;
    uint32_t uart_reg_shift;
    uint32_t uart_reg_io_width;
    uint32_t uart_clock_hz;

    uint64_t plic_base;
    uint64_t plic_size;
    uint64_t plic_target_hart;
    uint32_t plic_context;
    uint32_t plic_source_count;

    uint64_t rtc_base;
    uint64_t rtc_size;
    uint32_t rtc_irq_source;
    uint32_t rng_slot_index;

    uint64_t rng_mmio_base;
    uint64_t rng_bytes_generated;
    uint32_t rng_irq_source;
    uint32_t p9_device_count;

    uint32_t virtio_slot_count;
    uint32_t blk_device_count;
    uint64_t fdt_ram_bytes;
    uint64_t managed_ram_bytes;
    uint64_t clamped_ram_bytes;
    struct micros_platform_virtio_slot_snapshot
        virtio_slots[MICROS_FDT_MAX_VIRTIO_SLOTS];
};

_Static_assert(
    sizeof(struct micros_platform_snapshot) == 1592U,
    "micros_platform_snapshot ABI must remain 1592 bytes"
);

#endif
