#ifndef PLATFORM_CONTROL_H
#define PLATFORM_CONTROL_H

#include <stddef.h>
#include <stdint.h>

#include "micros/fdt.h"

enum {
    PLATFORM_CONTROL_VERSION = 1,
    PLATFORM_SNAPSHOT_VERSION = 1,
    PLATFORM_BLK_INFO_VERSION = 1,
    PLATFORM_MAX_P9_DEVICES = 4,
    PLATFORM_MAX_BLK_DEVICES = 4,
    P9_MOUNT_TAG_MAX = 31,
    P9_MOUNT_TAG_BUF = 32,
    P9_MIN_MESSAGE_SIZE = 7,
    P9_MAX_MESSAGE_SIZE = 8208,
    PLATFORM_ENTROPY_MAX_BYTES = 64,
};

enum platform_control_command {
    PLATFORM_CONTROL_QUERY_INFO = 1,
    PLATFORM_CONTROL_READ_ENTROPY = 2,
    PLATFORM_CONTROL_P9_INFO = 3,
    PLATFORM_CONTROL_P9_TRANSACT = 4,
    PLATFORM_CONTROL_BLK_INFO = 5,
    PLATFORM_CONTROL_BLK_TRANSFER = 6,
    PLATFORM_CONTROL_BLK_FLUSH = 7,
};

#define PLATFORM_BLK_FLAG_READ_ONLY UINT32_C(0x00000001)
#define PLATFORM_BLK_FLAG_FLUSH UINT32_C(0x00000002)
#define PLATFORM_BLK_FLAG_PRIMARY_PRESENT UINT32_C(0x00000004)

struct platform_blk_info {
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
    sizeof(struct platform_blk_info) == 48U,
    "platform_blk_info ABI must remain 48 bytes"
);

#define PLATFORM_SNAPSHOT_FLAG_FROM_FDT UINT32_C(0x00000001)
#define PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT UINT32_C(0x00000002)
#define PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT UINT32_C(0x00000004)
#define PLATFORM_SNAPSHOT_FLAG_RNG_DYNAMIC UINT32_C(0x00000008)
#define PLATFORM_SNAPSHOT_FLAG_PCIE_PRESENT UINT32_C(0x00000010)
#define PLATFORM_SNAPSHOT_FLAG_SV48_ACTIVE UINT32_C(0x00000020)
#define PLATFORM_SNAPSHOT_FLAG_ZICBOM_PRESENT UINT32_C(0x00000040)
#define PLATFORM_SNAPSHOT_FLAG_AIA_ACTIVE UINT32_C(0x00000080)

#define PLATFORM_VIRTIO_SLOT_FLAG_MAGIC_OK UINT32_C(0x00000001)
#define PLATFORM_VIRTIO_SLOT_FLAG_BOUND UINT32_C(0x00000002)

struct p9_device_info {
    uint32_t version;
    uint32_t device_index;
    uint32_t slot_index;
    uint32_t irq_source;
    uint64_t mmio_base;
    uint32_t max_message_size;
    uint32_t tag_len;
    char tag[P9_MOUNT_TAG_BUF];
};

_Static_assert(
    sizeof(struct p9_device_info) == 64U,
    "p9_device_info ABI must remain 64 bytes"
);

struct platform_virtio_slot_snapshot {
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    uint32_t version;
    uint32_t device_id;
    uint32_t vendor_id;
    uint32_t flags;
    uint32_t tag_len;
    char tag[P9_MOUNT_TAG_BUF];
};

_Static_assert(
    sizeof(struct platform_virtio_slot_snapshot) == 72U,
    "platform_virtio_slot_snapshot ABI must remain 72 bytes"
);

struct platform_snapshot {
    uint32_t version;
    uint32_t size;
    uint32_t flags;
    uint32_t online_harts;
    uint64_t boot_hart_id;
    uint64_t timebase_hz;
    char model[FDT_MAX_MODEL_LEN];
    char compatible[FDT_MAX_MODEL_LEN];

    uint32_t sv39_cpu_count;
    uint32_t uart_kind;
    uint64_t sv39_hart_ids[FDT_MAX_CPUS];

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
    uint64_t pcie_ecam_base;
    uint64_t pcie_ecam_size;
    uint64_t pcie_mmio32_base;
    uint64_t pcie_mmio32_size;
    struct platform_virtio_slot_snapshot
        virtio_slots[FDT_MAX_VIRTIO_SLOTS];
    uint32_t mmu_mode;
    uint32_t cbom_block_size;
    uint64_t aia_imsic_base;
    uint64_t aia_imsic_size;
    uint32_t aia_imsic_num_ids;
    uint32_t aia_msi_active;
    uint64_t aia_msi_delivered;
};

_Static_assert(
    sizeof(struct platform_snapshot) == 1664U,
    "platform_snapshot ABI must remain 1664 bytes"
);

#endif
