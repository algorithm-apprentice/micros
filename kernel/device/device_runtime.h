#ifndef MICROS_KERNEL_DEVICE_RUNTIME_H
#define MICROS_KERNEL_DEVICE_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/device/device_core.h"

void micros_device_runtime_reset(void);

struct micros_device_core_state *micros_device_runtime_state(void);

const struct micros_device_detach_ops *micros_device_runtime_detach_ops(void);

void micros_device_runtime_detach_endpoint(micros_endpoint_t endpoint);

bool micros_device_runtime_classify_mmio_leaf(
    struct micros_process_handle process,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
);

bool micros_device_runtime_page_is_dma_pinned(
    struct micros_process_handle process,
    uint64_t virtual_address
);

#endif
