#ifndef KERNEL_GRANT_EXT_H
#define KERNEL_GRANT_EXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/grant_copy.h"
#include "micros/grant_ext.h"
#include "micros/kernel_objects.h"

#define GRANT_EXT_FREE_NONE UINT16_C(0)

struct grant_ext_slot {
    uint8_t state;
    uint8_t kind;
    uint16_t free_next;
    uint32_t generation;
    uint32_t permissions;
    uint32_t flags;
    struct micros_process_handle grantor;
    endpoint_t grantor_endpoint;
    endpoint_t grantee_endpoint;
    endpoint_t target_endpoint;
    uint32_t reserved;
    uint64_t parent_grant;
    uint64_t base_or_offset;
    uint64_t length;
};

struct grant_ext_registry {
    uint64_t magic;
    uint32_t active_count;
    uint16_t free_head;
    uint16_t reserved;
    uint64_t active_mask;
    uint64_t endpoint_slots[PROCESS_CAPACITY];
    struct grant_ext_slot slots[GRANT_EXT_CAPACITY];
};

struct grant_ext_resolution {
    struct grant_copy_authority authority;
    uint8_t ext_chain_slots[GRANT_EXT_MAX_DEPTH + 1U];
    uint8_t ext_chain_len;
    bool try_enabled;
};

typedef enum micros_grant_error (*grant_ext_copy_fn)(
    void *context,
    const struct grant_copy_authority *authority,
    uintptr_t local_address,
    bool *remote_fault_out
);

enum micros_grant_error grant_ext_pack(
    size_t slot,
    uint32_t generation,
    grant_ext_t *grant_out
);

bool grant_ext_is_ext(uint64_t token);

enum micros_grant_error grant_ext_unpack(
    grant_ext_t token,
    size_t *slot_out,
    uint32_t *generation_out
);

void grant_ext_registry_initialize(
    struct grant_ext_registry *ext_reg
);

bool grant_ext_registry_validate(
    const struct grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
);

struct grant_ext_create_plan {
    bool active;
    size_t slot_idx;
    uint32_t generation;
    struct micros_process_handle caller_process;
    endpoint_t caller_endpoint;
    struct micros_process_handle owner_process;
    struct grant_ext_create desc;
};

enum micros_grant_error grant_ext_prepare_create(
    const struct grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    const struct grant_ext_create *desc,
    struct grant_ext_create_plan *plan_out
);

void grant_ext_commit_create_prevalidated(
    struct grant_ext_registry *ext_reg,
    struct grant_ext_create_plan *plan,
    grant_ext_t *grant_out
);

enum micros_grant_error grant_ext_create(
    struct grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    const struct grant_ext_create *desc,
    grant_ext_t *grant_out
);

enum micros_grant_error grant_ext_revoke(
    struct grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    grant_ext_t grant,
    bool *faulted_out
);

enum micros_grant_error grant_ext_inspect(
    const struct grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    grant_ext_t grant,
    struct grant_ext_info *info_out
);

enum micros_grant_error grant_ext_resolve_copy_authority(
    const struct grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    endpoint_t remote_endpoint,
    uint64_t grant_token,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permission,
    struct grant_ext_resolution *resolution_out
);

void grant_ext_mark_faulted(
    struct grant_ext_registry *ext_reg,
    const struct grant_ext_resolution *resolution,
    bool copy_try_flag
);

enum micros_grant_error grant_ext_validate_range(
    const struct grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    endpoint_t remote_endpoint,
    uint64_t grant_token,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permissions
);

enum micros_grant_error grant_ext_vsafecopy(
    struct grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    struct grant_vec_entry *entries,
    size_t count,
    grant_ext_copy_fn copy_fn,
    void *copy_context,
    size_t *completed_out
);

bool grant_ext_close_endpoint(
    struct grant_ext_registry *ext_reg,
    endpoint_t closing_endpoint
);

#endif
