#include "kernel/vm/vm_snapshot_transport.h"
#include "kernel/memory/user_address_space_snapshot.h"
#include "kernel/vm/vm_bootstrap_internal.h"
#include "lib/runtime/memory.h"
#include "lib/vm/vm_boot_internal.h"

#include <stddef.h>

static bool flush_page(struct vm_snapshot_stream *stream)
{
    if (stream->used == 0) {
        return true;
    }
    if (!stream->sink(stream->sink_context, stream->offset, stream->page, stream->used)) {
        return false;
    }
    stream->offset += stream->used;
    stream->used = 0;
    return true;
}

static bool append_bytes(
    struct vm_snapshot_stream *stream, const void *storage, size_t size, bool hash
)
{
    const uint8_t *bytes = storage;

    if (stream->offset > MICROS_VM_BOOT_INFO_SIZE
        || stream->used > MICROS_VM_BOOT_INFO_SIZE - stream->offset
        || size > MICROS_VM_BOOT_INFO_SIZE - stream->offset - stream->used) {
        return false;
    }
    while (size != 0) {
        size_t room = MICROS_FRAME_SIZE - stream->used;
        size_t chunk = size < room ? size : room;

        (void)micros_runtime_memcpy(&stream->page[stream->used], bytes, chunk);
        if (hash) {
            stream->digest = vm_boot_digest_bytes(stream->digest, bytes, chunk);
        }
        stream->used = (uint16_t)(stream->used + chunk);
        bytes += chunk;
        size -= chunk;
        if (stream->used == MICROS_FRAME_SIZE && !flush_page(stream)) {
            return false;
        }
    }
    return true;
}

static bool append_zeros(struct vm_snapshot_stream *stream, size_t size)
{
    if (stream->offset > MICROS_VM_BOOT_INFO_SIZE
        || stream->used > MICROS_VM_BOOT_INFO_SIZE - stream->offset
        || size > MICROS_VM_BOOT_INFO_SIZE - stream->offset - stream->used) {
        return false;
    }
    while (size != 0) {
        size_t room = MICROS_FRAME_SIZE - stream->used;
        size_t chunk = size < room ? size : room;

        (void)micros_runtime_memset(&stream->page[stream->used], 0, chunk);
        stream->digest = vm_boot_digest_bytes(stream->digest, &stream->page[stream->used], chunk);
        stream->used = (uint16_t)(stream->used + chunk);
        size -= chunk;
        if (stream->used == MICROS_FRAME_SIZE && !flush_page(stream)) {
            return false;
        }
    }
    return true;
}

static bool append_header(struct vm_snapshot_stream *stream)
{
    const struct micros_vm_boot_header *header = &stream->plan->header;
    const size_t offset = offsetof(struct micros_vm_boot_header, digest);
    const uint64_t zero = 0;

    if (!append_bytes(stream, header, offset, true)
        || !append_bytes(stream, &header->digest, sizeof(header->digest), false)) {
        return false;
    }
    stream->digest = vm_boot_digest_bytes(stream->digest, (const uint8_t *)&zero, sizeof(zero));
    return append_bytes(stream, (const uint8_t *)header + offset + sizeof(header->digest),
                        sizeof(*header) - offset - sizeof(header->digest), true);
}

static bool append_ranges(struct vm_snapshot_stream *stream)
{
    const struct micros_frame_allocator *allocator = stream->plan->allocator;

    for (size_t index = 0; index < allocator->memory_range_count; ++index) {
        const struct micros_vm_physical_range range = {
            allocator->memory_ranges[index].base, allocator->memory_ranges[index].size,
        };

        if (!append_bytes(stream, &range, sizeof(range), true)) {
            return false;
        }
    }
    if (!append_zeros(stream, (MICROS_VM_MAX_MEMORY_RANGES - allocator->memory_range_count)
                      * sizeof(struct micros_vm_physical_range))) {
        return false;
    }
    for (size_t index = 0; index < allocator->reserved_range_count; ++index) {
        const struct micros_vm_physical_range range = {
            allocator->reserved_ranges[index].base, allocator->reserved_ranges[index].size,
        };

        if (!append_bytes(stream, &range, sizeof(range), true)) {
            return false;
        }
    }
    if (!append_zeros(stream, (MICROS_VM_MAX_RESERVED_RANGES - allocator->reserved_range_count)
                      * sizeof(struct micros_vm_physical_range))) {
        return false;
    }
    for (size_t index = 0; index < allocator->managed_range_count; ++index) {
        const struct micros_vm_managed_range range = {
            allocator->managed_ranges[index].base, allocator->managed_ranges[index].frame_count,
            allocator->managed_ranges[index].bitmap_offset,
        };

        if (!append_bytes(stream, &range, sizeof(range), true)) {
            return false;
        }
    }
    return append_zeros(stream, (MICROS_VM_MAX_MANAGED_RANGES - allocator->managed_range_count)
                         * sizeof(struct micros_vm_managed_range));
}

bool vm_snapshot_stream_begin(
    struct vm_snapshot_stream *stream,
    const struct vm_snapshot_plan *plan,
    vm_snapshot_sink sink,
    void *context
)
{
    if (stream == NULL || plan == NULL || sink == NULL || plan->allocator == NULL || plan->ownership == NULL
        || plan->header.address_space_count == 0
        || plan->header.address_space_count > MICROS_VM_MAX_STATIC_ADDRESS_SPACES
        || plan->vm_index >= plan->header.address_space_count
        || plan->header.mapping_count == 0 || plan->header.mapping_count > MICROS_VM_MAX_STATIC_MAPPINGS
        || plan->header.managed_frame_count == 0
        || plan->header.managed_frame_count > MICROS_VM_MAX_MANAGED_FRAMES
        || plan->allocator->memory_range_count > MICROS_VM_MAX_MEMORY_RANGES
        || plan->allocator->reserved_range_count > MICROS_VM_MAX_RESERVED_RANGES
        || plan->allocator->managed_range_count > MICROS_VM_MAX_MANAGED_RANGES
        || plan->header.memory_range_count != plan->allocator->memory_range_count
        || plan->header.reserved_range_count != plan->allocator->reserved_range_count
        || plan->header.managed_range_count != plan->allocator->managed_range_count
        || plan->header.managed_frame_count != plan->allocator->managed_frame_count
        || plan->header.managed_frame_count != plan->ownership->managed_frame_count) {
        return false;
    }
    stream->plan = plan;
    stream->sink = sink;
    stream->sink_context = context;
    stream->digest = VM_BOOT_DIGEST_INITIAL;
    stream->offset = 0;
    stream->mapping_count = 0;
    stream->used = 0;
    stream->space_index = 0;
    return append_header(stream) && append_ranges(stream)
        && append_bytes(stream, plan->spaces,
                        plan->header.address_space_count * sizeof(plan->spaces[0]), true)
        && append_zeros(stream, (MICROS_VM_MAX_STATIC_ADDRESS_SPACES - plan->header.address_space_count)
                        * sizeof(plan->spaces[0]));
}

bool vm_snapshot_stream_mapping(
    void *context,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
)
{
    struct vm_snapshot_stream *stream = context;
    const struct micros_vm_address_space *space;
    struct micros_vm_mapping mapping;

    if (stream == NULL || stream->space_index >= stream->plan->header.address_space_count) {
        return false;
    }
    space = &stream->plan->spaces[stream->space_index];
    if (stream->mapping_count >= stream->plan->header.mapping_count
        || stream->mapping_count < space->mapping_index
        || stream->mapping_count - space->mapping_index >= space->mapping_count
        || virtual_address < MICROS_USER_VIRTUAL_BASE || virtual_address >= MICROS_USER_VIRTUAL_END
        || virtual_address % MICROS_FRAME_SIZE != 0 || physical_address == 0
        || physical_address % MICROS_FRAME_SIZE != 0
        || permissions == 0
        || ((permissions & MICROS_VM_PERMISSION_WRITE) != 0
            && (permissions & MICROS_VM_PERMISSION_READ) == 0)
        || (permissions & ~(MICROS_VM_PERMISSION_READ | MICROS_VM_PERMISSION_WRITE | MICROS_VM_PERMISSION_EXECUTE)) != 0
        || (permissions & (MICROS_VM_PERMISSION_WRITE | MICROS_VM_PERMISSION_EXECUTE))
            == (MICROS_VM_PERMISSION_WRITE | MICROS_VM_PERMISSION_EXECUTE)) {
        return false;
    }
    mapping = (struct micros_vm_mapping){
        .process_generation = space->process_generation,
        .process_slot = space->process_slot,
        .permissions = (uint8_t)permissions,
        .role = stream->space_index == stream->plan->vm_index
            ? MICROS_VM_MAPPING_SELF_WIRED : MICROS_VM_MAPPING_SERVICE_WIRED,
        .virtual_address = virtual_address,
        .physical_address = physical_address,
    };
    if (!append_bytes(stream, &mapping, sizeof(mapping), true)) {
        return false;
    }
    ++stream->mapping_count;
    return true;
}

static bool append_frames(struct vm_snapshot_stream *stream)
{
    const struct vm_snapshot_plan *plan = stream->plan;
    const struct micros_vm_address_space *vm = &plan->spaces[plan->vm_index];
    const struct micros_process_handle process = {vm->process_slot, vm->process_generation};
    uint64_t index = 0;

    while (index < plan->header.managed_frame_count) {
        size_t chunk = MICROS_FRAME_SIZE - stream->used;

        if (chunk > plan->header.managed_frame_count - index) {
            chunk = (size_t)(plan->header.managed_frame_count - index);
        }
        for (size_t byte = 0; byte < chunk; ++byte) {
            if (vm_boot_authoritative_frame_state(
                plan->allocator, plan->ownership, process, index + byte, &stream->page[stream->used + byte]
            ) != MICROS_VM_BOOT_OK) {
                return false;
            }
        }
        stream->digest = vm_boot_digest_bytes(stream->digest, &stream->page[stream->used], chunk);
        stream->used = (uint16_t)(stream->used + chunk);
        index += chunk;
        if (stream->used == MICROS_FRAME_SIZE && !flush_page(stream)) {
            return false;
        }
    }
    return append_zeros(stream, (size_t)(MICROS_VM_MAX_MANAGED_FRAMES - plan->header.managed_frame_count));
}

bool vm_snapshot_stream_finish(struct vm_snapshot_stream *stream, uint64_t *digest)
{
    if (stream == NULL || digest == NULL || stream->mapping_count != stream->plan->header.mapping_count
        || stream->offset + stream->used != offsetof(struct micros_vm_boot_info, mappings)
            + stream->mapping_count * sizeof(struct micros_vm_mapping)
        || !append_zeros(stream, (MICROS_VM_MAX_STATIC_MAPPINGS - stream->mapping_count)
                         * sizeof(struct micros_vm_mapping))
        || !append_frames(stream) || !flush_page(stream) || stream->offset != MICROS_VM_BOOT_INFO_SIZE) {
        return false;
    }
    *digest = stream->digest;
    return true;
}

bool vm_snapshot_emit_plan(
    const struct vm_snapshot_plan *plan,
    vm_snapshot_sink sink,
    void *context,
    uint64_t *digest
)
{
    struct vm_snapshot_stream stream;

    if (!vm_snapshot_stream_begin(&stream, plan, sink, context)) {
        return false;
    }
    for (size_t index = 0U; index < plan->header.address_space_count; ++index) {
        const struct micros_vm_address_space *space = &plan->spaces[index];

        stream.space_index = (uint16_t)index;
        if (
            micros_user_address_space_snapshot_visit_prevalidated(
                (struct micros_process_handle){space->process_slot, space->process_generation},
                space->root_physical_address, space->mapping_count,
                vm_snapshot_stream_mapping, &stream
            ) != MICROS_USER_ADDRESS_SPACE_OK
            || stream.mapping_count != space->mapping_index + space->mapping_count
        ) {
            return false;
        }
    }
    return vm_snapshot_stream_finish(&stream, digest);
}

bool vm_snapshot_write_and_compare(
    struct vm_snapshot_plan *plan,
    vm_snapshot_sink write,
    vm_snapshot_sink compare,
    void *context
)
{
    uint64_t digest;

    if (plan == NULL || write == NULL || compare == NULL) {
        return false;
    }
    plan->header.digest = 0U;
    if (!vm_snapshot_emit_plan(plan, write, context, &digest)) {
        return false;
    }
    plan->header.digest = digest;
    return write(
            context,
            offsetof(struct micros_vm_boot_info, header.digest),
            (const uint8_t *)&digest,
            sizeof(digest)
        )
        && vm_snapshot_emit_plan(plan, compare, context, &digest)
        && digest == plan->header.digest;
}
