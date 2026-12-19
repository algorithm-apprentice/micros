#ifndef GRANT_H
#define GRANT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"

enum {
    GRANT_CAPACITY = 256,
    GRANT_SLOT_BITS = 8,
    GRANT_MASK_WORDS = GRANT_CAPACITY / 64,
};

#define GRANT_GENERATION_MAX UINT32_C(0x00ffffff)
#define GRANT_NONE UINT32_MAX
#define GRANT_PERMISSION_READ UINT32_C(0x00000001)
#define GRANT_PERMISSION_WRITE UINT32_C(0x00000002)
#define GRANT_PERMISSION_DEFINED_MASK \
    (GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE)

typedef uint32_t grant_t;

enum grant_slot_state {
    GRANT_SLOT_FREE = 0,
    GRANT_SLOT_ACTIVE,
    GRANT_SLOT_QUARANTINED,
};

enum micros_grant_error {
    GRANT_OK = 0,
    GRANT_ERROR_ARGUMENT,
    GRANT_ERROR_ALREADY_INITIALIZED,
    GRANT_ERROR_NOT_INITIALIZED,
    GRANT_ERROR_CAPACITY,
    GRANT_ERROR_STALE_GRANT,
    GRANT_ERROR_DEAD_ENDPOINT,
    GRANT_ERROR_UNAUTHORIZED,
    GRANT_ERROR_RANGE,
    GRANT_ERROR_STATE,
    GRANT_ERROR_FAULT,
    GRANT_ERROR_PHASE,
    GRANT_ERROR_INVARIANT,
};

struct grant_link {
    grant_t previous;
    grant_t next;
};

struct grant_endpoint_index {
    endpoint_t endpoint;
    grant_t head;
};

struct micros_grant_record {
    enum grant_slot_state state;
    uint32_t generation;
    grant_t free_next;
    struct grant_link grantor_link;
    struct grant_link grantee_link;
    struct micros_process_handle grantor;
    endpoint_t grantor_endpoint;
    endpoint_t grantee_endpoint;
    uintptr_t base;
    size_t length;
    uint32_t permissions;
};

struct micros_grant_registry {
    uint64_t initialization_magic;
    size_t active_count;
    grant_t free_head;
    struct micros_grant_record grants[GRANT_CAPACITY];
    struct grant_endpoint_index participants[PROCESS_CAPACITY];
};

struct grant_cancel_plan {
    bool active;
    uintptr_t registry_identity;
    endpoint_t endpoint;
    uint64_t selected_slots[GRANT_MASK_WORDS];
    uint32_t expected_generation[GRANT_CAPACITY];
};

_Static_assert(
    GRANT_CAPACITY == GRANT_MASK_WORDS * 64,
    "grant membership uses exact 64-bit slot mask words"
);
_Static_assert(
    (UINT32_C(1) << GRANT_SLOT_BITS) == GRANT_CAPACITY,
    "grant slot bits match capacity"
);
_Static_assert(
    ((GRANT_GENERATION_MAX << GRANT_SLOT_BITS)
        | (uint32_t)(GRANT_CAPACITY - 1)) == GRANT_NONE,
    "grant generation ceiling aligns with MICROS_GRANT_NONE"
);
_Static_assert(sizeof(struct micros_grant_record) <= 72, "grant record index storage is bounded");
_Static_assert(sizeof(struct grant_endpoint_index) <= 8, "grant endpoint roots are bounded");
_Static_assert(sizeof(struct micros_grant_registry) <= 19008, "grant registry index storage is bounded");
_Static_assert(sizeof(struct grant_cancel_plan) <= 1088, "grant cancellation storage is bounded");

enum micros_grant_error grant_pack(
    size_t slot,
    uint32_t generation,
    grant_t *grant
);

enum micros_grant_error grant_unpack(
    grant_t grant,
    size_t *slot,
    uint32_t *generation
);

enum micros_grant_error grant_registry_initialize(
    struct micros_grant_registry *registry
);

enum micros_grant_error grant_registry_validate(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
);

enum micros_grant_error micros_grant_create(
    struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    grant_t *grant
);

enum micros_grant_error grant_inspect(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    grant_t grant,
    struct micros_grant_record *record
);

enum micros_grant_error micros_grant_revoke(
    struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    grant_t grant
);

enum micros_grant_error grant_prepare_endpoint_cancel(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    struct grant_cancel_plan *plan
);

enum micros_grant_error grant_commit_endpoint_cancel(
    struct micros_grant_registry *registry,
    struct grant_cancel_plan *plan
);

#endif
