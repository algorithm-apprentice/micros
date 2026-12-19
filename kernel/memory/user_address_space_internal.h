#ifndef MICROS_KERNEL_USER_ADDRESS_SPACE_INTERNAL_H
#define MICROS_KERNEL_USER_ADDRESS_SPACE_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kernel/tty/tty_handoff_core.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/frame_ownership.h"
#include "micros/kernel_address_space.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_objects.h"
#include "micros/user_address_space.h"
#include "micros/user_address_space_core.h"

enum {
    MICROS_USER_ADDRESS_SPACE_USER_ROOT_INDEX = 1,
};

struct micros_tty_device_authority;

struct micros_user_address_space_page_table {
    uint64_t entries[MICROS_SV39_TABLE_ENTRY_COUNT];
};

struct micros_user_address_space_page_indices {
    uint16_t root;
    uint16_t middle;
    uint16_t leaf;
};

struct micros_user_address_space_runtime_view {
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    const struct micros_kernel_address_space_report *kernel_report;
    const struct micros_process *process;
    struct micros_process_handle process_handle;
    uint64_t process_root;
    enum micros_frame_ownership_phase ownership_phase;
};

enum micros_user_address_space_scratch_mode {
    MICROS_USER_ADDRESS_SPACE_SCRATCH_IDLE = 0,
    MICROS_USER_ADDRESS_SPACE_SCRATCH_FULL,
    MICROS_USER_ADDRESS_SPACE_SCRATCH_SELECTED,
};

struct micros_user_address_space_scratch_lease {
    bool active;
    uint8_t mode;
    uint64_t frame_count;
    size_t word_count;
    uint64_t *reachable_bitmap;
    uint64_t *release_bitmap;
    struct micros_frame_selection *reachable_selection;
    struct micros_frame_selection *release_selection;
};

struct micros_user_address_space_tty_uart_plan {
    bool active;
    uint16_t leaf_index;
    uint8_t reserved[5];
    struct micros_process_handle process;
    uint64_t root_physical_address;
    uint64_t leaf_table_physical_address;
    uint64_t leaf_pte;
};

struct micros_user_address_space_vm_scratch_plan {
    bool active;
    uint8_t reserved0[5];
    uint16_t leaf_index;
    struct micros_process_handle process;
    uint32_t reserved1;
    uint64_t root_physical_address;
    uint64_t leaf_table_physical_address;
    uint64_t physical_address;
    uint64_t leaf_pte;
};

enum micros_user_address_space_vm_freeze_plan_phase {
    MICROS_USER_ADDRESS_SPACE_VM_FREEZE_PLAN_UNUSED = 0,
    MICROS_USER_ADDRESS_SPACE_VM_FREEZE_PLAN_PREPARED,
    MICROS_USER_ADDRESS_SPACE_VM_FREEZE_PLAN_CONSTRUCTED,
};

struct micros_user_address_space_vm_freeze_plan {
    uint32_t phase;
    uint32_t reserved;
    struct micros_user_address_space_vm_table_plan tables;
};

struct micros_user_address_space_vm_teardown_plan {
    bool active;
    uint8_t reserved0[3];
    uint32_t entry_count;
    struct micros_process_handle process;
    uint32_t reserved1;
    uint64_t root_physical_address;
    uint64_t
        table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT];
    uint64_t
        data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
};

uintptr_t micros_user_address_space_runtime_lock(void);

void micros_user_address_space_runtime_unlock(
    uintptr_t saved_status
);

enum micros_user_address_space_error
micros_user_address_space_runtime_require_bootstrap(
    struct micros_user_address_space_runtime_view *view
);

enum micros_user_address_space_error
micros_user_address_space_runtime_require_read(
    struct micros_user_address_space_runtime_view *view
);

enum micros_user_address_space_error
micros_user_address_space_runtime_resolve_process(
    struct micros_user_address_space_runtime_view *view,
    struct micros_process_handle process,
    bool require_root,
    const struct micros_process **resolved
);

enum micros_user_address_space_error
micros_user_address_space_map_object_error(
    enum micros_kernel_object_error error
);

enum micros_user_address_space_error
micros_user_address_space_map_ownership_error(
    enum micros_frame_ownership_error error
);

enum micros_user_address_space_error
micros_user_address_space_acquire_scratch(
    const struct micros_user_address_space_runtime_view *view,
    struct micros_user_address_space_scratch_lease *lease
);

void micros_user_address_space_release_scratch(
    struct micros_user_address_space_scratch_lease *lease
);

bool micros_user_address_space_process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
);

uint64_t micros_user_address_space_active_root(void);

uint64_t micros_user_address_space_expected_satp(uint64_t root);

_Noreturn void micros_user_address_space_panic_invariant(
    const char *reason
);

enum micros_user_address_space_error
micros_user_address_space_allocate_owned_frame(
    struct micros_frame_owner owner,
    uint64_t *physical_address
);

#ifdef MICROS_BUILD_USER_ADDRESS_SPACE_TEST
void micros_user_address_space_test_set_allocation_limit(
    size_t successful_allocations
);
#endif

static inline struct micros_user_address_space_page_table *
micros_user_address_space_table_at(
    uint64_t physical_address
)
{
    return (struct micros_user_address_space_page_table *)micros_phys_to_virt(physical_address);
}

bool micros_user_address_space_bytes_equal(
    const void *left,
    const void *right,
    size_t size
);

void micros_user_address_space_clear_page(
    uint64_t physical_address
);

bool micros_user_address_space_user_page_is_valid(
    uint64_t virtual_address
);

bool micros_user_address_space_user_byte_address_is_valid(
    uint64_t virtual_address
);

bool micros_user_address_space_permissions_are_valid(
    uint32_t permissions
);

bool micros_user_address_space_frame_index(
    const struct micros_frame_ownership *ledger,
    uint64_t physical_address,
    uint64_t *frame_index
);

bool micros_user_address_space_physical_address(
    const struct micros_frame_ownership *ledger,
    uint64_t frame_index,
    uint64_t *physical_address
);

enum micros_user_address_space_error
micros_user_address_space_decode_pte(
    uint64_t pte,
    struct micros_sv39_decoded_pte *decoded
);

enum micros_user_address_space_error
micros_user_address_space_read_page_indices(
    uint64_t virtual_address,
    struct micros_user_address_space_page_indices *indices
);

void micros_user_address_space_clear_bitmap(
    uint64_t *bitmap,
    size_t word_count
);

bool micros_user_address_space_bitmap_contains(
    const uint64_t *bitmap,
    size_t word_count,
    uint64_t frame_index
);

bool micros_user_address_space_bitmap_add(
    uint64_t *bitmap,
    size_t word_count,
    uint64_t frame_index
);

enum micros_user_address_space_error
micros_user_address_space_load_tty_device_authority(
    bool *active,
    struct micros_tty_device_authority *authority
);

enum micros_user_address_space_error
micros_user_address_space_load_vm_scratch_authority(
    bool *active,
    struct micros_user_address_space_vm_scratch_authority
        *authority
);

bool micros_user_address_space_leaf_matches_vm_scratch_authority(
    bool authority_active,
    const struct micros_user_address_space_vm_scratch_authority
        *authority,
    struct micros_process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct micros_sv39_decoded_pte *leaf
);

enum micros_user_address_space_error
micros_user_address_space_classify_tty_device_leaf(
    bool authority_active,
    const struct micros_tty_device_authority *authority,
    struct micros_process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct micros_sv39_decoded_pte *leaf,
    bool *is_device
);

enum micros_user_address_space_error
micros_user_address_space_reject_exceptional_leaf(
    struct micros_process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct micros_sv39_decoded_pte *leaf
);

enum micros_user_address_space_error
micros_user_address_space_validate_locked(
    struct micros_user_address_space_runtime_view *runtime,
    const struct micros_user_address_space_scratch_lease *lease,
    struct micros_process_handle process,
    const struct micros_process **resolved_process
);

enum micros_user_address_space_error
micros_user_address_space_validate_all_process_roots_locked(
    struct micros_user_address_space_runtime_view *runtime,
    const struct micros_kernel_objects *objects,
    const struct micros_user_address_space_scratch_lease *lease
);

enum micros_user_address_space_error micros_user_address_space_validate_vm_table_plan_locked(
    struct micros_user_address_space_runtime_view *runtime,
    struct micros_user_address_space_scratch_lease *lease,
    const struct micros_user_address_space_vm_table_plan *plan
);

enum micros_user_address_space_error micros_user_address_space_validate_vm_kernel_root(
    const struct micros_user_address_space_runtime_view *runtime
);

enum micros_user_address_space_error micros_user_address_space_validate_pm_execution_mapping(
    struct micros_process_handle process,
    const struct micros_vm_kernel_mapping_record *mapping
);

enum micros_user_address_space_error
micros_user_address_space_visit_mappings_locked(
    struct micros_process_handle process_handle,
    const struct micros_process *process,
    micros_user_mapping_visitor visitor,
    void *context,
    size_t *mapping_count
);

enum micros_user_address_space_error
micros_user_address_space_lookup_leaf_locked(
    struct micros_user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t virtual_address,
    struct micros_sv39_decoded_pte *leaf_entry,
    uint64_t **leaf_pte,
    uint64_t *middle_physical_address,
    uint64_t *leaf_physical_address
);

enum micros_user_address_space_error
micros_user_address_space_locate_leaf_slot_locked(
    struct micros_user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t virtual_address,
    struct micros_sv39_decoded_pte *leaf_entry,
    uint64_t **leaf_pte,
    uint64_t *leaf_table_physical_address
);

enum micros_user_address_space_error
micros_user_address_space_prepare_tty_uart_mapping(
    struct micros_process_handle process,
    uint64_t expected_root_physical_address,
    struct micros_user_address_space_tty_uart_plan *plan
);

enum micros_user_address_space_error
micros_user_address_space_inspect_bootstrap_tty_uart(
    struct micros_process_handle process,
    uint64_t expected_root_physical_address,
    bool mapped
);

void micros_user_address_space_commit_tty_uart_mapping(
    struct micros_user_address_space_tty_uart_plan *plan
);

enum micros_user_address_space_error
micros_user_address_space_validate_tty_uart_mapping(
    struct micros_process_handle process,
    uint64_t expected_root_physical_address
);

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_scratch_mapping(
    struct micros_process_handle process,
    uint64_t expected_root_physical_address,
    uint64_t physical_address,
    struct micros_user_address_space_vm_scratch_plan *plan
);

void micros_user_address_space_commit_vm_scratch_mapping(
    struct micros_user_address_space_vm_scratch_plan *plan
);

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_scratch_removal(
    struct micros_process_handle process,
    uint64_t expected_root_physical_address,
    uint64_t physical_address,
    struct micros_user_address_space_vm_scratch_plan *plan
);

void micros_user_address_space_commit_vm_scratch_removal(
    struct micros_user_address_space_vm_scratch_plan *plan
);

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_freeze(
    const struct micros_vm_load_freeze_action *action,
    struct micros_user_address_space_vm_freeze_plan *plan
);

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_fork_clone(
    const struct micros_vm_load_freeze_action *action,
    struct micros_user_address_space_vm_freeze_plan *plan
);

void micros_user_address_space_construct_vm_freeze_prevalidated(
    struct micros_user_address_space_vm_freeze_plan *plan
);

void micros_user_address_space_install_vm_freeze_prevalidated(
    struct micros_user_address_space_vm_freeze_plan *plan
);

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_teardown(
    struct micros_process_handle process,
    uint64_t root_physical_address,
    const uint64_t
        table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *entries,
    size_t entry_count,
    struct micros_user_address_space_vm_teardown_plan *plan
);

void micros_user_address_space_commit_vm_teardown_prevalidated(
    struct micros_user_address_space_vm_teardown_plan *plan
);

struct micros_user_address_space_vm_exec_swap_plan {
    bool active;
    uint8_t reserved0[3];
    uint32_t old_entry_count;
    struct micros_process_handle caller;
    struct micros_process_handle staging;
    uint64_t old_root_physical_address;
    uint64_t new_root_physical_address;
    uint64_t old_table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT];
    uint64_t old_data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
};

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_exec_swap(
    struct micros_process_handle caller,
    uint64_t old_root_physical_address,
    const uint64_t old_table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *old_entries,
    size_t old_entry_count,
    struct micros_process_handle staging,
    uint64_t new_root_physical_address,
    const uint64_t new_table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *new_entries,
    size_t new_entry_count,
    struct micros_user_address_space_vm_exec_swap_plan *plan
);

void micros_user_address_space_commit_vm_exec_swap_prevalidated(
    struct micros_user_address_space_vm_exec_swap_plan *plan
);

struct micros_user_address_space_bindings {
    struct micros_user_address_space_vm_scratch_authority vm;
    struct micros_tty_device_authority tty;
    bool tty_active;
};

struct micros_user_address_space_path {
    struct micros_user_address_space_page_table *tables[MICROS_SV39_LEVEL_COUNT];
    uint64_t addresses[MICROS_SV39_LEVEL_COUNT];
    struct micros_user_address_space_page_indices indices;
    uint16_t table_count;
    struct micros_sv39_decoded_pte leaf;
    struct micros_process_handle process;
    bool exceptional;
};

_Static_assert(sizeof(struct micros_user_address_space_path) <= 128,
               "selected paths must remain bounded automatic state");
_Static_assert(sizeof(struct micros_user_address_space_bindings) <= 128,
               "selected bindings must remain bounded automatic state");

enum micros_user_address_space_error micros_user_address_space_require_idle(
    const struct micros_user_address_space_runtime_view *view);
enum micros_user_address_space_error micros_user_address_space_load_selected_bindings(
    const struct micros_user_address_space_runtime_view *runtime,
    struct micros_user_address_space_bindings *bindings);
enum micros_user_address_space_error micros_user_address_space_check_selected_table(
    const struct micros_frame_ownership *ledger, struct micros_process_handle process, uint64_t physical_address);
enum micros_user_address_space_error micros_user_address_space_classify_selected_leaf(
    const struct micros_user_address_space_runtime_view *runtime, struct micros_process_handle process,
    uint64_t virtual_address, const struct micros_sv39_decoded_pte *leaf,
    const struct micros_user_address_space_bindings *bindings, bool *exceptional);
enum micros_user_address_space_error micros_user_address_space_select_path(
    struct micros_user_address_space_runtime_view *runtime, struct micros_process_handle process, uint64_t virtual_address,
    const struct micros_user_address_space_bindings *bindings, struct micros_user_address_space_path *path);
enum micros_user_address_space_error micros_user_address_space_validate_selected_root(
    struct micros_user_address_space_runtime_view *runtime, struct micros_process_handle process, const struct micros_user_address_space_bindings *bindings);

struct micros_user_address_space_bootstrap_plan {
    const struct micros_process *process;
    uint64_t root_physical_address;
    uint64_t frame_count;
    bool wired_targets;
};

struct micros_user_address_space_handoff_process {
    uint64_t owned_frame_count;
    uint32_t thread_generation;
    uint16_t thread_slot;
    uint16_t thread_count;
};

_Static_assert(sizeof(struct micros_user_address_space_bootstrap_plan) == 32,
               "bootstrap root plans must remain bounded automatic state");
_Static_assert(sizeof(struct micros_user_address_space_handoff_process) == 16,
               "handoff process summaries must remain compact");

enum micros_user_address_space_error
micros_user_address_space_acquire_selected_scratch(
    const struct micros_user_address_space_runtime_view *view,
    struct micros_user_address_space_scratch_lease *lease
);

enum micros_user_address_space_error
micros_user_address_space_collect_bootstrap_release_locked(
    struct micros_user_address_space_runtime_view *runtime,
    struct micros_user_address_space_scratch_lease *lease,
    struct micros_process_handle process,
    struct micros_user_address_space_bootstrap_plan *plan
);

enum micros_user_address_space_error
micros_user_address_space_collect_bootstrap_handoff_locked(
    struct micros_user_address_space_runtime_view *runtime,
    struct micros_user_address_space_scratch_lease *lease,
    struct micros_process_handle process,
    uint64_t expected_owned_frames,
    struct micros_user_address_space_bootstrap_plan *plan
);

#endif
