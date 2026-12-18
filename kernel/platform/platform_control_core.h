#ifndef MICROS_KERNEL_PLATFORM_PLATFORM_CONTROL_CORE_H
#define MICROS_KERNEL_PLATFORM_PLATFORM_CONTROL_CORE_H

#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/platform_control.h"
#include "micros/platform_info.h"
#include "micros/syscall_abi.h"

enum micros_syscall_abi_result micros_platform_control_authorize(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process
);

enum micros_syscall_abi_result micros_platform_control_fill_snapshot(
    const struct micros_platform_info *platform,
    uint64_t boot_hart_id,
    uint32_t online_harts,
    struct micros_platform_snapshot *out
);

#endif
