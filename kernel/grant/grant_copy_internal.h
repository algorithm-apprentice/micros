#ifndef KERNEL_GRANT_COPY_INTERNAL_H
#define KERNEL_GRANT_COPY_INTERNAL_H

#include "micros/grant_copy.h"

struct tty_device_authority;

enum grant_error grant_copy_plan_range(
    struct process_handle process,
    uintptr_t address,
    size_t length,
    uint32_t required_permission,
    const struct tty_device_authority *device_authority,
    struct grant_copy_range_plan *plan
);

bool grant_copy_try_bkl_free(
    const struct grant_registry *grant_registry,
    const struct endpoint_registry *endpoint_registry,
    const struct kernel_objects *objects,
    struct thread_handle caller_thread,
    struct process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length,
    uint32_t required_permission,
    enum grant_error *error_out
);

bool grant_validate_range_try_bkl_free(
    const struct grant_registry *grant_registry,
    const struct endpoint_registry *endpoint_registry,
    const struct kernel_objects *objects,
    struct thread_handle caller_thread,
    struct process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission,
    enum grant_error *error_out
);

#endif
