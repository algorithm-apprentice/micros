#ifndef MICROS_KERNEL_NET_NET_CONTROL_CORE_H
#define MICROS_KERNEL_NET_NET_CONTROL_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "kernel/net/virtio_net_mmio.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/net.h"
#include "micros/syscall_abi.h"

struct micros_net_control_state {
    struct micros_virtio_net_device device;
};

void micros_net_control_reset(struct micros_net_control_state *state);

enum micros_syscall_abi_result micros_net_control_authorize(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process
);

enum micros_syscall_abi_result micros_net_control_identify(
    struct micros_net_control_state *state,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mmio_base,
    size_t slot_stride,
    size_t slot_count,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    struct micros_net_device_info *info_out
);

enum micros_syscall_abi_result micros_net_control_identify_slots(
    struct micros_net_control_state *state,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    struct micros_net_device_info *info_out
);

enum micros_syscall_abi_result micros_net_control_irq_source(
    const struct micros_net_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    uint32_t *irq_source_out
);

enum micros_syscall_abi_result micros_net_control_link_status(
    const struct micros_net_control_state *state,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    uint32_t *flags_out
);

#endif
