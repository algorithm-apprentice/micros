#ifndef KERNEL_GRANT_INTERNAL_H
#define KERNEL_GRANT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

#include "micros/grant.h"

struct grant_create_plan {
    bool active;
    size_t slot;
    grant_t grant;
    grant_t free_next;
    struct micros_grant_record record;
};

_Static_assert(sizeof(struct grant_create_plan) <= 128, "grant create planning is bounded");

enum micros_grant_error grant_preflight_context(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
);

enum micros_grant_error grant_prepare_create(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    struct grant_create_plan *plan
);

void grant_commit_create_prevalidated(
    struct micros_grant_registry *registry,
    struct grant_create_plan *plan,
    grant_t *grant
);

#endif
