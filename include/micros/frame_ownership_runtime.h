#ifndef MICROS_FRAME_OWNERSHIP_RUNTIME_H
#define MICROS_FRAME_OWNERSHIP_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "micros/frame_ownership.h"

enum micros_frame_ownership_error
micros_frame_ownership_runtime_initialize(void);

const struct micros_frame_ownership *
micros_frame_ownership_runtime_ledger(void);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_allocate(
    struct micros_frame_owner owner,
    uint64_t *physical_address
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_release(
    struct micros_frame_owner expected_owner,
    uint64_t physical_address
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_prepare_handoff(
    uint64_t physical_address,
    struct micros_frame_owner expected_owner,
    enum micros_frame_handoff_target target
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_prepare_wired_process_user_set(
    const struct micros_frame_selection *selection
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_release_process_set(
    struct micros_process_handle process,
    const struct micros_frame_selection *selection
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_complete_handoff(
    const struct micros_kernel_objects *objects
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_validate(
    const struct micros_kernel_objects *objects
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_claim_preflight(
    uint64_t physical_address,
    struct micros_frame_vm_claim_plan *plan
);

void
micros_frame_ownership_runtime_vm_claim_commit_prevalidated(
    const struct micros_frame_vm_claim_plan *plan
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_release_transferable_preflight(
    const uint64_t *physical_addresses,
    size_t physical_address_count,
    struct micros_frame_vm_transferable_release_plan *plan
);

void
micros_frame_ownership_runtime_vm_release_transferable_commit_prevalidated(
    const struct micros_frame_vm_transferable_release_plan *plan
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_freeze_preflight(
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_freeze_plan *plan
);

void
micros_frame_ownership_runtime_vm_freeze_commit_prevalidated(
    const struct micros_frame_vm_freeze_plan *plan
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_fork_clone_preflight(
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_freeze_plan *plan
);

void
micros_frame_ownership_runtime_vm_fork_clone_commit_prevalidated(
    const struct micros_frame_vm_freeze_plan *plan
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_release_process_preflight(
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_process_release_plan *plan
);

void
micros_frame_ownership_runtime_vm_release_process_commit_prevalidated(
    const struct micros_frame_vm_process_release_plan *plan
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_rebind_process_preflight(
    struct micros_process_handle from_process,
    struct micros_process_handle to_process,
    uint32_t expected_to_frame_count,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_process_rebind_plan *plan
);

void
micros_frame_ownership_runtime_vm_rebind_process_commit_prevalidated(
    const struct micros_frame_vm_process_rebind_plan *plan
);

enum micros_kernel_object_error
micros_frame_ownership_runtime_release_process(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_validate_metadata(
    const struct micros_kernel_objects *objects
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_file_page_preflight(
    struct micros_process_handle process, uint64_t physical, bool install, uint64_t *index
);

void micros_frame_ownership_runtime_file_page_commit(
    struct micros_process_handle process, uint64_t index, bool install
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_dynamic_table_preflight(
    struct micros_process_handle process, uint64_t physical, bool install, uint64_t *index
);

void micros_frame_ownership_runtime_dynamic_table_commit(
    struct micros_process_handle process, uint64_t index, bool install
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_dynamic_page_preflight(
    struct micros_process_handle process,
    uint64_t physical,
    enum micros_frame_owner_kind from_kind,
    enum micros_frame_owner_kind to_kind,
    uint64_t *index
);

void micros_frame_ownership_runtime_dynamic_page_commit(
    struct micros_process_handle process,
    uint64_t index,
    enum micros_frame_owner_kind from_kind,
    enum micros_frame_owner_kind to_kind
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_share_preflight(
    struct micros_process_handle parent,
    uint64_t physical,
    bool mapped,
    uint64_t *index,
    bool *promoted_from_private
);

void micros_frame_ownership_runtime_shared_share_commit(
    uint64_t index,
    bool promoted_from_private,
    bool was_mapped
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_release_preflight(
    uint64_t physical,
    uint64_t *index
);

void micros_frame_ownership_runtime_shared_release_commit(
    uint64_t index
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_split_preflight(
    struct micros_process_handle target,
    uint64_t old_physical,
    uint64_t new_physical,
    uint64_t *old_index,
    uint64_t *new_index
);

void micros_frame_ownership_runtime_shared_split_commit(
    struct micros_process_handle target,
    uint64_t old_index,
    uint64_t new_index
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_rw_create_preflight(
    uint64_t physical,
    uint64_t *index
);

void micros_frame_ownership_runtime_shared_rw_create_commit(
    uint64_t index
);

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_rw_attach_preflight(
    uint64_t physical,
    uint64_t *index
);

void micros_frame_ownership_runtime_shared_rw_attach_commit(
    uint64_t index
);

enum micros_frame_ownership_error
micros_frame_ownership_runtime_rotate_process_generation(
    struct micros_process_handle old_process,
    uint32_t new_generation
);

#endif
