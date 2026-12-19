#include "micros/user_address_space_core.h"
#include "lib/runtime/memory.h"
#include "lib/vm/vm_keys.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/vm_dynamic.h"

/* ---- Portable ownership & leaf classification ---- */

static bool process_is_valid(struct micros_process_handle process)
{
    return (process.slot < MICROS_PROCESS_CAPACITY && process.generation != 0U
            && process.generation <= MICROS_PROCESS_GENERATION_MAX);
}

static bool page_address_is_valid(uint64_t address)
{
    return (address != 0U && (address & (MICROS_SV39_PAGE_SIZE - 1U)) == 0U);
}

static bool user_page_is_valid(uint64_t virtual_address)
{
    return (virtual_address >= MICROS_USER_VIRTUAL_BASE
            && virtual_address < MICROS_USER_VIRTUAL_END
            && (virtual_address & (MICROS_SV39_PAGE_SIZE - 1U)) == 0U
            && micros_sv39_virtual_address_is_canonical(virtual_address));
}

static bool
scratch_authority_is_valid(const struct micros_user_address_space_vm_scratch_authority *authority)
{
    if (authority == NULL || !authority->active || authority->load_token == 0U
        || !process_is_valid(authority->process) || authority->reserved1 != 0U
        || !page_address_is_valid(authority->root_physical_address)
        || authority->virtual_address != MICROS_VM_SCRATCH_VIRTUAL_ADDRESS
        || !page_address_is_valid(authority->physical_address)) {
        return false;
    }
    for (size_t index = 0U; index < sizeof(authority->reserved0); ++index) {
        if (authority->reserved0[index] != 0U) {
            return false;
        }
    }
    return true;
}

enum micros_user_address_space_error
micros_user_address_space_leaf_owner_kind(
    enum micros_frame_ownership_phase phase,
    enum micros_frame_owner_kind *kind
)
{
    enum micros_frame_owner_kind candidate;

    if (kind == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    switch (phase) {
    case MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP:
        candidate = MICROS_FRAME_OWNER_PROCESS_USER;
        break;
    case MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF:
        candidate = MICROS_FRAME_OWNER_VM_WIRED;
        break;
    default:
        return MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
    }
    *kind = candidate;
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error micros_user_address_space_validate_frame_owner(
    enum micros_frame_ownership_phase phase,
    enum micros_user_address_space_frame_role role,
    struct micros_process_handle process,
    struct micros_frame_owner owner
)
{
    enum micros_frame_owner_kind expected_kind;

    if (!process_is_valid(process)) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (role == MICROS_USER_ADDRESS_SPACE_FRAME_PRIVATE_TABLE) {
        if (phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP
            && phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
            return MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
        }
        expected_kind = MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE;
    } else if (role == MICROS_USER_ADDRESS_SPACE_FRAME_USER_LEAF) {
        enum micros_user_address_space_error error =
            micros_user_address_space_leaf_owner_kind(phase, &expected_kind);

        if (error != MICROS_USER_ADDRESS_SPACE_OK) {
            return error;
        }
    } else {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (owner.kind != expected_kind || owner.slot != process.slot
        || owner.generation != process.generation || owner.reserved != 0U) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error micros_user_address_space_classify_managed_leaf(
    enum micros_frame_ownership_phase phase,
    struct micros_process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct micros_sv39_decoded_pte *leaf,
    struct micros_frame_owner owner,
    const struct micros_user_address_space_vm_scratch_authority *scratch_authority,
    enum micros_user_address_space_leaf_class *classification
)
{
    enum micros_user_address_space_leaf_class candidate;
    const uint32_t scratch_permissions =
        MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE | MICROS_SV39_PERMISSION_USER;

    if (leaf == NULL || classification == NULL || !process_is_valid(process)
        || !page_address_is_valid(root_physical_address) || !user_page_is_valid(virtual_address)
        || leaf->kind != MICROS_SV39_PTE_LEAF
        || (leaf->permissions & MICROS_SV39_PERMISSION_USER) == 0U) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (scratch_authority != NULL && scratch_authority->active
        && !scratch_authority_is_valid(scratch_authority)) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    if (scratch_authority != NULL && scratch_authority->active
        && scratch_authority->process.slot == process.slot
        && scratch_authority->process.generation == process.generation
        && scratch_authority->root_physical_address == root_physical_address
        && scratch_authority->virtual_address == virtual_address) {
        if (phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF
            || leaf->physical_address != scratch_authority->physical_address
            || leaf->permissions != scratch_permissions || !leaf->accessed || !leaf->dirty
            || owner.kind != MICROS_FRAME_OWNER_VM_TRANSFERABLE || owner.slot != 0U
            || owner.generation != 0U || owner.reserved != 0U) {
            return MICROS_USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
        candidate = MICROS_USER_ADDRESS_SPACE_LEAF_VM_SCRATCH;
    } else if (
        phase == MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF
        && owner.slot == 0U
        && owner.generation != 0U
        && owner.reserved == 0U
        && micros_vm_dynamic_address_is_valid(virtual_address)
        && (
            (owner.kind == MICROS_FRAME_OWNER_VM_SHARED
             && (leaf->permissions & MICROS_SV39_PERMISSION_WRITE) == 0U)
            || owner.kind == MICROS_FRAME_OWNER_VM_SHARED_RW
        )
    ) {
        candidate = MICROS_USER_ADDRESS_SPACE_LEAF_REGULAR;
    } else {
        enum micros_user_address_space_error error = micros_user_address_space_validate_frame_owner(
            phase, MICROS_USER_ADDRESS_SPACE_FRAME_USER_LEAF, process, owner
        );

        if (error != MICROS_USER_ADDRESS_SPACE_OK) {
            return error;
        }
        candidate = MICROS_USER_ADDRESS_SPACE_LEAF_REGULAR;
    }
    *classification = candidate;
    return MICROS_USER_ADDRESS_SPACE_OK;
}

/* ---- Portable VM static table plan builder ---- */

struct vm_plan_builder {
    struct micros_user_address_space_vm_table_plan candidate;
    size_t image_page_count;
    bool saw_read_only;
    bool saw_writable;
    int prior_permission_group;
    size_t first_duplicate;
};

struct vm_mapping_indices {
    uint16_t root;
    uint16_t middle;
    uint16_t leaf;
};

static bool mapping_address_is_valid(uint64_t virtual_address)
{
    return (virtual_address >= MICROS_USER_IMAGE_BASE
            && virtual_address < MICROS_USER_STACK_TOP
            && (virtual_address & (MICROS_SV39_PAGE_SIZE - 1U)) == 0U
            && micros_sv39_virtual_address_is_canonical(virtual_address));
}

static int permission_group(uint32_t permissions)
{
    const uint32_t text =
        MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_EXECUTE | MICROS_SV39_PERMISSION_USER;
    const uint32_t read_only = MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_USER;
    const uint32_t writable =
        MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE | MICROS_SV39_PERMISSION_USER;

    if (permissions == text) {
        return 0;
    }
    if (permissions == read_only) {
        return 1;
    }
    return permissions == writable ? 2 : -1;
}

static enum micros_user_address_space_error prepare_table_frames(
    const uint64_t table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    size_t first_duplicate,
    struct micros_user_address_space_vm_table_plan *candidate
)
{
    for (size_t index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        if (!page_address_is_valid(table_frames[index])) {
            return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
        }
        if (index == first_duplicate) {
            return MICROS_USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
        candidate->table_frames[index] = table_frames[index];
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static enum micros_user_address_space_error prepare_table_links(
    const uint64_t table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_user_address_space_vm_table_plan *candidate
)
{
    if (micros_sv39_make_table_pte(
            table_frames[MICROS_USER_ADDRESS_SPACE_VM_TABLE_LEVEL_ONE], &candidate->root_pte
        ) != MICROS_SV39_OK
        || micros_sv39_make_table_pte(
            table_frames[MICROS_USER_ADDRESS_SPACE_VM_TABLE_IMAGE], &candidate->image_middle_pte
        ) != MICROS_SV39_OK
        || micros_sv39_make_table_pte(
            table_frames[MICROS_USER_ADDRESS_SPACE_VM_TABLE_STACK], &candidate->stack_middle_pte
        ) != MICROS_SV39_OK) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PTE;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static bool first_duplicate_frame(
    const uint64_t table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_user_address_space_vm_mapping *mappings,
    size_t mapping_count,
    size_t *first_duplicate
)
{
    struct micros_vm_key_view keys;
    size_t total = MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT + mapping_count;

    if (!micros_vm_keys_begin64(&keys)) {
        return false;
    }
    for (size_t index = 0U; index < total; ++index) {
        uint64_t physical = index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
            ? table_frames[index]
            : mappings[index - MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT].physical_address;

        if (!micros_vm_keys_append_page(&keys, physical, index)) {
            (void)micros_vm_keys_end(&keys);
            return false;
        }
    }
    return micros_vm_keys_finish_pages(&keys, first_duplicate);
}

static enum micros_user_address_space_error
read_mapping_indices(uint64_t virtual_address, struct vm_mapping_indices *indices)
{
    if (micros_sv39_vpn_index(virtual_address, 2, &indices->root) != MICROS_SV39_OK
        || micros_sv39_vpn_index(virtual_address, 1, &indices->middle) != MICROS_SV39_OK
        || micros_sv39_vpn_index(virtual_address, 0, &indices->leaf) != MICROS_SV39_OK
        || indices->root != 1U) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static enum micros_user_address_space_error prepare_image_leaf(
    struct vm_plan_builder *builder,
    const struct micros_user_address_space_vm_mapping *mapping,
    size_t mapping_index,
    int group,
    struct vm_mapping_indices indices
)
{
    if (mapping->virtual_address != MICROS_APPLICATION_ENTRY + mapping_index * MICROS_SV39_PAGE_SIZE
        || group < 0 || (mapping_index == 0U && group != 0)
        || (mapping_index != 0U
            && (group < builder->prior_permission_group
                || group > builder->prior_permission_group + 1))) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PERMISSION;
    }
    if (mapping_index == 0U) {
        builder->candidate.root_index = indices.root;
        builder->candidate.image_middle_index = indices.middle;
    } else if (indices.middle != builder->candidate.image_middle_index) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
    }
    builder->saw_read_only = builder->saw_read_only || group == 1;
    builder->saw_writable = builder->saw_writable || group == 2;
    builder->prior_permission_group = group;
    builder->candidate.leaves[mapping_index].table_role = MICROS_USER_ADDRESS_SPACE_VM_TABLE_IMAGE;
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static enum micros_user_address_space_error prepare_stack_leaf(
    struct vm_plan_builder *builder,
    const struct micros_user_address_space_vm_mapping *mapping,
    size_t mapping_index,
    int group,
    struct vm_mapping_indices indices
)
{
    if (mapping->virtual_address != MICROS_APPLICATION_STACK_BASE || group != 2
        || builder->prior_permission_group != 2 || !builder->saw_read_only || !builder->saw_writable
        || indices.middle == builder->candidate.image_middle_index) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PERMISSION;
    }
    builder->candidate.stack_middle_index = indices.middle;
    builder->candidate.leaves[mapping_index].table_role = MICROS_USER_ADDRESS_SPACE_VM_TABLE_STACK;
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static enum micros_user_address_space_error prepare_mapping_leaf(
    struct vm_plan_builder *builder,
    const struct micros_user_address_space_vm_mapping *mappings,
    size_t mapping_index
)
{
    const struct micros_user_address_space_vm_mapping *mapping = &mappings[mapping_index];
    struct micros_user_address_space_vm_leaf_plan *leaf = &builder->candidate.leaves[mapping_index];
    struct vm_mapping_indices indices;
    enum micros_user_address_space_error error;
    const int group = permission_group(mapping->permissions);

    if (mapping->reserved != 0U || !mapping_address_is_valid(mapping->virtual_address)
        || mapping->virtual_address == MICROS_VM_SCRATCH_VIRTUAL_ADDRESS
        || !page_address_is_valid(mapping->physical_address)) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (mapping_index + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT == builder->first_duplicate) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    error = read_mapping_indices(mapping->virtual_address, &indices);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (mapping_index < builder->image_page_count) {
        error = prepare_image_leaf(builder, mapping, mapping_index, group, indices);
    } else {
        error = prepare_stack_leaf(builder, mapping, mapping_index, group, indices);
    }
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    leaf->leaf_index = indices.leaf;
    if (micros_sv39_make_leaf_pte(mapping->physical_address, mapping->permissions, &leaf->pte)
        != MICROS_SV39_OK) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PTE;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error micros_user_address_space_prepare_vm_table_plan(
    struct micros_process_handle process,
    const uint64_t table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_user_address_space_vm_mapping *mappings,
    size_t mapping_count,
    struct micros_user_address_space_vm_table_plan *plan
)
{
    struct vm_plan_builder builder;
    enum micros_user_address_space_error error;

    if (table_frames == NULL || mappings == NULL || plan == NULL || !process_is_valid(process)
        || mapping_count < MICROS_APPLICATION_IMAGE_PAGE_MIN + 1U
        || mapping_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memset(&builder, 0, sizeof(builder));
    builder.image_page_count = mapping_count - 1U;
    if (!first_duplicate_frame(table_frames, mappings, mapping_count, &builder.first_duplicate)) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    error = prepare_table_frames(table_frames, builder.first_duplicate, &builder.candidate);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = prepare_table_links(table_frames, &builder.candidate);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    for (size_t mapping_index = 0U; mapping_index < mapping_count; ++mapping_index) {
        error = prepare_mapping_leaf(&builder, mappings, mapping_index);
        if (error != MICROS_USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    builder.candidate.process = process;
    builder.candidate.entry_count = (uint32_t)mapping_count;
    (void)micros_runtime_memcpy(plan, &builder.candidate, sizeof(builder.candidate));
    return MICROS_USER_ADDRESS_SPACE_OK;
}
