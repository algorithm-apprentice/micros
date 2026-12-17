#ifndef MICROS_KERNEL_PLATFORM_PLATFORM_CONTROL_CORE_H
#define MICROS_KERNEL_PLATFORM_PLATFORM_CONTROL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kernel/blk/virtio_blk_mmio.h"
#include "kernel/platform/virtio_9p_mmio.h"
#include "kernel/platform/virtio_rng_mmio.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/platform_control.h"
#include "micros/platform_info.h"
#include "micros/syscall_abi.h"

struct micros_platform_control_state {
    bool probed;
    bool blk_probed;
    bool blk_primary_present;
    size_t slot_count;
    struct micros_platform_virtio_slot_snapshot slots[MICROS_FDT_MAX_VIRTIO_SLOTS];
    struct micros_virtio_rng_device rng;
    uint32_t p9_count;
    struct micros_virtio_9p_device p9_devices[MICROS_PLATFORM_MAX_P9_DEVICES];
    uint32_t blk_count;
    struct micros_virtio_blk_device blk_devices[MICROS_PLATFORM_MAX_BLK_DEVICES];
};

void micros_platform_control_reset(struct micros_platform_control_state *state);

void micros_platform_control_probe_slots(
    struct micros_platform_control_state *state,
    struct micros_virtio_rng_dma *rng_dma,
    struct micros_virtio_9p_queue_dma p9_qdmas[MICROS_PLATFORM_MAX_P9_DEVICES],
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_platform_info *platform
);

void micros_platform_control_probe_blk_slots(
    struct micros_platform_control_state *state,
    struct micros_virtio_blk_dma blk_dmas[MICROS_PLATFORM_MAX_BLK_DEVICES],
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_platform_info *platform,
    uintptr_t excluded_mmio_base
);

bool micros_platform_control_state_slot_is_bound(
    const struct micros_platform_control_state *state,
    uintptr_t mmio_base
);

enum micros_syscall_abi_result micros_platform_control_authorize(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process
);

enum micros_syscall_abi_result micros_platform_control_fill_snapshot(
    const struct micros_platform_control_state *state,
    const struct micros_platform_info *platform,
    uint64_t boot_hart_id,
    uint32_t online_harts,
    struct micros_platform_snapshot *out
);

enum micros_syscall_abi_result micros_platform_control_read_entropy(
    struct micros_platform_control_state *state,
    const struct micros_virtio_mmio_ops *ops,
    uint8_t *out,
    size_t length
);

enum micros_syscall_abi_result micros_platform_control_get_p9_info(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    struct micros_p9_device_info *out
);

enum micros_syscall_abi_result micros_platform_control_validate_p9_transact(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    uint64_t tx_len,
    uint64_t rx_cap
);

enum micros_syscall_abi_result micros_platform_control_get_blk_info(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    struct micros_platform_blk_info *out
);

enum micros_syscall_abi_result micros_platform_control_validate_blk_transfer(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    uint64_t direction,
    uint64_t lba,
    uint64_t sector_count
);

enum micros_syscall_abi_result micros_platform_control_flush_blk(
    struct micros_platform_control_state *state,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t device_index
);

#endif
