#include "kernel/net/net_control_core.h"

#include "micros/bootstrap.h"

void micros_net_control_reset(struct micros_net_control_state *state)
{
    if (state != NULL) {
        micros_virtio_net_reset(&state->device);
    }
}

enum micros_syscall_abi_result micros_net_control_authorize(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process
)
{
    const struct micros_process *process = NULL;
    const struct micros_privilege_profile *profile = NULL;

    if (registry == NULL || objects == NULL) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        micros_process_resolve(objects, caller_process, &process)
            != MICROS_KERNEL_OBJECT_OK
        || process == NULL
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        process->privilege_profile != MICROS_PRIVILEGE_PROFILE_NET
        || micros_privilege_profile_resolve(
               registry, process->privilege_profile, &profile
           ) != MICROS_ENDPOINT_OK
        || profile == NULL
        || (profile->kernel_operations & MICROS_KERNEL_OPERATION_NET_CONTROL) == 0U
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    return MICROS_SYSCALL_ABI_OK;
}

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
)
{
    enum micros_syscall_abi_result auth;

    if (state == NULL || info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    auth = micros_net_control_authorize(registry, objects, caller_process);
    if (auth != MICROS_SYSCALL_ABI_OK) {
        return auth;
    }
    if (
        !micros_virtio_net_probe_and_init(
            &state->device, dma, ops, mmio_base, slot_stride, slot_count
        )
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    *info_out = state->device.info;
    return MICROS_SYSCALL_ABI_OK;
}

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
)
{
    enum micros_syscall_abi_result auth;

    if (state == NULL || info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    auth = micros_net_control_authorize(registry, objects, caller_process);
    if (auth != MICROS_SYSCALL_ABI_OK) {
        return auth;
    }
    if (
        !micros_virtio_net_probe_and_init_slots(
            &state->device, dma, ops, slots, slot_count
        )
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    *info_out = state->device.info;
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_net_control_irq_source(
    const struct micros_net_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    uint32_t *irq_source_out
)
{
    enum micros_syscall_abi_result auth;

    if (state == NULL || irq_source_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    auth = micros_net_control_authorize(registry, objects, caller_process);
    if (auth != MICROS_SYSCALL_ABI_OK) {
        return auth;
    }
    if (!state->device.initialized) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    *irq_source_out = state->device.info.irq_source;
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_net_control_link_status(
    const struct micros_net_control_state *state,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    uint32_t *flags_out
)
{
    enum micros_syscall_abi_result auth;

    if (state == NULL || flags_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    auth = micros_net_control_authorize(registry, objects, caller_process);
    if (auth != MICROS_SYSCALL_ABI_OK) {
        return auth;
    }
    if (!state->device.initialized) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    *flags_out = micros_virtio_net_read_link_flags(&state->device, ops);
    return MICROS_SYSCALL_ABI_OK;
}
