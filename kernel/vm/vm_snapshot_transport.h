#ifndef MICROS_KERNEL_VM_SNAPSHOT_TRANSPORT_H
#define MICROS_KERNEL_VM_SNAPSHOT_TRANSPORT_H

#include "micros/vm_bootstrap.h"

struct vm_snapshot_plan {
    struct micros_vm_boot_header header;
    struct micros_vm_address_space spaces[MICROS_VM_MAX_STATIC_ADDRESS_SPACES];
    const struct micros_frame_allocator *allocator;
    const struct micros_frame_ownership *ownership;
    size_t vm_index;
};

struct vm_snapshot_destination {
    struct micros_process_handle process;
    uint64_t address;
};

typedef bool (*vm_snapshot_sink)(
    void *context,
    uint64_t offset,
    const uint8_t *bytes,
    size_t size
);

struct vm_snapshot_stream {
    const struct vm_snapshot_plan *plan;
    vm_snapshot_sink sink;
    void *sink_context;
    uint64_t digest;
    uint64_t offset;
    uint32_t mapping_count;
    uint16_t used;
    uint16_t space_index;
    uint8_t page[MICROS_FRAME_SIZE];
};

_Static_assert(
    sizeof(struct vm_snapshot_plan) + sizeof(struct vm_snapshot_stream) - MICROS_FRAME_SIZE
        + sizeof(struct vm_snapshot_destination) + sizeof(uint64_t) <= 576,
    "snapshot plan, stream metadata and destination binding must stay within 576 bytes"
);

bool vm_snapshot_stream_begin(
    struct vm_snapshot_stream *stream,
    const struct vm_snapshot_plan *plan,
    vm_snapshot_sink sink,
    void *context
);

bool vm_snapshot_stream_mapping(
    void *context,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
);

bool vm_snapshot_stream_finish(struct vm_snapshot_stream *stream, uint64_t *digest);

bool vm_snapshot_emit_plan(
    const struct vm_snapshot_plan *plan,
    vm_snapshot_sink sink,
    void *context,
    uint64_t *digest
);

bool vm_snapshot_write_and_compare(
    struct vm_snapshot_plan *plan,
    vm_snapshot_sink write,
    vm_snapshot_sink compare,
    void *context
);

#endif
