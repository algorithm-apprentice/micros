#include "kernel/vm/vm_snapshot.h"
#include "kernel/vm/vm_snapshot_transport.h"
#include "kernel/vm/vm_bootstrap_internal.h"
#include "kernel/boot/bootstrap_runtime_internal.h"
#include "lib/runtime/memory.h"
#include "lib/vm/vm_boot_internal.h"

#include "arch/riscv64/interrupt.h"
#include "micros/bootstrap_memory.h"
#include "micros/frame_ownership_runtime.h"

static bool binding_matches_manifest(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *binding
)
{
    micros_endpoint_t endpoint;

    return binding->manifest_index < manifest->header.entry_count
        && binding->service_id != 0U && binding->service_id <= MICROS_BOOTSTRAP_SERVICE_ID_LIMIT
        && manifest->entries[binding->manifest_index].service_id == binding->service_id
        && manifest->entries[binding->manifest_index].process_slot == binding->process.slot
        && micros_endpoint_pack(binding->process, &endpoint) == MICROS_ENDPOINT_OK
        && binding->endpoint == endpoint && binding->root != 0U;
}

static enum micros_bootstrap_error find_vm_binding(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    size_t *vm_index
)
{
    size_t selected = SIZE_MAX;
    uint64_t services = 0U;
    uint64_t processes = 0U;

    if (manifest == NULL || bindings == NULL || vm_index == NULL || binding_count == 0U
        || binding_count != manifest->header.entry_count
        || binding_count > MICROS_VM_MAX_STATIC_ADDRESS_SPACES) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    for (size_t index = 0U; index < binding_count; ++index) {
        const struct micros_bootstrap_binding *binding = &bindings[index];

        if (!binding_matches_manifest(manifest, binding)
            || (services & (UINT64_C(1) << binding->service_id)) != 0U
            || (processes & (UINT64_C(1) << binding->process.slot)) != 0U) {
            return MICROS_BOOTSTRAP_ERROR_INVARIANT;
        }
        services |= UINT64_C(1) << binding->service_id;
        processes |= UINT64_C(1) << binding->process.slot;
        if ((manifest->entries[binding->manifest_index].role_flags & MICROS_BOOTSTRAP_ROLE_VM) != 0U) {
            if (selected != SIZE_MAX) {
                return MICROS_BOOTSTRAP_ERROR_ROLE;
            }
            selected = index;
        }
    }
    if (selected == SIZE_MAX) {
        return MICROS_BOOTSTRAP_ERROR_ROLE;
    }
    *vm_index = selected;
    return MICROS_BOOTSTRAP_OK;
}

static bool count_mapping(
    void *context, uint64_t virtual_address, uint64_t physical_address, uint32_t permissions
)
{
    size_t *count = context;

    if (*count >= MICROS_VM_MAX_STATIC_MAPPINGS || virtual_address % MICROS_FRAME_SIZE != 0U
        || physical_address == 0U || physical_address % MICROS_FRAME_SIZE != 0U
        || permissions > UINT8_MAX) {
        return false;
    }
    ++*count;
    return true;
}

static enum micros_bootstrap_error capture_plan(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    struct vm_snapshot_plan *plan
)
{
    const struct micros_frame_allocator *allocator = micros_bootstrap_frame_allocator();
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    enum micros_bootstrap_error error;
    size_t mapping_count = 0U;

    if (plan == NULL || riscv_irq_is_enabled()) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    if (allocator == NULL || ownership == NULL || ownership->allocator != allocator
        || ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP
        || micros_frame_ownership_validate_active(ownership) != MICROS_FRAME_OWNERSHIP_OK) {
        return MICROS_BOOTSTRAP_ERROR_STATE;
    }
    (void)micros_runtime_memset(plan, 0, sizeof(*plan));
    error = find_vm_binding(manifest, bindings, binding_count, &plan->vm_index);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    plan->allocator = allocator;
    plan->ownership = ownership;
    for (size_t index = 0U; index < binding_count; ++index) {
        const struct micros_bootstrap_binding *binding = &bindings[index];
        size_t count = 0U;
        size_t observed = 0U;
        uint64_t root = 0U;

        if (micros_user_address_space_inventory(
            binding->process, count_mapping, &count, &root, &observed
        ) != MICROS_USER_ADDRESS_SPACE_OK || root != binding->root || count != observed
            || count == 0U || count > MICROS_VM_MAX_STATIC_MAPPINGS - mapping_count) {
            return MICROS_BOOTSTRAP_ERROR_INVARIANT;
        }
        plan->spaces[index].service_id = binding->service_id;
        plan->spaces[index].endpoint = binding->endpoint;
        plan->spaces[index].process_generation = binding->process.generation;
        plan->spaces[index].process_slot = binding->process.slot;
        plan->spaces[index].mapping_index = (uint32_t)mapping_count;
        plan->spaces[index].mapping_count = (uint16_t)count;
        plan->spaces[index].root_physical_address = root;
        mapping_count += count;
    }
    vm_boot_initialize_header(
        &plan->header, allocator, bindings[plan->vm_index].service_id,
        bindings[plan->vm_index].endpoint, binding_count, mapping_count
    );
    for (uint64_t index = 0U; index < ownership->managed_frame_count; ++index) {
        uint8_t state;

        if (vm_boot_authoritative_frame_state(
            allocator, ownership, bindings[plan->vm_index].process, index, &state
        ) != MICROS_VM_BOOT_OK || !vm_boot_count_frame_state(&plan->header, state)) {
            return MICROS_BOOTSTRAP_ERROR_INVARIANT;
        }
    }
    if (plan->header.vm_self_wired_frame_count != plan->spaces[plan->vm_index].mapping_count
        || plan->header.vm_self_wired_frame_count > mapping_count
        || plan->header.service_wired_frame_count
            != mapping_count - plan->header.vm_self_wired_frame_count) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    return MICROS_BOOTSTRAP_OK;
}

static bool destination_is_valid(const struct vm_snapshot_destination *destination)
{
    size_t offset = 0U;

    if (destination == NULL || destination->address % MICROS_VM_BOOT_INFO_ALIGNMENT != 0U
        || destination->address < MICROS_USER_VIRTUAL_BASE
        || destination->address > MICROS_USER_VIRTUAL_END - MICROS_VM_BOOT_INFO_SIZE) {
        return false;
    }
    while (offset < MICROS_VM_BOOT_INFO_SIZE) {
        uint64_t physical = 0U;
        uint32_t permissions = 0U;
        size_t contiguous = 0U;

        if (micros_user_address_space_translate(
            destination->process, destination->address + offset, &physical, &permissions, &contiguous
        ) != MICROS_USER_ADDRESS_SPACE_OK || physical == 0U || contiguous == 0U
            || (permissions & (MICROS_VM_PERMISSION_READ | MICROS_VM_PERMISSION_WRITE))
                != (MICROS_VM_PERMISSION_READ | MICROS_VM_PERMISSION_WRITE)) {
            return false;
        }
        offset += contiguous < MICROS_VM_BOOT_INFO_SIZE - offset
            ? contiguous : MICROS_VM_BOOT_INFO_SIZE - offset;
    }
    return true;
}

static bool write_chunk(void *context, uint64_t offset, const uint8_t *bytes, size_t size)
{
    const struct vm_snapshot_destination *destination = context;

    return offset <= MICROS_VM_BOOT_INFO_SIZE && size <= MICROS_VM_BOOT_INFO_SIZE - offset
        && bootstrap_preparation_write_user_range(
            destination->process, destination->address + offset, bytes, size
        );
}

static bool compare_chunk(void *context, uint64_t offset, const uint8_t *bytes, size_t size)
{
    const struct vm_snapshot_destination *destination = context;

    return offset <= MICROS_VM_BOOT_INFO_SIZE && size <= MICROS_VM_BOOT_INFO_SIZE - offset
        && bootstrap_preparation_user_range_matches(
            destination->process, destination->address + offset, bytes, size
        );
}

static bool summary_matches(
    const struct micros_vm_boot_header *header, const struct micros_vm_boot_summary *expected
)
{
    return header->version == expected->version
        && header->managed_range_count == expected->managed_range_count
        && header->address_space_count == expected->address_space_count
        && header->mapping_count == expected->mapping_count
        && header->managed_frame_count == expected->managed_frame_count
        && header->free_frame_count == expected->free_frame_count
        && header->vm_self_wired_frame_count == expected->vm_self_wired_frame_count;
}

static void publish_result(
    const struct vm_snapshot_plan *plan, struct micros_vm_snapshot_result *result
)
{
    struct micros_vm_snapshot_result candidate;

    (void)micros_runtime_memset(&candidate, 0, sizeof(candidate));
    vm_boot_publish_summary(&plan->header, plan->header.digest, &candidate.summary);
    candidate.vm_binding_index = (uint16_t)plan->vm_index;
    (void)micros_runtime_memcpy(result, &candidate, sizeof(candidate));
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
    error = find_vm_binding(manifest, bindings, binding_count, &plan.vm_index);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    if (image->image_id != manifest->entries[bindings[plan.vm_index].manifest_index].image_id
        || image->vm_boot_info_size != MICROS_VM_BOOT_INFO_SIZE
        || image->vm_boot_info_address == 0U
        || image->vm_boot_info_address % MICROS_VM_BOOT_INFO_ALIGNMENT != 0U) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    if (micros_user_address_space_prepare_wired_handoff() != MICROS_USER_ADDRESS_SPACE_OK) {
        return MICROS_BOOTSTRAP_ERROR_STATE;
    }
    error = capture_plan(manifest, bindings, binding_count, &plan);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    destination.process = bindings[plan.vm_index].process;
    destination.address = image->vm_boot_info_address;
    if (!destination_is_valid(&destination)
        || !vm_snapshot_write_and_compare(&plan, write_chunk, compare_chunk, &destination)) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    publish_result(&plan, result);
    return MICROS_BOOTSTRAP_OK;
}

enum micros_bootstrap_error micros_vm_snapshot_validate_current(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    uint64_t boot_info_address,
    const struct micros_vm_boot_summary *expected
)
{
    struct vm_snapshot_plan plan;
    struct vm_snapshot_destination destination;
    enum micros_bootstrap_error error;
    uint64_t digest;

    if (expected == NULL) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    error = capture_plan(manifest, bindings, binding_count, &plan);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    if (!summary_matches(&plan.header, expected)) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    plan.header.digest = expected->digest;
    destination.process = bindings[plan.vm_index].process;
    destination.address = boot_info_address;
    if (!destination_is_valid(&destination)
        || !vm_snapshot_emit_plan(&plan, compare_chunk, &destination, &digest)
        || digest != expected->digest) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    return MICROS_BOOTSTRAP_OK;
}
