#ifndef MICROS_KERNEL_VM_HANDOFF_RUNTIME_H
#define MICROS_KERNEL_VM_HANDOFF_RUNTIME_H

#include <stdbool.h>

#include "kernel/boot/bootstrap_control_internal.h"
#include "kernel/boot/bootstrap_image.h"
#include "kernel/vm/vm_handoff_core.h"
#include "kernel/vm/vm_snapshot.h"
#include "micros/user_address_space_core.h"

enum vm_scratch_authority_status {
    VM_SCRATCH_AUTHORITY_INVALID = 0,
    VM_SCRATCH_AUTHORITY_NONE,
    VM_SCRATCH_AUTHORITY_ACTIVE,
};

enum vm_handoff_error vm_handoff_runtime_prepare(
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_manifest_entry *entry,
    const struct micros_bootstrap_image *image,
    const struct vm_snapshot_result *snapshot
);

enum vm_handoff_error vm_handoff_runtime_reset(void);

const struct vm_handoff_state *
vm_handoff_runtime_state(void);

struct vm_handoff_state *
vm_handoff_runtime_authoritative_state(void);

enum vm_handoff_error vm_handoff_runtime_validate(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);
enum vm_handoff_error vm_handoff_runtime_validate_command(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

bool vm_handoff_runtime_role_ready(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t service_id,
    struct micros_process_handle process,
    micros_endpoint_t endpoint
);

enum vm_scratch_authority_status
vm_handoff_runtime_scratch_authority(
    struct micros_user_address_space_vm_scratch_authority
        *authority
);

enum vm_scratch_authority_status
vm_handoff_runtime_inspect_scratch_binding(
    struct micros_user_address_space_vm_scratch_authority *binding);

#endif
