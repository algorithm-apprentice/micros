#ifndef MICROS_DEVICE_CONTROL_H
#define MICROS_DEVICE_CONTROL_H

#include <stdint.h>

#define MICROS_DEVICE_CONTROL_VERSION UINT32_C(1)

/*
 * Reserved 1 MiB user MMIO aperture inside every process's existing wired
 * static stack L0 page table ([0x7fe00000, 0x80000000), VPN2=1 VPN1=511).
 * Keeps [0x7ff00000, 0x7fffe000) as a guard below TTY UART0 / stack.
 * Requires zero post-handoff kernel page-table frame allocations (ADR-0265).
 */
#define MICROS_DEVICE_MMIO_VA_BASE UINT64_C(0x000000007fe00000)
#define MICROS_DEVICE_MMIO_VA_END  UINT64_C(0x000000007ff00000)
#define MICROS_DEVICE_MMIO_PAGE_COUNT UINT32_C(256)

#define MICROS_DEVICE_QUIESCE_NONE UINT32_C(0xffffffff)
#define MICROS_DEVICE_SLOT_FLAG_CLAIMED UINT32_C(0x1)

enum {
    MICROS_DEVICE_MAX_SLOTS = 8,
    MICROS_DEVICE_POLICY_MAX_WINDOWS = 4,
    MICROS_DEVICE_POLICY_CAPACITY = 16,
    MICROS_DEVICE_MMIO_BINDING_CAPACITY = 16,
    MICROS_DEVICE_DMA_PIN_CAPACITY = 128,
    MICROS_DEVICE_MAX_DMA_PAGES_PER_ENDPOINT = 32,
    MICROS_DEVICE_DMA_PIN_BATCH_MAX = 16,
};

enum micros_device_bus_kind {
    MICROS_DEVICE_BUS_NONE = 0,
    MICROS_DEVICE_BUS_VIRTIO_MMIO = 1,
    MICROS_DEVICE_BUS_PCIE_ECAM = 2,
    MICROS_DEVICE_BUS_SPI = 3,
    MICROS_DEVICE_BUS_GEM = 4,
};

enum micros_device_control_command {
    MICROS_DEVICE_CONTROL_QUERY_SLOTS = 1,
    MICROS_DEVICE_CONTROL_SET_POLICY = 2,
    MICROS_DEVICE_CONTROL_QUERY_POLICY = 3,
    MICROS_DEVICE_CONTROL_MMIO_MAP = 4,
    MICROS_DEVICE_CONTROL_MMIO_UNMAP = 5,
    MICROS_DEVICE_CONTROL_DMA_PIN = 6,
    MICROS_DEVICE_CONTROL_DMA_UNPIN = 7,
    MICROS_DEVICE_CONTROL_CLOCK_MS = 8,
};

struct micros_device_slot_entry {
    uint64_t physical_base;
    uint64_t length;
    uint32_t irq_source;
    uint32_t bus_kind;
    uint32_t flags;
    uint32_t reserved;
};

struct micros_device_slot_snapshot {
    uint32_t version;
    uint32_t slot_count;
    uint64_t timebase_hz;
    struct micros_device_slot_entry slots[MICROS_DEVICE_MAX_SLOTS];
};

struct micros_device_mmio_window {
    uint64_t physical_base;
    uint64_t length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
    uint32_t irq_source;
    uint32_t reserved;
};

struct micros_device_policy_spec {
    uint32_t version;
    uint32_t window_count;
    uint32_t max_dma_pages;
    uint32_t reserved;
    struct micros_device_mmio_window windows[MICROS_DEVICE_POLICY_MAX_WINDOWS];
};

struct micros_device_mmio_map_request {
    uint32_t version;
    uint32_t reserved;
    uint64_t physical_base;
    uint64_t length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
};

_Static_assert(sizeof(struct micros_device_slot_entry) == 32, "device slot entry ABI");
_Static_assert(sizeof(struct micros_device_slot_snapshot) == 272, "device slot snapshot ABI");
_Static_assert(sizeof(struct micros_device_mmio_window) == 32, "device MMIO window ABI");
_Static_assert(sizeof(struct micros_device_policy_spec) == 144, "device policy spec ABI");
_Static_assert(sizeof(struct micros_device_mmio_map_request) == 32, "device MMIO map request ABI");

#endif
