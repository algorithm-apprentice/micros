#include "kernel/vm/vm_snapshot_transport.h"
#include "kernel/memory/user_address_space_snapshot.h"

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
    for (size_t index = 0; index < plan->header.address_space_count; ++index) {
        const struct micros_vm_address_space *space = &plan->spaces[index];

        stream.space_index = (uint16_t)index;
        if (micros_user_address_space_snapshot_visit_prevalidated(
            (struct micros_process_handle){space->process_slot, space->process_generation},
            space->root_physical_address, space->mapping_count,
            vm_snapshot_stream_mapping, &stream
        ) != MICROS_USER_ADDRESS_SPACE_OK
            || stream.mapping_count != space->mapping_index + space->mapping_count) {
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
    plan->header.digest = 0;
    if (!vm_snapshot_emit_plan(plan, write, context, &digest)) {
        return false;
    }
    plan->header.digest = digest;
    return write(context, offsetof(struct micros_vm_boot_info, header.digest),
                 (const uint8_t *)&digest, sizeof(digest))
        && vm_snapshot_emit_plan(plan, compare, context, &digest)
        && digest == plan->header.digest;
}
