#ifndef MICROS_KERNEL_GRANT_COPY_INTERNAL_H
#define MICROS_KERNEL_GRANT_COPY_INTERNAL_H

#include "micros/grant_copy.h"

struct micros_tty_device_authority;

enum micros_grant_error grant_copy_plan_range(
    struct micros_process_handle process,
    uintptr_t address,
    size_t length,
    uint32_t required_permission,
    const struct micros_tty_device_authority *device_authority,
    struct micros_grant_copy_range_plan *plan
);

bool micros_grant_copy_try_bkl_free(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle caller_thread,
    struct micros_process_handle grantee,
    micros_endpoint_t grantor_endpoint,
    micros_grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length,
    uint32_t required_permission,
    enum micros_grant_error *error_out
);

bool micros_grant_validate_range_try_bkl_free(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle caller_thread,
    struct micros_process_handle grantee,
    micros_endpoint_t grantor_endpoint,
    micros_grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission,
    enum micros_grant_error *error_out
);

#endif
