#ifndef MICROS_KERNEL_GRANT_EXT_H
#define MICROS_KERNEL_GRANT_EXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/grant_copy.h"
#include "micros/grant_ext.h"
#include "micros/kernel_objects.h"

#define MICROS_GRANT_EXT_FREE_NONE UINT16_C(0)

struct micros_grant_ext_slot {
    uint8_t state;
    uint8_t kind;
    uint16_t free_next;
    uint32_t generation;
    uint32_t permissions;
    uint32_t flags;
    struct micros_process_handle grantor;
    micros_endpoint_t grantor_endpoint;
    micros_endpoint_t grantee_endpoint;
    micros_endpoint_t target_endpoint;
    uint32_t reserved;
    uint64_t parent_grant;
    uint64_t base_or_offset;
    uint64_t length;
};

struct micros_grant_ext_registry {
    uint64_t magic;
    uint32_t active_count;
    uint16_t free_head;
    uint16_t reserved;
    uint64_t active_mask;
    uint64_t endpoint_slots[MICROS_PROCESS_CAPACITY];
    struct micros_grant_ext_slot slots[MICROS_GRANT_EXT_CAPACITY];
};

struct micros_grant_ext_resolution {
    struct micros_grant_copy_authority authority;
    uint8_t ext_chain_slots[MICROS_GRANT_EXT_MAX_DEPTH + 1U];
    uint8_t ext_chain_len;
    bool try_enabled;
};

typedef enum micros_grant_error (*micros_grant_ext_copy_fn)(
    void *context,
    const struct micros_grant_copy_authority *authority,
    uintptr_t local_address,
    bool *remote_fault_out
);

enum micros_grant_error micros_grant_ext_pack(
    size_t slot,
    uint32_t generation,
    micros_grant_ext_t *grant_out
);

bool micros_grant_ext_is_ext(uint64_t token);

enum micros_grant_error micros_grant_ext_unpack(
    micros_grant_ext_t token,
    size_t *slot_out,
    uint32_t *generation_out
);

void micros_grant_ext_registry_initialize(
    struct micros_grant_ext_registry *ext_reg
);

bool micros_grant_ext_registry_validate(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
);

struct micros_grant_ext_create_plan {
    bool active;
    size_t slot_idx;
    uint32_t generation;
    struct micros_process_handle caller_process;
    micros_endpoint_t caller_endpoint;
    struct micros_process_handle owner_process;
    struct micros_grant_ext_create desc;
};

enum micros_grant_error micros_grant_ext_prepare_create(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    const struct micros_grant_ext_create *desc,
    struct micros_grant_ext_create_plan *plan_out
);

void micros_grant_ext_commit_create_prevalidated(
    struct micros_grant_ext_registry *ext_reg,
    struct micros_grant_ext_create_plan *plan,
    micros_grant_ext_t *grant_out
);

enum micros_grant_error micros_grant_ext_create(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    const struct micros_grant_ext_create *desc,
    micros_grant_ext_t *grant_out
);

enum micros_grant_error micros_grant_ext_revoke(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_grant_ext_t grant,
    bool *faulted_out
);

enum micros_grant_error micros_grant_ext_inspect(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_grant_ext_t grant,
    struct micros_grant_ext_info *info_out
);

enum micros_grant_error micros_grant_ext_resolve_copy_authority(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    micros_endpoint_t remote_endpoint,
    uint64_t grant_token,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permission,
    struct micros_grant_ext_resolution *resolution_out
);

void micros_grant_ext_mark_faulted(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_ext_resolution *resolution,
    bool copy_try_flag
);

enum micros_grant_error micros_grant_ext_validate_range(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    micros_endpoint_t remote_endpoint,
    uint64_t grant_token,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permissions
);

enum micros_grant_error micros_grant_ext_vsafecopy(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    struct micros_grant_vec_entry *entries,
    size_t count,
    micros_grant_ext_copy_fn copy_fn,
    void *copy_context,
    size_t *completed_out
);

bool micros_grant_ext_close_endpoint(
    struct micros_grant_ext_registry *ext_reg,
    micros_endpoint_t closing_endpoint
);

#endif
