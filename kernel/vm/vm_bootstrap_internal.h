#ifndef MICROS_KERNEL_VM_BOOTSTRAP_INTERNAL_H
#define MICROS_KERNEL_VM_BOOTSTRAP_INTERNAL_H

#include "micros/vm_bootstrap.h"

void vm_boot_initialize_header(
    struct micros_vm_boot_header *header,
    const struct micros_frame_allocator *allocator,
    uint32_t vm_service_id,
    uint32_t vm_endpoint,
    size_t address_space_count,
    size_t mapping_count
);

enum micros_vm_boot_error vm_boot_authoritative_frame_state(
    const struct micros_frame_allocator *allocator,
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle vm_process,
    uint64_t frame_index,
    uint8_t *state
);

bool vm_boot_count_frame_state(struct micros_vm_boot_header *header, uint8_t state);

#endif
