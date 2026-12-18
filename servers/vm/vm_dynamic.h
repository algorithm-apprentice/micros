#ifndef MICROS_SERVERS_VM_DYNAMIC_H
#define MICROS_SERVERS_VM_DYNAMIC_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"
#include "micros/syscall_abi.h"
#include "micros/vm_dynamic.h"
#include "micros/vm_service.h"
#include "servers/vm/vm_region.h"

struct micros_vm_dynamic_backend {
    bool (*alloc_frame)(void *context, uint64_t *physical_address);
    void (*free_frame)(void *context, uint64_t physical_address);
    bool (*has_free_frames)(void *context, size_t count);
    bool (*resolve_application)(
        void *context,
        micros_endpoint_t endpoint,
        uint16_t *process_slot
    );
    bool (*static_range_is_mapped)(
        void *context,
        uint16_t process_slot,
        uint64_t start_va,
        uint64_t end_va
    );
    enum micros_syscall_abi_result (*install_table)(
        void *context,
        micros_endpoint_t endpoint,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum micros_syscall_abi_result (*remove_table)(
        void *context,
        micros_endpoint_t endpoint,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum micros_syscall_abi_result (*map_page)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t prot,
        uint32_t flags
    );
    enum micros_syscall_abi_result (*protect_page)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t prot
    );
    enum micros_syscall_abi_result (*unmap_page)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t flags
    );
    enum micros_syscall_abi_result (*fault_resume)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t fault_token
    );
    enum micros_syscall_abi_result (*fault_kill)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t fault_token,
        uint32_t cause
    );
    enum micros_syscall_abi_result (*exit_unmap_page)(
        void *context,
        uint64_t exit_token,
        uint64_t load_token,
        uint64_t mapping_generation,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t flags
    );
    enum micros_syscall_abi_result (*exit_remove_table)(
        void *context,
        uint64_t exit_token,
        uint64_t load_token,
        uint64_t mapping_generation,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum micros_syscall_abi_result (*fork_install_table)(
        void *context,
        uint64_t child_load_token,
        uint64_t child_mapping_generation,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum micros_syscall_abi_result (*fork_share_page)(
        void *context,
        micros_endpoint_t parent_endpoint,
        uint64_t child_load_token,
        uint64_t child_mapping_generation,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t flags
    );
    enum micros_syscall_abi_result (*cow_split)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t old_physical_address,
        uint64_t new_physical_address,
        uint32_t new_prot,
        uint32_t flags
    );
    bool (*is_vfs_endpoint)(
        void *context,
        micros_endpoint_t endpoint
    );
    bool (*copy_from_grant)(
        void *context,
        micros_endpoint_t endpoint,
        uint32_t grant
    );
    enum micros_syscall_abi_result (*load_page)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t prot,
        uint32_t flags
    );
    enum micros_syscall_abi_result (*release_shared_frame)(
        void *context,
        uint64_t physical_address
    );
    uint32_t (*static_page_count)(
        void *context,
        uint16_t process_slot
    );
    bool (*copy_to_grant)(
        void *context,
        micros_endpoint_t endpoint,
        uint32_t grant,
        const void *src,
        size_t length
    );
    void (*query_frame_stats)(
        void *context,
        uint64_t *total_frames_out,
        uint64_t *free_frames_out,
        uint64_t *wired_frames_out,
        uint64_t *dynamic_wired_out,
        uint64_t *dynamic_table_out
    );
    uint64_t (*read_entropy_ticks)(
        void *context
    );
    void (*query_static_maps)(
        void *context,
        uint16_t process_slot,
        struct micros_vm_map_entry *entries,
        size_t max_entries,
        size_t *count_out
    );
    bool (*slot_to_endpoint)(
        void *context,
        uint16_t process_slot,
        micros_endpoint_t *endpoint_out
    );
    enum micros_syscall_abi_result (*age_page)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address
    );
    enum micros_syscall_abi_result (*evict_page)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t flags
    );
    bool (*swap_write_block)(
        void *context,
        uint32_t disk_block
    );
    bool (*swap_read_block)(
        void *context,
        uint32_t disk_block,
        bool *stale_out
    );
    bool (*copy_from_grant_bytes)(
        void *context,
        micros_endpoint_t endpoint,
        uint32_t grant,
        void *dst,
        size_t length
    );
};

void micros_vm_dynamic_handle_user_message(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
);

bool micros_vm_dynamic_handle_page_fault(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    const struct micros_vm_page_fault_info *fault
);

bool micros_vm_dynamic_release_process_exit(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t process_slot,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation
);

bool micros_vm_dynamic_release_process_exec(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t process_slot,
    micros_endpoint_t caller_endpoint
);

bool micros_vm_dynamic_clone_fork(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t parent_slot,
    uint16_t child_slot,
    micros_endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    enum micros_vm_control_result *result_out
);

bool micros_vm_dynamic_set_rlimit(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t rlim_as_bytes,
    uint64_t rlim_data_bytes
);

bool micros_vm_dynamic_set_sandbox(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint32_t sandbox_flags,
    uint32_t sandbox_promises
);

bool micros_vm_dynamic_cgroup_set_limit(
    struct micros_vm_region_store *store,
    uint8_t cgroup_id,
    uint32_t memory_max_pages
);

bool micros_vm_dynamic_cgroup_attach(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint8_t new_cgroup_id
);

bool micros_vm_dynamic_cgroup_query(
    const struct micros_vm_region_store *store,
    uint8_t cgroup_id,
    uint32_t *pages_used_out,
    uint32_t *pages_max_out,
    uint32_t *oom_kills_out
);

bool micros_vm_dynamic_cgroup_reset(
    struct micros_vm_region_store *store,
    uint8_t cgroup_id
);

#endif
