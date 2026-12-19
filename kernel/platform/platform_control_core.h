#ifndef KERNEL_PLATFORM_PLATFORM_CONTROL_CORE_H
#define KERNEL_PLATFORM_PLATFORM_CONTROL_CORE_H

#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/platform_control.h"
#include "micros/platform_info.h"
#include "micros/syscall_abi.h"

enum syscall_abi_result platform_control_authorize(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process
);

enum syscall_abi_result platform_control_fill_snapshot(
    const struct platform_info *platform,
    uint64_t boot_hart_id,
    uint32_t online_harts,
    struct platform_snapshot *out
);

#endif
