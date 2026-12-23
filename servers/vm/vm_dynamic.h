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

struct vm_dynamic_backend {
    bool (*alloc_frame)(void *context, uint64_t *physical_address);
    void (*free_frame)(void *context, uint64_t physical_address);
    bool (*has_free_frames)(void *context, size_t count);
    bool (*resolve_application)(
        void *context,
        endpoint_t endpoint,
        uint16_t *process_slot
    );
    bool (*static_range_is_mapped)(
        void *context,
        uint16_t process_slot,
        uint64_t start_va,
        uint64_t end_va
    );
    enum syscall_abi_result (*install_table)(
        void *context,
        endpoint_t endpoint,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum syscall_abi_result (*remove_table)(
        void *context,
        endpoint_t endpoint,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum syscall_abi_result (*map_page)(
        void *context,
        endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t prot,
        uint32_t flags
    );
    enum syscall_abi_result (*protect_page)(
        void *context,
        endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t prot
    );
    enum syscall_abi_result (*unmap_page)(
        void *context,
        endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t flags
    );
    enum syscall_abi_result (*fault_resume)(
        void *context,
        endpoint_t endpoint,
        uint64_t fault_token
    );
    enum syscall_abi_result (*fault_kill)(
        void *context,
        endpoint_t endpoint,
        uint64_t fault_token,
        uint32_t cause
    );
    enum syscall_abi_result (*exit_unmap_page)(
        void *context,
        uint64_t exit_token,
        uint64_t load_token,
        uint64_t mapping_generation,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t flags
    );
    enum syscall_abi_result (*exit_remove_table)(
        void *context,
        uint64_t exit_token,
        uint64_t load_token,
        uint64_t mapping_generation,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum syscall_abi_result (*fork_install_table)(
        void *context,
        uint64_t child_load_token,
        uint64_t child_mapping_generation,
        uint32_t table_key,
        uint64_t physical_address
    );
    enum syscall_abi_result (*fork_share_page)(
        void *context,
        endpoint_t parent_endpoint,
        uint64_t child_load_token,
        uint64_t child_mapping_generation,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t flags
    );
    enum syscall_abi_result (*cow_split)(
        void *context,
        endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t old_physical_address,
        uint64_t new_physical_address,
        uint32_t new_prot,
        uint32_t flags
    );
    bool (*is_vfs_endpoint)(
        void *context,
        endpoint_t endpoint
    );
    bool (*copy_from_grant)(
        void *context,
        endpoint_t endpoint,
        uint32_t grant
    );
    enum syscall_abi_result (*load_page)(
        void *context,
        endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address,
        uint32_t prot,
        uint32_t flags
    );
    enum syscall_abi_result (*release_shared_frame)(
        void *context,
        uint64_t physical_address
    );
    uint32_t (*static_page_count)(
        void *context,
        uint16_t process_slot
    );
    bool (*copy_to_grant)(
        void *context,
        endpoint_t endpoint,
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
        struct vm_map_entry *entries,
        size_t max_entries,
        size_t *count_out
    );
    bool (*slot_to_endpoint)(
        void *context,
        uint16_t process_slot,
        endpoint_t *endpoint_out
    );
    enum syscall_abi_result (*age_page)(
        void *context,
        endpoint_t endpoint,
        uint64_t virtual_address,
        uint64_t physical_address
    );
    enum syscall_abi_result (*evict_page)(
        void *context,
        endpoint_t endpoint,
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
        endpoint_t endpoint,
        uint32_t grant,
        void *dst,
        size_t length
    );
    enum syscall_abi_result (*pcache_load)(
        void *context,
        uint64_t physical_address
    );
    enum syscall_abi_result (*pcache_read)(
        void *context,
        uint64_t physical_address
    );
    enum syscall_abi_result (*pcache_overwrite)(
        void *context,
        uint64_t physical_address
    );
    bool (*copy_scratch_to_grant)(
        void *context,
        endpoint_t endpoint,
        uint32_t grant
    );
    bool (*patch_scratch_from_grant)(
        void *context,
        endpoint_t endpoint,
        uint32_t grant,
        uint32_t offset_in_page,
        uint32_t length
    );
};

void vm_dynamic_handle_user_message(
    struct vm_region_store *store,
    const struct vm_dynamic_backend *backend,
    void *context,
    const struct ipc_message *request,
    struct ipc_message *reply
);

bool vm_dynamic_handle_page_fault(
    struct vm_region_store *store,
    const struct vm_dynamic_backend *backend,
    void *context,
    const struct vm_page_fault_info *fault
);

bool vm_dynamic_release_process_exit(
    struct vm_region_store *store,
    const struct vm_dynamic_backend *backend,
    void *context,
    uint16_t process_slot,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation
);

bool vm_dynamic_release_process_exec(
    struct vm_region_store *store,
    const struct vm_dynamic_backend *backend,
    void *context,
    uint16_t process_slot,
    endpoint_t caller_endpoint
);

bool vm_dynamic_clone_fork(
    struct vm_region_store *store,
    const struct vm_dynamic_backend *backend,
    void *context,
    uint16_t parent_slot,
    uint16_t child_slot,
    endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    enum vm_control_result *result_out
);

bool vm_dynamic_set_rlimit(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t rlim_as_bytes,
    uint64_t rlim_data_bytes
);

bool vm_dynamic_set_sandbox(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint32_t sandbox_flags,
    uint32_t sandbox_promises
);

bool vm_dynamic_cgroup_set_limit(
    struct vm_region_store *store,
    uint8_t cgroup_id,
    uint32_t memory_max_pages
);

bool vm_dynamic_cgroup_attach(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint8_t new_cgroup_id
);

bool vm_dynamic_cgroup_query(
    const struct vm_region_store *store,
    uint8_t cgroup_id,
    uint32_t *pages_used_out,
    uint32_t *pages_max_out,
    uint32_t *oom_kills_out
);

bool vm_dynamic_cgroup_reset(
    struct vm_region_store *store,
    uint8_t cgroup_id
);

bool vm_dynamic_cow_break(
    struct vm_region_store *store,
    const struct vm_dynamic_backend *backend,
    void *context,
    endpoint_t endpoint,
    uint16_t process_slot,
    uint64_t virtual_address
);

bool vm_dynamic_drop_clean_pcache(
    struct vm_region_store *store,
    const struct vm_dynamic_backend *backend,
    void *context
);

#endif
