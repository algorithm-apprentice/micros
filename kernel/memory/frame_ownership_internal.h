#ifndef FRAME_OWNERSHIP_INTERNAL_H
#define FRAME_OWNERSHIP_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/frame_ownership.h"

void frame_ownership_clear_bytes(void *storage, size_t size);

void frame_ownership_copy_bytes(
    void *destination,
    const void *source,
    size_t size
);

bool frame_owner_is_equal(
    struct frame_owner left,
    struct frame_owner right
);

bool frame_process_handle_is_valid(
    struct micros_process_handle process
);

bool frame_owner_kind_is_process_bound(uint8_t kind);

bool frame_owner_is_valid(struct frame_owner owner);

enum frame_ownership_error
frame_ownership_require_initialized(
    const struct micros_frame_ownership *ownership
);

bool frame_ownership_geometry_matches(
    const struct micros_frame_ownership *ownership
);

enum frame_ownership_error
frame_ownership_physical_address_to_index(
    const struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    uint64_t *frame_index
);

bool frame_ownership_allocator_bit_is_set(
    const struct micros_frame_allocator *allocator,
    uint64_t frame_index
);

bool frame_ownership_handoff_target_is_valid(
    struct frame_owner owner,
    uint8_t target
);

void frame_ownership_allocator_mark_allocated(
    struct micros_frame_allocator *allocator,
    uint64_t frame_index
);

void frame_ownership_allocator_mark_free(
    struct micros_frame_allocator *allocator,
    uint64_t frame_index
);

enum frame_ownership_error
frame_ownership_vm_transition_preflight(
    const struct micros_frame_ownership *ownership
);

bool frame_ownership_first_duplicate_page(
    const uint64_t *data_frames,
    size_t data_count,
    const uint64_t *table_frames,
    size_t table_count,
    size_t *first_duplicate
);

enum frame_ownership_error
frame_ownership_vm_process_set_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    enum frame_owner_kind data_owner_kind,
    enum frame_owner_kind table_owner_kind,
    uint64_t
        data_frame_indices[MICROS_APPLICATION_RESIDENT_PAGE_MAX],
    uint64_t
        table_frame_indices[VM_LOAD_PAGE_TABLE_FRAME_COUNT]
);

bool frame_ownership_active_geometry_matches(
    const struct micros_frame_ownership *ownership
);

enum frame_ownership_error
frame_ownership_selected_record(
    const struct micros_frame_ownership *ownership,
    uint64_t frame_index,
    struct frame_owner *owner
);

enum frame_ownership_error
frame_ownership_selected_record_prevalidated(
    const struct micros_frame_ownership *ownership,
    uint64_t frame_index,
    struct frame_owner *owner
);

enum frame_ownership_error
frame_ownership_lookup_owner_prevalidated(
    const struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    struct frame_owner *owner
);

bool frame_ownership_index_can_insert(
    const struct micros_frame_ownership *ownership,
    uint16_t slot,
    uint64_t frame_index,
    uint32_t additions
);

bool frame_ownership_index_can_remove(
    const struct micros_frame_ownership *ownership,
    uint64_t frame_index
);

void frame_ownership_index_insert_prevalidated(
    struct micros_frame_ownership *ownership,
    uint64_t frame_index
);

void frame_ownership_index_remove_prevalidated(
    struct micros_frame_ownership *ownership,
    uint64_t frame_index
);

enum frame_ownership_error frame_ownership_check_selection(
    const struct frame_selection *selection,
    uint64_t managed_frame_count
);

#endif
