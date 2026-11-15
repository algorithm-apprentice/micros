#ifndef MICROS_KERNEL_VM_SNAPSHOT_INTERNAL_H
#define MICROS_KERNEL_VM_SNAPSHOT_INTERNAL_H

#include <stdbool.h>

#include "kernel/vm/vm_snapshot.h"
#include "kernel/vm/vm_snapshot_transport.h"

bool micros_vm_snapshot_binding_matches_manifest(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *binding
);

enum micros_bootstrap_error vm_snapshot_find_vm(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    size_t *vm_index
);

enum micros_bootstrap_error vm_snapshot_capture_plan(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    struct vm_snapshot_plan *plan
);

bool vm_snapshot_destination_is_valid(const struct vm_snapshot_destination *destination);

bool vm_snapshot_compare_chunk(void *context, uint64_t offset, const uint8_t *bytes, size_t size);

bool vm_snapshot_compare_plan(
    const struct vm_snapshot_plan *plan,
    const struct vm_snapshot_destination *destination,
    uint64_t *digest
);

#endif
