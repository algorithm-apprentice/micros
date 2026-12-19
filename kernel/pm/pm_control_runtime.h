#ifndef MICROS_KERNEL_PM_CONTROL_RUNTIME_H
#define MICROS_KERNEL_PM_CONTROL_RUNTIME_H

#include "kernel/boot/bootstrap_control_internal.h"
#include "kernel/pm/pm_control_core.h"

enum pm_control_error pm_control_runtime_prepare(
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_manifest_entry *entry
);

enum pm_control_error pm_control_runtime_reset(void);

const struct pm_control_state *pm_control_runtime_state(
    void
);

struct pm_control_state *
pm_control_runtime_authoritative_state(void);

enum pm_control_error pm_control_runtime_validate(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);
enum pm_control_error pm_control_runtime_validate_vm_command(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

enum micros_syscall_abi_result pm_control_runtime_clock_read(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t endpoint,
    uint64_t now_counter,
    struct pm_clock_info *info_out
);

enum micros_syscall_abi_result pm_control_runtime_timer_arm(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    uint64_t deadline_ns,
    uint64_t now_counter
);

void pm_control_runtime_check_timer(uint64_t now_counter);

#endif
