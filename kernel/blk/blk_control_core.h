#ifndef MICROS_KERNEL_BLK_BLK_CONTROL_CORE_H
#define MICROS_KERNEL_BLK_BLK_CONTROL_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/blk/virtio_blk_mmio.h"
#include "micros/blk.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/syscall_abi.h"

struct micros_blk_control_state {
    struct micros_virtio_blk_device device;
};

void micros_blk_control_reset(struct micros_blk_control_state *state);

enum micros_syscall_abi_result micros_blk_control_authorize(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process
);

enum micros_syscall_abi_result micros_blk_control_identify(
    struct micros_blk_control_state *state,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mmio_base,
    size_t slot_stride,
    size_t slot_count,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    struct micros_blk_device_info *info_out
);

enum micros_syscall_abi_result micros_blk_control_identify_slots(
    struct micros_blk_control_state *state,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    struct micros_blk_device_info *info_out
);

enum micros_syscall_abi_result micros_blk_control_validate_transfer(
    const struct micros_blk_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    uint64_t direction,
    uint64_t lba,
    uint64_t sector_count
);

enum micros_syscall_abi_result micros_blk_control_flush(
    struct micros_blk_control_state *state,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process
);

enum micros_syscall_abi_result micros_blk_control_irq_source(
    const struct micros_blk_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    uint32_t *irq_source_out
);

#endif
