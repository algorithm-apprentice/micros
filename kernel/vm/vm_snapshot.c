#include "kernel/vm/vm_snapshot_internal.h"
#include "kernel/boot/bootstrap_runtime_internal.h"
#include "lib/runtime/memory.h"
#include "lib/vm/vm_boot_internal.h"

#include "arch/riscv64/interrupt.h"
#include "micros/frame_ownership_runtime.h"

static void clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

static void copy_bytes(void *destination, const void *source, size_t size)
{
    (void)micros_runtime_memcpy(destination, source, size);
}

static bool write_chunk(void *context, uint64_t offset, const uint8_t *bytes, size_t size)
{
    const struct vm_snapshot_destination *destination = context;

    return offset <= MICROS_VM_BOOT_INFO_SIZE && size <= MICROS_VM_BOOT_INFO_SIZE - offset
        && bootstrap_preparation_write_user_range(
            destination->process, destination->address + offset, bytes, size
        );
}

static void publish_result(const struct vm_snapshot_plan *plan, struct micros_vm_snapshot_result *result)
{
    struct micros_vm_snapshot_result candidate;

    clear_bytes(&candidate, sizeof(candidate));
    vm_boot_publish_summary(&plan->header, plan->header.digest, &candidate.summary);
    candidate.vm_binding_index = (uint16_t)plan->vm_index;
    copy_bytes(result, &candidate, sizeof(candidate));
}

enum micros_bootstrap_error micros_vm_snapshot_prepare(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    const struct micros_bootstrap_image *image,
    struct micros_vm_snapshot_result *result
)
{
    struct vm_snapshot_plan plan;
    struct vm_snapshot_destination destination;
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    enum micros_bootstrap_error error;

    if (image == NULL || result == NULL || riscv_irq_is_enabled()) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    if (ownership == NULL || ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return MICROS_BOOTSTRAP_ERROR_STATE;
    }
    error = vm_snapshot_find_vm(manifest, bindings, binding_count, &plan.vm_index);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    if (image->image_id != manifest->entries[bindings[plan.vm_index].manifest_index].image_id
        || image->vm_boot_info_size != MICROS_VM_BOOT_INFO_SIZE
        || image->vm_boot_info_address == 0
        || image->vm_boot_info_address % MICROS_VM_BOOT_INFO_ALIGNMENT != 0) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    if (micros_user_address_space_prepare_wired_handoff() != MICROS_USER_ADDRESS_SPACE_OK) {
        return MICROS_BOOTSTRAP_ERROR_STATE;
    }
    error = vm_snapshot_capture_plan(manifest, bindings, binding_count, &plan);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    destination = (struct vm_snapshot_destination){
        bindings[plan.vm_index].process, image->vm_boot_info_address,
    };
    if (!vm_snapshot_destination_is_valid(&destination)
        || !vm_snapshot_write_and_compare(&plan, write_chunk, vm_snapshot_compare_chunk, &destination)) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    publish_result(&plan, result);
    return MICROS_BOOTSTRAP_OK;
}
