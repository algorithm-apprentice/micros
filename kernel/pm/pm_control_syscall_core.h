#ifndef MICROS_KERNEL_PM_CONTROL_SYSCALL_CORE_H
#define MICROS_KERNEL_PM_CONTROL_SYSCALL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kernel/boot/bootstrap_control_internal.h"
#include "kernel/pm/pm_control_core.h"
#include "kernel/trap/syscall.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/frame_ownership.h"
#include "micros/pm.h"

enum {
    PM_CONTROL_OUTPUT_CHUNK_CAPACITY = 2,
};

enum pm_control_output_error {
    PM_CONTROL_OUTPUT_OK = 0,
    PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT,
    PM_CONTROL_OUTPUT_ERROR_INVARIANT,
};

enum pm_control_authority_result {
    PM_CONTROL_AUTHORITY_AUTHORIZED = 0,
    PM_CONTROL_AUTHORITY_UNAUTHORIZED,
    PM_CONTROL_AUTHORITY_INVARIANT,
};

struct pm_control_output_chunk {
    uintptr_t physical_address;
    size_t size;
};

struct pm_control_output_plan {
    size_t chunk_count;
    struct pm_control_output_chunk
        chunks[PM_CONTROL_OUTPUT_CHUNK_CAPACITY];
};

typedef enum pm_control_output_error
(*pm_control_output_translate)(
    void *context,
    uint64_t user_address,
    size_t requested_size,
    uintptr_t *physical_address,
    size_t *contiguous_size
);

bool pm_control_syscall_phase_is_ready(
    enum micros_bootstrap_phase bootstrap_phase,
    enum micros_vm_handoff_phase vm_handoff_phase,
    enum micros_frame_ownership_phase ownership_phase
);

enum pm_control_authority_result
pm_control_syscall_caller_classify(
    const struct pm_control_state *state,
    const struct micros_syscall_context *context,
    const struct micros_process *caller_process,
    const struct micros_thread *caller_thread
);

enum pm_control_authority_result
pm_control_syscall_authority_classify(
    const struct pm_control_state *state,
    size_t bootstrap_entry_count,
    uint32_t planned_pm_service_id,
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_manifest_entry *entry,
    const struct micros_syscall_context *context,
    const struct micros_process *caller_process,
    const struct micros_thread *caller_thread,
    const struct micros_endpoint_record *endpoint,
    const struct micros_privilege_profile *profile
);

enum pm_control_authority_result
pm_control_syscall_authority_resolve(
    const struct pm_control_state *state,
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct micros_syscall_context *context
);

enum pm_control_output_error
pm_control_output_prepare(
    uint64_t user_address,
    pm_control_output_translate translate,
    void *translate_context,
    struct pm_control_output_plan *plan
);

void pm_control_output_commit_prevalidated(
    const struct pm_control_output_plan *plan,
    const void *result
);

#endif
