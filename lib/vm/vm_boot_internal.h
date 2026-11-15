#ifndef MICROS_LIB_VM_BOOT_INTERNAL_H
#define MICROS_LIB_VM_BOOT_INTERNAL_H

#include <stdbool.h>
#include "micros/vm_bootstrap.h"

#define VM_BOOT_DIGEST_INITIAL UINT64_C(14695981039346656037)

uint64_t vm_boot_digest_bytes(uint64_t digest, const uint8_t *bytes, size_t size);

void vm_boot_publish_summary(
    const struct micros_vm_boot_header *header,
    uint64_t digest,
    struct micros_vm_boot_summary *summary
);

bool vm_boot_header_is_valid(const struct micros_vm_boot_info *info);

/* The caller has already admitted the immutable active geometry. */
bool vm_boot_physical_to_frame_index(
    const struct micros_vm_boot_info *info,
    uint64_t physical_address,
    uint64_t *frame_index
);

#endif
