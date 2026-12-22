#ifndef DEVICE_CONTROL_H
#define DEVICE_CONTROL_H

#include <stdint.h>

#define DEVICE_CONTROL_VERSION UINT32_C(1)

/*
 * Reserved 1 MiB user MMIO aperture inside every process's existing wired
 * static stack L0 page table ([0x7fe00000, 0x80000000), VPN2=1 VPN1=511).
 * Keeps [0x7ff00000, 0x7fffe000) as a guard below TTY UART0 / stack.
 * Requires zero post-handoff kernel page-table frame allocations (ADR-0265).
 */
#define DEVICE_MMIO_VA_BASE UINT64_C(0x000000007fe00000)
#define DEVICE_MMIO_VA_END  UINT64_C(0x000000007ff00000)
#define DEVICE_MMIO_PAGE_COUNT UINT32_C(256)

#define DEVICE_QUIESCE_NONE UINT32_C(0xffffffff)
#define DEVICE_SLOT_FLAG_CLAIMED UINT32_C(0x1)

enum {
    DEVICE_MAX_SLOTS = 16,
    DEVICE_POLICY_MAX_WINDOWS = 4,
    DEVICE_POLICY_CAPACITY = 16,
    DEVICE_MMIO_BINDING_CAPACITY = 16,
    DEVICE_DMA_PIN_CAPACITY = 128,
    DEVICE_MAX_DMA_PAGES_PER_ENDPOINT = 32,
    DEVICE_DMA_PIN_BATCH_MAX = 16,
    DEVICE_DMA_SYNC_MAX_BYTES = 65536,
    DEVICE_DMA_SYNC_MAX_SPANS = 17,
};

enum device_dma_sync_direction {
    DEVICE_DMA_SYNC_TO_DEVICE = 1,
    DEVICE_DMA_SYNC_FROM_DEVICE = 2,
    DEVICE_DMA_SYNC_BIDIRECTIONAL = 3,
};

enum device_bus_kind {
    DEVICE_BUS_NONE = 0,
    DEVICE_BUS_VIRTIO_MMIO = 1,
    DEVICE_BUS_PCIE_ECAM = 2,
    DEVICE_BUS_SPI = 3,
    DEVICE_BUS_GEM = 4,
    DEVICE_BUS_PCIE_MMIO = 5,
    DEVICE_BUS_RTC = 6,
};

enum device_control_command {
    DEVICE_CONTROL_QUERY_SLOTS = 1,
    DEVICE_CONTROL_SET_POLICY = 2,
    DEVICE_CONTROL_QUERY_POLICY = 3,
    DEVICE_CONTROL_MMIO_MAP = 4,
    DEVICE_CONTROL_MMIO_UNMAP = 5,
    DEVICE_CONTROL_DMA_PIN = 6,
    DEVICE_CONTROL_DMA_UNPIN = 7,
    DEVICE_CONTROL_CLOCK_MS = 8,
    DEVICE_CONTROL_DMA_SYNC = 9,
};

struct device_slot_entry {
    uint64_t physical_base;
    uint64_t length;
    uint32_t irq_source;
    uint32_t bus_kind;
    uint32_t flags;
    uint32_t aux;
};

struct device_slot_snapshot {
    uint32_t version;
    uint32_t slot_count;
    uint64_t timebase_hz;
    uint8_t gem_mac[6];
    uint8_t gem_mac_valid;
    uint8_t cbom_block_shift; /* 0 = coherent/no Zicbom, else block_size = (1u << shift) */
    struct device_slot_entry slots[DEVICE_MAX_SLOTS];
};

static inline uint32_t device_slot_cbom_block_size(const struct device_slot_snapshot *snap)
{
    if (snap == NULL || snap->cbom_block_shift < 4U || snap->cbom_block_shift > 12U) {
        return 0U;
    }
    return UINT32_C(1) << snap->cbom_block_shift;
}

struct device_mmio_window {
    uint64_t physical_base;
    uint64_t length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
    uint32_t irq_source;
    uint32_t reserved;
};

struct device_policy_spec {
    uint32_t version;
    uint32_t window_count;
    uint32_t max_dma_pages;
    uint32_t reserved;
    struct device_mmio_window windows[DEVICE_POLICY_MAX_WINDOWS];
};

struct device_mmio_map_request {
    uint32_t version;
    uint32_t reserved;
    uint64_t physical_base;
    uint64_t length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
};

_Static_assert(sizeof(struct device_slot_entry) == 32, "device slot entry ABI");
_Static_assert(sizeof(struct device_slot_snapshot) == 536, "device slot snapshot ABI");
_Static_assert(sizeof(struct device_mmio_window) == 32, "device MMIO window ABI");
_Static_assert(sizeof(struct device_policy_spec) == 144, "device policy spec ABI");
_Static_assert(sizeof(struct device_mmio_map_request) == 32, "device MMIO map request ABI");

#endif
