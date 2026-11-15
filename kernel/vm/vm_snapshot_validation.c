#include "kernel/vm/vm_snapshot_internal.h"
#include "kernel/vm/vm_bootstrap_internal.h"
#include "kernel/boot/bootstrap_runtime_internal.h"
#include "lib/runtime/memory.h"

#include "arch/riscv64/interrupt.h"
#include "micros/bootstrap_memory.h"
#include "micros/frame_ownership_runtime.h"

bool micros_vm_snapshot_binding_matches_manifest(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *binding
)
{
    micros_endpoint_t endpoint;

    return binding->manifest_index < manifest->header.entry_count
        && binding->service_id != 0 && binding->service_id <= MICROS_BOOTSTRAP_SERVICE_ID_LIMIT
        && manifest->entries[binding->manifest_index].service_id == binding->service_id
        && manifest->entries[binding->manifest_index].process_slot == binding->process.slot
        && micros_endpoint_pack(binding->process, &endpoint) == MICROS_ENDPOINT_OK
        && binding->endpoint == endpoint && binding->root != 0;
}

enum micros_bootstrap_error vm_snapshot_find_vm(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    size_t *vm_index
)
{
    size_t selected = SIZE_MAX;
    uint64_t services = 0, processes = 0;

    if (manifest == NULL || bindings == NULL || vm_index == NULL || binding_count == 0
        || binding_count != manifest->header.entry_count || binding_count > MICROS_VM_MAX_STATIC_ADDRESS_SPACES) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    for (size_t index = 0; index < binding_count; ++index) {
        const struct micros_bootstrap_binding *binding = &bindings[index];

        if (!micros_vm_snapshot_binding_matches_manifest(manifest, binding)
            || (services & (UINT64_C(1) << binding->service_id)) != 0
            || (processes & (UINT64_C(1) << binding->process.slot)) != 0) {
            return MICROS_BOOTSTRAP_ERROR_INVARIANT;
        }
        services |= UINT64_C(1) << binding->service_id;
        processes |= UINT64_C(1) << binding->process.slot;
        if ((manifest->entries[binding->manifest_index].role_flags & MICROS_BOOTSTRAP_ROLE_VM) != 0) {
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

static bool count_mapping(void *context, uint64_t virtual_address, uint64_t physical_address, uint32_t permissions)
{
    size_t *count = context;

    if (*count >= MICROS_VM_MAX_STATIC_MAPPINGS || virtual_address % MICROS_FRAME_SIZE != 0
        || physical_address == 0 || physical_address % MICROS_FRAME_SIZE != 0 || permissions > UINT8_MAX) {
        return false;
    }
    ++*count;
    return true;
}

enum micros_bootstrap_error vm_snapshot_capture_plan(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    struct vm_snapshot_plan *plan
)
{
    const struct micros_frame_allocator *allocator = micros_bootstrap_frame_allocator();
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    enum micros_bootstrap_error error;
    size_t mapping_count = 0;

    if (plan == NULL || riscv_irq_is_enabled()) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    if (allocator == NULL || ownership == NULL || ownership->allocator != allocator
        || ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP
        || micros_frame_ownership_validate_active(ownership) != MICROS_FRAME_OWNERSHIP_OK) {
        return MICROS_BOOTSTRAP_ERROR_STATE;
    }
    (void)micros_runtime_memset(plan, 0, sizeof(*plan));
    error = vm_snapshot_find_vm(manifest, bindings, binding_count, &plan->vm_index);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    plan->allocator = allocator;
    plan->ownership = ownership;
    for (size_t index = 0; index < binding_count; ++index) {
        const struct micros_bootstrap_binding *binding = &bindings[index];
        size_t count = 0, observed = 0;
        uint64_t root = 0;

        if (micros_user_address_space_inventory(
            binding->process, count_mapping, &count, &root, &observed
        ) != MICROS_USER_ADDRESS_SPACE_OK || root != binding->root || count != observed
            || count == 0 || count > MICROS_VM_MAX_STATIC_MAPPINGS - mapping_count) {
            return MICROS_BOOTSTRAP_ERROR_INVARIANT;
        }
        plan->spaces[index] = (struct micros_vm_address_space){
            .service_id = binding->service_id, .endpoint = binding->endpoint,
            .process_generation = binding->process.generation, .process_slot = binding->process.slot,
            .mapping_index = (uint32_t)mapping_count, .mapping_count = (uint16_t)count,
            .root_physical_address = root,
        };
        mapping_count += count;
    }
    vm_boot_initialize_header(
        &plan->header, allocator, bindings[plan->vm_index].service_id,
        bindings[plan->vm_index].endpoint, binding_count, mapping_count
    );
    for (uint64_t index = 0; index < ownership->managed_frame_count; ++index) {
        uint8_t state;

        if (vm_boot_authoritative_frame_state(
            allocator, ownership, bindings[plan->vm_index].process, index, &state
        ) != MICROS_VM_BOOT_OK || !vm_boot_count_frame_state(&plan->header, state)) {
            return MICROS_BOOTSTRAP_ERROR_INVARIANT;
        }
    }
    if (plan->header.vm_self_wired_frame_count != plan->spaces[plan->vm_index].mapping_count
        || plan->header.vm_self_wired_frame_count > mapping_count
        || plan->header.service_wired_frame_count != mapping_count - plan->header.vm_self_wired_frame_count) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    return MICROS_BOOTSTRAP_OK;
}

bool vm_snapshot_destination_is_valid(const struct vm_snapshot_destination *destination)
{
    size_t offset = 0;

    if (destination == NULL || destination->address % MICROS_VM_BOOT_INFO_ALIGNMENT != 0
        || destination->address < MICROS_USER_VIRTUAL_BASE
        || destination->address > MICROS_USER_VIRTUAL_END - MICROS_VM_BOOT_INFO_SIZE) {
        return false;
    }
    while (offset < MICROS_VM_BOOT_INFO_SIZE) {
        uint64_t physical = 0;
        uint32_t permissions = 0;
        size_t contiguous = 0;

        if (micros_user_address_space_translate(
            destination->process, destination->address + offset, &physical, &permissions, &contiguous
        ) != MICROS_USER_ADDRESS_SPACE_OK || physical == 0 || contiguous == 0
            || (permissions & (MICROS_VM_PERMISSION_READ | MICROS_VM_PERMISSION_WRITE))
                != (MICROS_VM_PERMISSION_READ | MICROS_VM_PERMISSION_WRITE)) {
            return false;
        }
        offset += contiguous < MICROS_VM_BOOT_INFO_SIZE - offset ? contiguous : MICROS_VM_BOOT_INFO_SIZE - offset;
    }
    return true;
}

bool vm_snapshot_compare_chunk(void *context, uint64_t offset, const uint8_t *bytes, size_t size)
{
    const struct vm_snapshot_destination *destination = context;

    return offset <= MICROS_VM_BOOT_INFO_SIZE && size <= MICROS_VM_BOOT_INFO_SIZE - offset
        && bootstrap_preparation_user_range_matches(
            destination->process, destination->address + offset, bytes, size
        );
}

bool vm_snapshot_compare_plan(
    const struct vm_snapshot_plan *plan,
    const struct vm_snapshot_destination *destination,
    uint64_t *digest
)
{
    return vm_snapshot_emit_plan(plan, vm_snapshot_compare_chunk, (void *)destination, digest);
}

static bool summary_matches(const struct micros_vm_boot_header *header, const struct micros_vm_boot_summary *expected)
{
    return header->version == expected->version && header->managed_range_count == expected->managed_range_count
        && header->address_space_count == expected->address_space_count && header->mapping_count == expected->mapping_count
        && header->managed_frame_count == expected->managed_frame_count && header->free_frame_count == expected->free_frame_count
        && header->vm_self_wired_frame_count == expected->vm_self_wired_frame_count;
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
    error = vm_snapshot_capture_plan(manifest, bindings, binding_count, &plan);
    if (error != MICROS_BOOTSTRAP_OK) {
        return error;
    }
    if (!summary_matches(&plan.header, expected)) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    plan.header.digest = expected->digest;
    destination = (struct vm_snapshot_destination){bindings[plan.vm_index].process, boot_info_address};
    if (!vm_snapshot_destination_is_valid(&destination)
        || !vm_snapshot_compare_plan(&plan, &destination, &digest) || digest != expected->digest) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    return MICROS_BOOTSTRAP_OK;
}
