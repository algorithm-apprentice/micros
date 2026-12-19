#include "kernel/memory/user_address_space_internal.h"
#include "kernel/device/device_runtime.h"
#include "kernel/memory/user_address_space_snapshot.h"

#include "arch/riscv64/interrupt.h"
#include "kernel/tty/tty_handoff_core.h"
#include "micros/vm_bootstrap.h"

static struct user_address_space_page_table *table_at(
    uint64_t physical_address
)
{
    return user_address_space_table_at(physical_address);
}

static enum user_address_space_error decode_pte(
    uint64_t pte,
    struct sv39_decoded_pte *decoded
)
{
    return user_address_space_decode_pte(pte, decoded);
}

static enum user_address_space_error
require_read_authority(
    struct user_address_space_runtime_view *view,
    const struct micros_frame_ownership **ledger,
    const struct micros_kernel_objects **objects,
    const struct kernel_address_space_report **kernel_report
)
{
    enum frame_owner_kind leaf_owner_kind;
    enum user_address_space_error error =
        user_address_space_runtime_require_read(view);

    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_leaf_owner_kind(
        view->ownership_phase,
        &leaf_owner_kind
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    *ledger = view->ledger;
    *objects = view->objects;
    *kernel_report = view->kernel_report;
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error resolve_process_with_root(
    struct user_address_space_runtime_view *view,
    struct micros_process_handle process,
    const struct micros_process **resolved
)
{
    return user_address_space_runtime_resolve_process(
        view,
        process,
        true,
        resolved
    );
}

static bool user_virtual_address_is_valid(uint64_t virtual_address)
{
    return user_address_space_user_page_is_valid(
        virtual_address
    );
}

static bool user_virtual_byte_address_is_valid(
    uint64_t virtual_address
)
{
    return user_address_space_user_byte_address_is_valid(
        virtual_address
    );
}

static enum user_address_space_error acquire_scratch(
    const struct user_address_space_runtime_view *view,
    struct user_address_space_scratch_lease *lease
)
{
    return user_address_space_acquire_scratch(view, lease);
}

static void release_scratch(
    struct user_address_space_scratch_lease *lease
)
{
    user_address_space_release_scratch(lease);
}

struct user_mapping_walk {
    struct micros_process_handle process_handle;
    const struct micros_process *process;
    user_mapping_visitor visitor;
    void *visitor_context;
    struct tty_device_authority device_authority;
    struct user_address_space_vm_scratch_authority
        scratch_authority;
    size_t count;
    bool device_authority_active;
    bool scratch_authority_active;
};

static enum user_address_space_error visit_leaf_table(
    struct user_mapping_walk *walk,
    size_t root_index,
    size_t middle_index,
    uint64_t physical_address
)
{
    const struct user_address_space_page_table *leaf =
        table_at(physical_address);
    size_t leaf_index;

    for (
        leaf_index = 0;
        leaf_index < SV39_TABLE_ENTRY_COUNT;
        ++leaf_index
    ) {
        struct sv39_decoded_pte leaf_entry;
        enum user_address_space_error error;
        uint64_t virtual_address;
        bool is_device;

        error = decode_pte(leaf->entries[leaf_index], &leaf_entry);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (leaf_entry.kind == SV39_PTE_ABSENT) {
            continue;
        }
        if (
            leaf_entry.kind != SV39_PTE_LEAF
            || (
                leaf_entry.permissions
                & SV39_PERMISSION_USER
            ) == 0
            || walk->count == SIZE_MAX
        ) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        virtual_address =
            ((uint64_t)root_index << 30)
            | ((uint64_t)middle_index << 21)
            | ((uint64_t)leaf_index << 12);
        if (!user_virtual_address_is_valid(virtual_address)) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        error = user_address_space_classify_tty_device_leaf(
            walk->device_authority_active,
            &walk->device_authority,
            walk->process_handle,
            walk->process->address_space_root,
            virtual_address,
            &leaf_entry,
            &is_device
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (is_device) {
            continue;
        }
        if (device_runtime_classify_mmio_leaf(
            walk->process_handle,
            virtual_address,
            leaf_entry.physical_address,
            leaf_entry.permissions
        )) {
            continue;
        }
        if (
            user_address_space_leaf_matches_vm_scratch_authority(
                walk->scratch_authority_active,
                &walk->scratch_authority,
                walk->process_handle,
                walk->process->address_space_root,
                virtual_address,
                &leaf_entry
            )
        ) {
            continue;
        }
        if (
            !walk->visitor(
                walk->visitor_context,
                virtual_address,
                leaf_entry.physical_address,
                leaf_entry.permissions
                    & ~SV39_PERMISSION_USER
            )
        ) {
            return USER_ADDRESS_SPACE_ERROR_RANGE;
        }
        ++walk->count;
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error visit_middle_table(
    struct user_mapping_walk *walk,
    size_t root_index,
    uint64_t physical_address
)
{
    const struct user_address_space_page_table *middle =
        table_at(physical_address);
    size_t middle_index;

    for (
        middle_index = 0;
        middle_index < SV39_TABLE_ENTRY_COUNT;
        ++middle_index
    ) {
        struct sv39_decoded_pte middle_entry;
        enum user_address_space_error error;

        error = decode_pte(
            middle->entries[middle_index],
            &middle_entry
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (middle_entry.kind == SV39_PTE_ABSENT) {
            continue;
        }
        if (middle_entry.kind != SV39_PTE_TABLE) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        error = visit_leaf_table(
            walk,
            root_index,
            middle_index,
            middle_entry.physical_address
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_visit_mappings_locked(
    struct micros_process_handle process_handle,
    const struct micros_process *process,
    user_mapping_visitor visitor,
    void *context,
    size_t *mapping_count
)
{
    const struct user_address_space_page_table *root =
        table_at(process->address_space_root);
    struct user_mapping_walk walk;
    enum user_address_space_error error;
    size_t root_index;

    walk.process_handle = process_handle;
    walk.process = process;
    walk.visitor = visitor;
    walk.visitor_context = context;
    walk.count = 0;
    error = user_address_space_load_tty_device_authority(
        &walk.device_authority_active,
        &walk.device_authority
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_load_vm_scratch_authority(
        &walk.scratch_authority_active,
        &walk.scratch_authority
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }

    for (root_index = 0; root_index < SV39_USER_ROOT_SLOT_COUNT; ++root_index) {
        struct sv39_decoded_pte root_entry;

        error = decode_pte(root->entries[root_index], &root_entry);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (root_entry.kind == SV39_PTE_ABSENT) {
            continue;
        }
        if (root_entry.kind != SV39_PTE_TABLE) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        error = visit_middle_table(&walk, root_index, root_entry.physical_address);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    *mapping_count = walk.count;
    return USER_ADDRESS_SPACE_OK;
}

static bool selected_slot_is_required(
    const struct user_address_space_bindings *bindings,
    struct micros_process_handle process,
    uint64_t root,
    uint64_t virtual_address)
{
    return (bindings->vm.active
            && user_address_space_process_handles_equal(bindings->vm.process, process)
            && bindings->vm.root_physical_address == root
            && bindings->vm.virtual_address == virtual_address)
        || (bindings->tty_active
            && tty_device_leaf_required(&bindings->tty, process, root)
            && virtual_address == MICROS_TTY_UART_VIRTUAL_BASE);
}

static bool selected_table_is_distinct(
    const struct user_address_space_path *path,
    uint64_t physical_address,
    unsigned int depth)
{
    if (depth > 0 && physical_address == path->addresses[0]) {
        return false;
    }
    if (depth > 1 && physical_address == path->addresses[1]) {
        return false;
    }
    return true;
}

enum user_address_space_error user_address_space_select_path(
    struct user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t virtual_address,
    const struct user_address_space_bindings *bindings,
    struct user_address_space_path *path)
{
    struct user_address_space_path candidate;
    const struct micros_process *resolved;
    enum user_address_space_error error;
    uint64_t page_address = virtual_address - virtual_address % SV39_PAGE_SIZE;
    unsigned int depth;

    if (runtime == NULL || bindings == NULL || path == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    error = user_address_space_runtime_resolve_process(runtime, process, true, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_read_page_indices(virtual_address, &candidate.indices);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    candidate.process = process;
    candidate.addresses[0] = resolved->address_space_root;
    candidate.addresses[1] = 0;
    candidate.addresses[2] = 0;
    candidate.tables[0] = NULL;
    candidate.tables[1] = NULL;
    candidate.tables[2] = NULL;
    candidate.exceptional = false;
    for (depth = 0; depth < SV39_LEVEL_COUNT; ++depth) {
        struct user_address_space_page_table *table;
        struct sv39_decoded_pte entry;
        uint16_t index = depth == 0 ? candidate.indices.root
            : depth == 1 ? candidate.indices.middle : candidate.indices.leaf;
        uint64_t physical_address = candidate.addresses[depth];

        error = user_address_space_check_selected_table(runtime->ledger, process, physical_address);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (!selected_table_is_distinct(&candidate, physical_address, depth)) {
            return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
        table = table_at(physical_address);
        candidate.tables[depth] = table;
        candidate.table_count = (uint16_t)(depth + 1);
        error = decode_pte(table->entries[index], &entry);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (entry.kind == SV39_PTE_ABSENT) {
            if (selected_slot_is_required(bindings, process, runtime->process_root, page_address)) {
                return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
            }
            candidate.leaf = entry;
            break;
        }
        if (depth + 1 < SV39_LEVEL_COUNT) {
            if (entry.kind != SV39_PTE_TABLE) {
                return USER_ADDRESS_SPACE_ERROR_PTE;
            }
            candidate.addresses[depth + 1] = entry.physical_address;
            continue;
        }
        candidate.leaf = entry;
        error = user_address_space_classify_selected_leaf(
            runtime, process, page_address, &entry, bindings, &candidate.exceptional
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        break;
    }
    if (depth == SV39_LEVEL_COUNT) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    path->tables[0] = candidate.tables[0];
    path->tables[1] = candidate.tables[1];
    path->tables[2] = candidate.tables[2];
    path->addresses[0] = candidate.addresses[0];
    path->addresses[1] = candidate.addresses[1];
    path->addresses[2] = candidate.addresses[2];
    path->indices = candidate.indices;
    path->table_count = candidate.table_count;
    path->leaf = candidate.leaf;
    path->process = candidate.process;
    path->exceptional = candidate.exceptional;
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error prepare_selected_path(
    struct user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t virtual_address,
    struct user_address_space_path *path)
{
    struct user_address_space_bindings bindings;
    const struct micros_process *resolved;
    enum user_address_space_error error;

    error = user_address_space_runtime_resolve_process(runtime, process, true, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_load_selected_bindings(runtime, &bindings);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return user_address_space_select_path(runtime, process, virtual_address, &bindings, path);
}

static enum user_address_space_error read_selected_leaf(
    struct user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t virtual_address,
    struct sv39_decoded_pte *leaf)
{
    struct user_address_space_path path;
    enum user_address_space_error error;

    error = prepare_selected_path(runtime, process, virtual_address, &path);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (path.leaf.kind == SV39_PTE_ABSENT) {
        return USER_ADDRESS_SPACE_ERROR_NOT_MAPPED;
    }
    if (path.exceptional) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    *leaf = path.leaf;
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_lookup_leaf_locked(
    struct user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t virtual_address,
    struct sv39_decoded_pte *leaf_entry,
    uint64_t **leaf_pte,
    uint64_t *middle_physical_address,
    uint64_t *leaf_physical_address
)
{
    struct user_address_space_path path;
    enum user_address_space_error error;

    if (leaf_entry == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    error = prepare_selected_path(runtime, process, virtual_address, &path);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (path.leaf.kind == SV39_PTE_ABSENT) {
        return USER_ADDRESS_SPACE_ERROR_NOT_MAPPED;
    }
    *leaf_entry = path.leaf;
    if (leaf_pte != NULL) {
        *leaf_pte = &path.tables[2]->entries[path.indices.leaf];
    }
    if (middle_physical_address != NULL) {
        *middle_physical_address = path.addresses[1];
    }
    if (leaf_physical_address != NULL) {
        *leaf_physical_address = path.addresses[2];
    }
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_locate_leaf_slot_locked(
    struct user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t virtual_address,
    struct sv39_decoded_pte *leaf_entry,
    uint64_t **leaf_pte,
    uint64_t *leaf_table_physical_address
)
{
    struct user_address_space_path path;
    enum user_address_space_error error;

    if (
        leaf_entry == NULL
        || leaf_pte == NULL
        || leaf_table_physical_address == NULL
    ) {
        return USER_ADDRESS_SPACE_ERROR_RANGE;
    }
    error = prepare_selected_path(runtime, process, virtual_address, &path);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (path.table_count != SV39_LEVEL_COUNT) {
        return USER_ADDRESS_SPACE_ERROR_NOT_MAPPED;
    }
    *leaf_entry = path.leaf;
    *leaf_pte = &path.tables[2]->entries[path.indices.leaf];
    *leaf_table_physical_address = path.addresses[2];
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error user_address_space_validate_pm_execution_mapping(
    struct micros_process_handle process,
    const struct vm_kernel_mapping_record *mapping
)
{
    struct user_address_space_runtime_view runtime;
    struct user_address_space_scratch_lease scratch;
    struct user_address_space_vm_mapping mappings[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    struct user_address_space_vm_table_plan plan;
    const struct micros_process *resolved;
    enum user_address_space_error error;
    uintptr_t saved_status;

    if (mapping == NULL || mapping->entry_count < MICROS_APPLICATION_IMAGE_PAGE_MIN + 1
        || mapping->entry_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (mapping->phase != VM_KERNEL_MAPPING_FROZEN
        || !user_address_space_process_handles_equal(mapping->process, process)
        || mapping->load_token == 0 || mapping->mapping_generation == 0 || mapping->exit_token != 0
        || mapping->root_physical_address != mapping->table_frames[USER_ADDRESS_SPACE_VM_TABLE_ROOT]) {
        return USER_ADDRESS_SPACE_ERROR_STATE;
    }
    saved_status = user_address_space_runtime_lock();
    error = user_address_space_runtime_require_read(&runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    if (runtime.ownership_phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        error = USER_ADDRESS_SPACE_ERROR_PHASE;
        goto done;
    }
    error = user_address_space_map_ownership_error(frame_ownership_validate_metadata(runtime.ledger));
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = user_address_space_runtime_resolve_process(&runtime, process, true, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    if (resolved->address_space_root != mapping->root_physical_address
        || resolved->live_thread_count != 0 || resolved->sole_thread.slot != 0 || resolved->sole_thread.generation != 0
        || resolved->primary_endpoint != PROCESS_ENDPOINT_NONE || resolved->privilege_profile != 0
        || resolved->endpoint_lifecycle_consumed
        || user_address_space_active_root() == mapping->root_physical_address) {
        error = USER_ADDRESS_SPACE_ERROR_STATE;
        goto done;
    }
    for (size_t index = 0; index < mapping->entry_count; ++index) {
        mappings[index] = (struct user_address_space_vm_mapping){
            mapping->entries[index].virtual_address, mapping->entries[index].physical_address,
            mapping->entries[index].permissions, mapping->entries[index].reserved,
        };
    }
    error = user_address_space_prepare_vm_table_plan(
        process, mapping->table_frames, mappings, mapping->entry_count, &plan);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = user_address_space_acquire_selected_scratch(&runtime, &scratch);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = user_address_space_validate_vm_table_plan_locked(&runtime, &scratch, &plan);
    release_scratch(&scratch);
done:
    user_address_space_runtime_unlock(saved_status);
    return error;
}

enum user_address_space_error
user_address_space_lookup(
    struct micros_process_handle process,
    uint64_t virtual_address,
    uint64_t *physical_address,
    uint32_t *permissions
)
{
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    const struct kernel_address_space_report *kernel_report;
    const struct micros_process *resolved;
    struct sv39_decoded_pte leaf_entry;
    struct user_address_space_runtime_view runtime;
    enum user_address_space_error error;
    uintptr_t saved_status;

    if (physical_address == NULL || permissions == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    saved_status = user_address_space_runtime_lock();
    error = require_read_authority(
        &runtime,
        &ledger,
        &objects,
        &kernel_report
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = resolve_process_with_root(&runtime, process, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    if (!user_virtual_address_is_valid(virtual_address)) {
        error = USER_ADDRESS_SPACE_ERROR_RANGE;
        goto done;
    }
    error = user_address_space_require_idle(&runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = read_selected_leaf(&runtime, process, virtual_address, &leaf_entry);
    if (error == USER_ADDRESS_SPACE_OK) {
        *physical_address = leaf_entry.physical_address;
        *permissions = leaf_entry.permissions & ~SV39_PERMISSION_USER;
    }

done:
    (void)ledger;
    (void)kernel_report;
    user_address_space_runtime_unlock(saved_status);
    return error;
}

enum user_address_space_error
user_address_space_translate(
    struct micros_process_handle process,
    uint64_t user_address,
    uint64_t *physical_address,
    uint32_t *permissions,
    size_t *contiguous_bytes
)
{
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    const struct kernel_address_space_report *kernel_report;
    const struct micros_process *resolved;
    struct sv39_decoded_pte leaf_entry;
    struct user_address_space_runtime_view runtime;
    enum user_address_space_error error;
    uint64_t offset;
    uintptr_t saved_status;

    if (
        physical_address == NULL
        || permissions == NULL
        || contiguous_bytes == NULL
    ) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    saved_status = user_address_space_runtime_lock();
    error = require_read_authority(
        &runtime,
        &ledger,
        &objects,
        &kernel_report
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = resolve_process_with_root(&runtime, process, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    if (!user_virtual_byte_address_is_valid(user_address)) {
        error = USER_ADDRESS_SPACE_ERROR_RANGE;
        goto done;
    }
    error = user_address_space_require_idle(&runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = read_selected_leaf(&runtime, process, user_address, &leaf_entry);
    if (error == USER_ADDRESS_SPACE_OK) {
        offset = user_address % SV39_PAGE_SIZE;
        *physical_address = leaf_entry.physical_address + offset;
        *permissions = leaf_entry.permissions & ~SV39_PERMISSION_USER;
        *contiguous_bytes = (size_t)(SV39_PAGE_SIZE - offset);
    }

done:
    (void)ledger;
    (void)kernel_report;
    user_address_space_runtime_unlock(saved_status);
    return error;
}

enum user_address_space_error
user_address_space_inventory(
    struct micros_process_handle process,
    user_mapping_visitor visitor,
    void *context,
    uint64_t *root_physical_address,
    size_t *mapping_count
)
{
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    const struct kernel_address_space_report *kernel_report;
    const struct micros_process *resolved;
    struct user_address_space_runtime_view runtime;
    struct user_address_space_scratch_lease scratch;
    size_t observed_mapping_count;
    enum user_address_space_error error;
    uintptr_t saved_status;

    if (
        visitor == NULL
        || root_physical_address == NULL
        || mapping_count == NULL
    ) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    saved_status = user_address_space_runtime_lock();
    error = require_read_authority(
        &runtime,
        &ledger,
        &objects,
        &kernel_report
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = resolve_process_with_root(&runtime, process, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = acquire_scratch(&runtime, &scratch);
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = user_address_space_validate_locked(
        &runtime,
        &scratch,
        process,
        &resolved
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        goto done_with_scratch;
    }
    error = user_address_space_visit_mappings_locked(
        process,
        resolved,
        visitor,
        context,
        &observed_mapping_count
    );
    if (error == USER_ADDRESS_SPACE_OK) {
        *root_physical_address = resolved->address_space_root;
        *mapping_count = observed_mapping_count;
    }

done_with_scratch:
    release_scratch(&scratch);
done:
    (void)ledger;
    (void)kernel_report;
    user_address_space_runtime_unlock(saved_status);
    return error;
}

enum user_address_space_error
user_address_space_snapshot_visit_prevalidated(
    struct micros_process_handle process,
    uint64_t expected_root,
    size_t expected_mapping_count,
    user_mapping_visitor visitor,
    void *context
)
{
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    const struct kernel_address_space_report *kernel_report;
    const struct micros_process *resolved;
    struct user_address_space_runtime_view runtime;
    size_t count = 0;
    enum user_address_space_error error;

    if (visitor == NULL || expected_root == 0 || expected_root % FRAME_SIZE != 0
        || expected_mapping_count == 0 || expected_mapping_count > VM_MAX_STATIC_MAPPINGS) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (riscv_irq_is_enabled()) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    error = require_read_authority(&runtime, &ledger, &objects, &kernel_report);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (runtime.ownership_phase != FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return USER_ADDRESS_SPACE_ERROR_PHASE;
    }
    error = resolve_process_with_root(&runtime, process, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (resolved->address_space_root != expected_root) {
        return USER_ADDRESS_SPACE_ERROR_STATE;
    }
    error = user_address_space_require_idle(&runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_check_selected_table(ledger, process, expected_root);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_visit_mappings_locked(process, resolved, visitor, context, &count);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return count == expected_mapping_count
        ? USER_ADDRESS_SPACE_OK : USER_ADDRESS_SPACE_ERROR_INVARIANT;
}
