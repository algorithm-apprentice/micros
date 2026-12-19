#ifndef FRAME_OWNERSHIP_H
#define FRAME_OWNERSHIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/frame_allocator.h"
#include "micros/kernel_objects.h"
#include "micros/spawn.h"
#include "micros/vm.h"

enum {
    FRAME_OWNER_KIND_COUNT = 11,
    FRAME_HANDOFF_TARGET_COUNT = 3,
};

enum frame_owner_kind {
    FRAME_OWNER_FREE = 0,
    FRAME_OWNER_KERNEL_RETAINED,
    FRAME_OWNER_KERNEL_PAGE_TABLE,
    FRAME_OWNER_KERNEL_TEMPORARY,
    FRAME_OWNER_PROCESS_PAGE_TABLE,
    FRAME_OWNER_PROCESS_USER,
    FRAME_OWNER_VM_WIRED,
    FRAME_OWNER_VM_TRANSFERABLE,
    FRAME_OWNER_VM_HIDDEN,
    FRAME_OWNER_VM_SHARED,
    FRAME_OWNER_VM_SHARED_RW,
};

enum frame_ownership_phase {
    FRAME_OWNERSHIP_PHASE_BOOTSTRAP = 1,
    FRAME_OWNERSHIP_PHASE_HANDED_OFF,
};

enum frame_handoff_target {
    FRAME_HANDOFF_NONE = 0,
    FRAME_HANDOFF_VM_WIRED,
    FRAME_HANDOFF_VM_TRANSFERABLE,
};

struct frame_owner {
    uint32_t generation;
    uint16_t slot;
    uint8_t kind;
    uint8_t reserved;
};

_Static_assert(
    sizeof(struct frame_owner) == 8,
    "frame ownership records must remain exactly eight bytes"
);

struct frame_range_snapshot {
    uint64_t base;
    uint64_t frame_count;
    uint64_t bitmap_offset;
};

struct frame_reference {
    uint64_t frame_index;
    struct frame_owner owner;
};

struct frame_owner_links {
    uint32_t previous;
    uint32_t next;
};

struct micros_process_frame_index {
    uint32_t head;
    uint32_t count;
};

struct frame_selection {
    size_t word_count;
    uint64_t frame_count;
    uint64_t bitmap[FRAME_ALLOCATOR_BITMAP_WORDS];
    uint16_t words[FRAME_ALLOCATOR_BITMAP_WORDS];
    uint16_t positions[FRAME_ALLOCATOR_BITMAP_WORDS];
};

_Static_assert(sizeof(struct frame_owner_links) == 8,
               "frame links must remain compact indices");
_Static_assert(sizeof(struct micros_process_frame_index) == 8,
               "process frame indexes must remain compact");
_Static_assert(sizeof(struct frame_selection) == 49168,
               "RV64 frame selections have a fixed storage bound");
_Static_assert(FRAME_ALLOCATOR_BITMAP_WORDS <= UINT16_MAX,
               "selection positions must encode every published word");
_Static_assert(FRAME_ALLOCATOR_MAX_MANAGED_FRAMES < UINT32_MAX,
               "owner links must encode every managed frame plus one");

struct micros_frame_ownership {
    uint64_t initialization_magic;
    struct micros_frame_allocator *allocator;
    uintptr_t allocator_identity;
    enum frame_ownership_phase phase;
    size_t managed_range_count;
    uint64_t managed_frame_count;
    uint64_t owned_frame_count;
    uint64_t owner_counts[FRAME_OWNER_KIND_COUNT];
    struct frame_range_snapshot
        managed_ranges[FRAME_ALLOCATOR_MAX_MANAGED_RANGES];
    struct frame_owner
        owners[FRAME_ALLOCATOR_MAX_MANAGED_FRAMES];
    uint8_t
        handoff_targets[FRAME_ALLOCATOR_MAX_MANAGED_FRAMES];
    struct frame_owner_links
        owner_links[FRAME_ALLOCATOR_MAX_MANAGED_FRAMES];
    struct micros_process_frame_index process_frames[MICROS_PROCESS_CAPACITY];
};

struct frame_vm_claim_plan {
    uint64_t frame_index;
};

struct frame_vm_transferable_release_plan {
    uint32_t frame_count;
    uint32_t reserved;
    uint64_t frame_indices[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
};

struct frame_vm_freeze_plan {
    struct micros_process_handle process;
    uint32_t data_frame_count;
    uint32_t reserved;
    uint64_t
        data_frame_indices[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    uint64_t
        table_frame_indices[VM_LOAD_PAGE_TABLE_FRAME_COUNT];
};

struct frame_vm_process_release_plan {
    struct micros_process_handle process;
    uint32_t data_frame_count;
    uint32_t reserved;
    uint64_t
        data_frame_indices[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    uint64_t
        table_frame_indices[VM_LOAD_PAGE_TABLE_FRAME_COUNT];
};

struct frame_vm_process_rebind_plan {
    struct micros_process_handle from_process;
    struct micros_process_handle to_process;
    uint32_t data_frame_count;
    uint32_t reserved;
    uint64_t
        data_frame_indices[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    uint64_t
        table_frame_indices[VM_LOAD_PAGE_TABLE_FRAME_COUNT];
};

_Static_assert(
    sizeof(((struct micros_frame_ownership *)0)->handoff_targets[0]) == 1,
    "handoff targets must remain one byte per frame"
);

enum frame_ownership_error {
    FRAME_OWNERSHIP_OK = 0,
    FRAME_OWNERSHIP_ERROR_ARGUMENT,
    FRAME_OWNERSHIP_ERROR_STORAGE,
    FRAME_OWNERSHIP_ERROR_ALREADY_INITIALIZED,
    FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED,
    FRAME_OWNERSHIP_ERROR_ALLOCATOR_STATE,
    FRAME_OWNERSHIP_ERROR_OWNER,
    FRAME_OWNERSHIP_ERROR_PHASE,
    FRAME_OWNERSHIP_ERROR_EXHAUSTED,
    FRAME_OWNERSHIP_ERROR_UNALIGNED,
    FRAME_OWNERSHIP_ERROR_UNMANAGED,
    FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED,
    FRAME_OWNERSHIP_ERROR_WRONG_OWNER,
    FRAME_OWNERSHIP_ERROR_TRANSITION,
    FRAME_OWNERSHIP_ERROR_INVARIANT,
};

enum frame_ownership_error frame_owner_make_kernel(
    enum frame_owner_kind kind,
    struct frame_owner *owner
);

enum frame_ownership_error frame_owner_make_process(
    enum frame_owner_kind kind,
    struct micros_process_handle process,
    struct frame_owner *owner
);

enum frame_ownership_error frame_ownership_initialize(
    struct micros_frame_ownership *ownership,
    struct micros_frame_allocator *allocator
);

enum frame_ownership_error frame_ownership_allocate(
    struct micros_frame_ownership *ownership,
    struct frame_owner owner,
    uint64_t *physical_address
);

enum frame_ownership_error frame_ownership_release(
    struct micros_frame_ownership *ownership,
    struct frame_owner expected_owner,
    uint64_t physical_address
);

enum frame_ownership_error
frame_ownership_prepare_handoff(
    struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    struct frame_owner expected_owner,
    enum frame_handoff_target target
);

enum frame_ownership_error
frame_ownership_prepare_wired_process_user_set(
    struct micros_frame_ownership *ownership,
    const struct frame_selection *selection
);

enum frame_ownership_error frame_ownership_lookup(
    const struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    struct frame_owner *owner
);

/* Requires admitted metadata in the same protected, non-mutating epoch. */
enum frame_ownership_error frame_ownership_lookup_prevalidated(
    const struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    struct frame_reference *reference
);

enum frame_ownership_error
frame_ownership_count_process(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    uint64_t *count
);

enum frame_ownership_error
frame_ownership_rotate_process_generation(
    struct micros_frame_ownership *ownership,
    struct micros_process_handle old_process,
    uint32_t new_generation
);

enum frame_ownership_error
frame_ownership_release_process_set(
    struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const struct frame_selection *selection
);

enum frame_ownership_error
frame_ownership_complete_handoff(
    struct micros_frame_ownership *ownership
);

enum frame_ownership_error frame_ownership_validate(
    const struct micros_frame_ownership *ownership
);

enum frame_ownership_error
frame_ownership_vm_claim_preflight(
    const struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    struct frame_vm_claim_plan *plan
);

void frame_ownership_vm_claim_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct frame_vm_claim_plan *plan
);

enum frame_ownership_error
frame_ownership_vm_release_transferable_preflight(
    const struct micros_frame_ownership *ownership,
    const uint64_t *physical_addresses,
    size_t physical_address_count,
    struct frame_vm_transferable_release_plan *plan
);

void frame_ownership_vm_release_transferable_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct frame_vm_transferable_release_plan *plan
);

enum frame_ownership_error
frame_ownership_vm_freeze_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct frame_vm_freeze_plan *plan
);

void frame_ownership_vm_freeze_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct frame_vm_freeze_plan *plan
);

enum frame_ownership_error
frame_ownership_vm_fork_clone_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct frame_vm_freeze_plan *plan
);

void frame_ownership_vm_fork_clone_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct frame_vm_freeze_plan *plan
);

enum frame_ownership_error
frame_ownership_vm_release_process_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct frame_vm_process_release_plan *plan
);

void frame_ownership_vm_release_process_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct frame_vm_process_release_plan *plan
);

enum frame_ownership_error
frame_ownership_vm_rebind_process_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle from_process,
    struct micros_process_handle to_process,
    uint32_t expected_to_frame_count,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct frame_vm_process_rebind_plan *plan
);

void frame_ownership_vm_rebind_process_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct frame_vm_process_rebind_plan *plan
);

enum frame_ownership_error
frame_ownership_validate_metadata(
    const struct micros_frame_ownership *ownership
);

enum frame_ownership_error
frame_ownership_validate_active(
    const struct micros_frame_ownership *ownership
);

bool frame_selection_add(
    struct frame_selection *selection,
    uint64_t frame_index
);

bool frame_selection_contains(
    const struct frame_selection *selection,
    uint64_t frame_index
);

bool frame_selection_clear(
    struct frame_selection *selection
);

#endif
