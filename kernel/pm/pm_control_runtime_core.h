#ifndef MICROS_KERNEL_PM_CONTROL_RUNTIME_CORE_H
#define MICROS_KERNEL_PM_CONTROL_RUNTIME_CORE_H

#include "kernel/pm/pm_control_core.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/frame_ownership.h"

struct micros_grant_registry;

/* Slot predicates consume owner metadata already admitted in the protected command. */
bool micros_pm_control_runtime_endpoint_slot_is_empty(
    const struct micros_endpoint_registry *registry,
    const struct micros_grant_registry *grants,
    uint16_t slot
);

bool micros_pm_control_runtime_slot_is_empty(
    const struct micros_vm_handoff_state *vm,
    const struct micros_frame_ownership *ownership,
    const struct micros_endpoint_registry *registry,
    const struct micros_grant_registry *grants,
    uint16_t slot
);

enum micros_pm_control_error micros_pm_control_runtime_validate_active_mapping(
    const struct micros_kernel_objects *objects,
    const struct micros_frame_ownership *ownership,
    const struct micros_vm_handoff_state *vm,
    struct micros_process_handle process
);

enum micros_pm_control_error
micros_pm_control_runtime_validate_reservation(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_frame_ownership *ownership,
    const struct micros_vm_handoff_state *vm
);
enum micros_pm_control_error micros_pm_control_runtime_validate_vm_reservation(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_frame_ownership *ownership,
    const struct micros_vm_handoff_state *vm
);

enum micros_pm_control_error
micros_pm_control_runtime_abort_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_vm_handoff_state *vm
);

enum micros_pm_control_error
micros_pm_control_runtime_reserve_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_vm_handoff_state *vm
);

#endif
