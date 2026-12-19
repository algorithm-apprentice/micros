#ifndef KERNEL_PM_CONTROL_RUNTIME_CORE_H
#define KERNEL_PM_CONTROL_RUNTIME_CORE_H

#include "kernel/pm/pm_control_core.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/frame_ownership.h"

struct grant_registry;

/* Slot predicates consume owner metadata already admitted in the protected command. */
bool pm_control_runtime_endpoint_slot_is_empty(
    const struct endpoint_registry *registry,
    const struct grant_registry *grants,
    uint16_t slot
);

bool pm_control_runtime_slot_is_empty(
    const struct vm_handoff_state *vm,
    const struct frame_ownership *ownership,
    const struct endpoint_registry *registry,
    const struct grant_registry *grants,
    uint16_t slot
);

enum pm_control_error pm_control_runtime_validate_active_mapping(
    const struct kernel_objects *objects,
    const struct frame_ownership *ownership,
    const struct vm_handoff_state *vm,
    struct process_handle process
);

enum pm_control_error
pm_control_runtime_validate_reservation(
    const struct pm_control_state *state,
    const struct kernel_objects *objects,
    const struct frame_ownership *ownership,
    const struct vm_handoff_state *vm
);
enum pm_control_error pm_control_runtime_validate_vm_reservation(
    const struct pm_control_state *state,
    const struct kernel_objects *objects,
    const struct frame_ownership *ownership,
    const struct vm_handoff_state *vm
);

enum pm_control_error
pm_control_runtime_abort_preflight(
    const struct pm_control_state *state,
    const struct vm_handoff_state *vm
);

enum pm_control_error
pm_control_runtime_reserve_preflight(
    const struct pm_control_state *state,
    const struct vm_handoff_state *vm
);

#endif
