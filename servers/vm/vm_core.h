#ifndef MICROS_SERVERS_VM_CORE_H
#define MICROS_SERVERS_VM_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_objects.h"
#include "micros/spawn.h"
#include "micros/vm_bootstrap.h"
#include "servers/vm/vm_image.h"

enum {
    VM_PAGE_TABLE_FRAME_COUNT = 4,
    VM_MAPPING_RECORD_CAPACITY = MICROS_PROCESS_CAPACITY,
    VM_MAPPING_ENTRY_CAPACITY =
        MICROS_APPLICATION_RESIDENT_PAGE_MAX
            + VM_PAGE_TABLE_FRAME_COUNT,
    VM_MAPPING_RECORD_SIZE = 3200,
    VM_MAPPING_RECORD_ARRAY_SIZE =
        VM_MAPPING_RECORD_CAPACITY
            * VM_MAPPING_RECORD_SIZE,
    VM_FREE_BITMAP_WORDS =
        VM_MAX_MANAGED_FRAMES / 64,
    VM_FREE_PAGE_CACHE_CAPACITY = 20,
};

enum vm_core_error {
    VM_CORE_OK = 0,
    VM_CORE_ERROR_ARGUMENT,
    VM_CORE_ERROR_BOOT,
    VM_CORE_ERROR_STATE,
    VM_CORE_ERROR_NO_SPACE,
    VM_CORE_ERROR_REQUEST,
    VM_CORE_ERROR_EXECUTABLE,
    VM_CORE_ERROR_TOO_BIG,
    VM_CORE_ERROR_INVARIANT,
};

enum vm_loader_phase {
    VM_LOADER_UNINITIALIZED = 0,
    VM_LOADER_IDLE,
    VM_LOADER_INPUT_COPIED,
    VM_LOADER_LOADING,
    VM_LOADER_FROZEN,
    VM_LOADER_EXIT_RELEASING,
};

enum vm_mapping_record_phase {
    VM_MAPPING_RECORD_UNUSED = 0,
    VM_MAPPING_RECORD_LOADING,
    VM_MAPPING_RECORD_FROZEN,
    VM_MAPPING_RECORD_ACTIVE,
    VM_MAPPING_RECORD_EXIT_RELEASING,
};

enum vm_local_frame_state {
    VM_LOCAL_FRAME_UNUSED = VM_FRAME_UNUSED,
    VM_LOCAL_FRAME_FREE = VM_FRAME_FREE,
    VM_LOCAL_FRAME_KERNEL = VM_FRAME_KERNEL,
    VM_LOCAL_FRAME_SELF_WIRED = VM_FRAME_SELF_WIRED,
    VM_LOCAL_FRAME_SERVICE_WIRED =
        VM_FRAME_SERVICE_WIRED,
    VM_LOCAL_FRAME_TRANSFERABLE =
        0x80 | VM_FRAME_TRANSFERABLE,
    VM_LOCAL_FRAME_LOAD_RESERVED,
    VM_LOCAL_FRAME_PROCESS_WIRED,
    VM_LOCAL_FRAME_PROCESS_PAGE_TABLE,
};

enum vm_mapping_entry_role {
    VM_MAPPING_ENTRY_USER_PAGE = 1,
    VM_MAPPING_ENTRY_ROOT_PAGE_TABLE,
    VM_MAPPING_ENTRY_LEVEL1_PAGE_TABLE,
    VM_MAPPING_ENTRY_IMAGE_PAGE_TABLE,
    VM_MAPPING_ENTRY_STACK_PAGE_TABLE,
};

enum vm_load_page_kind {
    VM_LOAD_PAGE_IMAGE = 1,
    VM_LOAD_PAGE_STACK,
};

struct vm_mapping_entry {
    uint64_t virtual_address;
    uint64_t physical_address;
    uint32_t permissions;
    uint8_t role;
    uint8_t reserved[3];
};

struct vm_mapping_record {
    uint64_t load_token;
    uint64_t mapping_generation;
    uint64_t semantic_pid;
    uint32_t process_generation;
    uint16_t process_slot;
    uint8_t phase;
    uint8_t entry_count;
    struct vm_mapping_entry
        entries[VM_MAPPING_ENTRY_CAPACITY];
};

struct vm_service_load_transaction {
    uint64_t process_reservation_token;
    uint64_t load_token;
    uint64_t semantic_pid;
    uint64_t mapping_generation;
    uint64_t exec_replace_load_token;
    uint64_t fork_parent_load_token;
    struct micros_process_handle process;
    struct micros_application_stack_values stack_values;
    uint32_t executable_size;
    uint32_t request_size;
    uint32_t page_count;
    uint32_t completed_page_count;
    uint32_t scratch_page;
    uint32_t scratch_filled;
    uint64_t table_frames[VM_PAGE_TABLE_FRAME_COUNT];
    uint64_t data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    struct vm_elf_plan elf_plan;
    struct micros_application_stack_plan stack_plan;
};

struct vm_load_page_action {
    uint64_t virtual_address;
    uint64_t physical_address;
    uint32_t permissions;
    uint32_t page_index;
    uint32_t kind;
    uint32_t file_size;
    uint64_t file_offset;
};

struct vm_freeze_plan {
    uint64_t load_token;
    uint64_t table_frames[VM_PAGE_TABLE_FRAME_COUNT];
    uint64_t entry;
    uint64_t stack_pointer;
    uint32_t image_page_count;
    uint32_t data_page_count;
    uint64_t page_plan_digest;
};

struct vm_exit_action {
    uint64_t load_token;
    uint64_t mapping_generation;
    uint64_t semantic_pid;
    uint32_t process_generation;
    uint16_t process_slot;
    uint16_t reserved;
};

struct micros_vm_state {
    uint64_t initialization_magic;
    uint32_t phase;
    uint32_t reserved;
    struct micros_vm_boot_info *boot_info;
    struct vm_boot_summary boot_summary;
    struct vm_service_load_transaction transaction;
    struct vm_mapping_record
        mapping_records[VM_MAPPING_RECORD_CAPACITY];
    uint64_t file_pages[VM_MAPPING_RECORD_CAPACITY];
    uint32_t dynamic_wired_count;
    uint32_t dynamic_table_count;
    uint64_t
        free_bitmap[VM_FREE_BITMAP_WORDS];
    uint32_t allocation_origin;
    uint32_t free_page_cache_count;
    uint32_t free_page_cache[VM_FREE_PAGE_CACHE_CAPACITY];
    uint8_t executable_header[VM_ELF_HEADER_STORAGE_SIZE];
    uint8_t executable_page[MICROS_APPLICATION_STACK_PAGE_SIZE];
    uint8_t request_bytes[MICROS_SPAWN_REQUEST_SIZE_MAX];
    struct vm_elf_plan scratch_elf_plan;
    uint64_t scratch_data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
};

enum vm_core_error vm_state_initialize(
    struct micros_vm_state *state,
    struct micros_vm_boot_info *boot_info,
    uint32_t expected_service_id,
    uint32_t expected_self_endpoint,
    uint32_t expected_address_space_count
);

enum vm_core_error vm_state_validate(
    const struct micros_vm_state *state
);

enum vm_core_error vm_load_prepare(
    struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    const uint8_t *executable_header,
    size_t executable_header_size,
    size_t executable_size,
    const uint8_t *request_bytes,
    size_t request_size,
    const struct micros_application_stack_values *stack_values
);

enum vm_core_error vm_exec_load_prepare(
    struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    uint64_t old_load_token,
    const uint8_t *executable_header,
    size_t executable_header_size,
    size_t executable_size,
    const uint8_t *request_bytes,
    size_t request_size,
    const struct micros_application_stack_values *stack_values
);

enum vm_core_error vm_fork_load_prepare(
    struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    uint64_t parent_load_token
);

enum vm_core_error vm_fork_load_plan(
    const struct micros_vm_state *state,
    uint32_t parent_endpoint,
    struct vm_fork_clone_plan *plan
);

enum vm_core_error vm_fork_load_frozen(
    struct micros_vm_state *state,
    uint64_t mapping_generation
);

bool vm_state_is_frozen_fork_child(
    const struct micros_vm_state *state,
    uint32_t application
);

enum vm_core_error vm_load_bind(
    struct micros_vm_state *state,
    struct micros_process_handle process,
    uint64_t load_token
);

enum vm_core_error vm_load_next_page(
    const struct micros_vm_state *state,
    struct vm_load_page_action *action
);

enum vm_core_error vm_load_scratch_mapped(
    struct micros_vm_state *state,
    uint32_t page_index
);

enum vm_core_error vm_load_fill_scratch(
    struct micros_vm_state *state,
    uint32_t page_index,
    const uint8_t *image_bytes,
    size_t image_bytes_size,
    uint8_t *page,
    size_t page_size
);

enum vm_core_error vm_load_scratch_committed(
    struct micros_vm_state *state,
    uint32_t page_index
);

enum vm_core_error vm_load_freeze_plan(
    const struct micros_vm_state *state,
    struct vm_freeze_plan *plan
);

enum vm_core_error vm_load_frozen(
    struct micros_vm_state *state,
    uint64_t mapping_generation
);

enum vm_core_error vm_load_aborted(
    struct micros_vm_state *state,
    uint64_t load_token,
    uint64_t mapping_generation
);

enum vm_core_error vm_load_committed(
    struct micros_vm_state *state,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t semantic_pid
);

enum vm_core_error vm_exec_committed(
    struct micros_vm_state *state,
    uint64_t old_load_token,
    uint64_t staging_load_token,
    uint64_t staging_mapping_generation,
    uint64_t semantic_pid,
    uint64_t final_load_token
);

enum vm_core_error vm_exit_release_begin(
    struct micros_vm_state *state,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t semantic_pid,
    struct vm_exit_action *action
);

enum vm_core_error vm_exit_release_complete(
    struct micros_vm_state *state,
    const struct vm_exit_action *action
);

_Static_assert(
    sizeof(struct vm_mapping_entry) == 24,
    "VM mapping entries must remain exactly 24 bytes"
);
_Static_assert(
    offsetof(struct vm_mapping_entry, virtual_address) == 0
        && offsetof(
            struct vm_mapping_entry,
            physical_address
        ) == 8
        && offsetof(struct vm_mapping_entry, permissions) == 16
        && offsetof(struct vm_mapping_entry, role) == 20
        && offsetof(struct vm_mapping_entry, reserved) == 21,
    "VM mapping entry offsets changed"
);
_Static_assert(
    sizeof(struct vm_mapping_record)
        == VM_MAPPING_RECORD_SIZE,
    "VM mapping records must remain exactly 3200 bytes"
);
_Static_assert(
    offsetof(struct vm_mapping_record, load_token) == 0
        && offsetof(
            struct vm_mapping_record,
            mapping_generation
        ) == 8
        && offsetof(struct vm_mapping_record, semantic_pid) == 16
        && offsetof(
            struct vm_mapping_record,
            process_generation
        ) == 24
        && offsetof(struct vm_mapping_record, process_slot) == 28
        && offsetof(struct vm_mapping_record, phase) == 30
        && offsetof(struct vm_mapping_record, entry_count) == 31
        && offsetof(struct vm_mapping_record, entries) == 32,
    "VM mapping record offsets changed"
);
_Static_assert(
    sizeof(((struct micros_vm_state *)0)->mapping_records)
        == VM_MAPPING_RECORD_ARRAY_SIZE,
    "VM mapping record array must remain exactly fifty pages"
);
_Static_assert(
    sizeof(((struct micros_vm_state *)0)->free_bitmap)
        == 32768,
    "VM current free-frame bitmap must remain exactly eight pages"
);
_Static_assert(
    offsetof(struct micros_vm_state, executable_header)
        - offsetof(struct micros_vm_state, allocation_origin) <= 128,
    "VM allocator metadata exceeds its existing-image allowance"
);
_Static_assert(
    sizeof(struct micros_vm_state)
        <= 68 * MICROS_APPLICATION_STACK_PAGE_SIZE,
    "VM portable state exceeds its streaming resident-memory budget"
);

#endif
