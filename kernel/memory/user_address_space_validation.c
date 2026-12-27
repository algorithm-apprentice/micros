#include "arch/riscv64/mmu.h"
#include "kernel/memory/user_address_space_internal.h"
#include "kernel/device/device_runtime.h"
#include "kernel/memory/frame_ownership_internal.h"
#include "lib/runtime/memory.h"
#include "micros/work_observation.h"
#include "tests/qemu/vm_validation_work.h"

#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"

#ifndef MICROS_ENABLE_KERNEL_VALIDATORS
#define MICROS_ENABLE_KERNEL_VALIDATORS 1
#endif

static void clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

static struct user_address_space_page_table *table_at(
    uint64_t physical_address
)
{
    return user_address_space_table_at(physical_address);
}

static bool frame_index_for_physical_address(
    const struct frame_ownership *ledger,
    uint64_t physical_address,
    uint64_t *frame_index
)
{
    return user_address_space_frame_index(
        ledger,
        physical_address,
        frame_index
    );
}

static bool scratch_bitmap_contains(
    const struct user_address_space_scratch_lease *lease,
    const uint64_t *bitmap,
    uint64_t frame_index
)
{
    return user_address_space_bitmap_contains(
        bitmap,
        lease->word_count,
        frame_index
    );
}

static bool scratch_bitmap_add(
    const struct user_address_space_scratch_lease *lease,
    uint64_t *bitmap,
    uint64_t frame_index
)
{
    return user_address_space_bitmap_add(
        bitmap,
        lease->word_count,
        frame_index
    );
}

static enum user_address_space_error
require_read_authority(
    struct user_address_space_runtime_view *view,
    const struct frame_ownership **ledger,
    const struct kernel_objects **objects,
    const struct kernel_address_space_report **kernel_report,
    enum frame_owner_kind *leaf_owner_kind
)
{
    enum frame_owner_kind observed_leaf_owner_kind;
    enum user_address_space_error error =
        user_address_space_runtime_require_read(view);

    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_leaf_owner_kind(
        view->ownership_phase,
        &observed_leaf_owner_kind
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (leaf_owner_kind != NULL) {
        *leaf_owner_kind = observed_leaf_owner_kind;
    }
    *ledger = view->ledger;
    *objects = view->objects;
    *kernel_report = view->kernel_report;
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error resolve_process(
    struct user_address_space_runtime_view *view,
    struct process_handle process,
    const struct process **resolved
)
{
    return user_address_space_runtime_resolve_process(
        view,
        process,
        false,
        resolved
    );
}

static enum user_address_space_error resolve_process_with_root(
    struct user_address_space_runtime_view *view,
    struct process_handle process,
    const struct process **resolved
)
{
    return user_address_space_runtime_resolve_process(
        view,
        process,
        true,
        resolved
    );
}

static enum user_address_space_error decode_pte(
    uint64_t pte,
    struct sv39_decoded_pte *decoded
)
{
    return user_address_space_decode_pte(pte, decoded);
}

#if MICROS_ENABLE_KERNEL_VALIDATORS
static enum user_address_space_error acquire_scratch(
    const struct user_address_space_runtime_view *view,
    struct user_address_space_scratch_lease *lease
)
{
    return user_address_space_acquire_scratch(view, lease);
}
#endif

#if MICROS_ENABLE_KERNEL_VALIDATORS
static void release_scratch(
    struct user_address_space_scratch_lease *lease
)
{
    user_address_space_release_scratch(lease);
}
#endif

static enum user_address_space_error mark_owned_frame(
    const struct frame_ownership *ledger,
    const struct user_address_space_scratch_lease *lease,
    uint64_t physical_address,
    enum user_address_space_frame_role role,
    struct process_handle process
)
{
    struct frame_owner observed;
    uint64_t frame_index;

    if (
        frame_ownership_lookup(
            ledger,
            physical_address,
            &observed
        ) != FRAME_OWNERSHIP_OK
        || user_address_space_validate_frame_owner(
            ledger->phase,
            role,
            process,
            observed
        ) != USER_ADDRESS_SPACE_OK
        || !frame_index_for_physical_address(
            ledger,
            physical_address,
            &frame_index
        )
        || scratch_bitmap_contains(
            lease,
            lease->reachable_bitmap,
            frame_index
        )
        || !scratch_bitmap_add(
            lease,
            lease->reachable_bitmap,
            frame_index
        )
    ) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_load_tty_device_authority(
    bool *active,
    struct tty_device_authority *authority
)
{
    const struct endpoint_registry *registry =
        ipc_runtime_registry();
    const struct kernel_objects *objects =
        kernel_object_runtime_registry();
    enum tty_device_authority_status status;

    if (active == NULL || authority == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    *active = false;
    status = tty_handoff_runtime_device_authority(
        registry,
        objects,
        authority
    );
    if (status == TTY_DEVICE_AUTHORITY_NONE) {
        return USER_ADDRESS_SPACE_OK;
    }
    if (status != TTY_DEVICE_AUTHORITY_ACTIVE) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    *active = true;
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_load_vm_scratch_authority(
    bool *active,
    struct user_address_space_vm_scratch_authority
        *authority
)
{
    enum vm_scratch_authority_status status;

    if (active == NULL || authority == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    *active = false;
    clear_bytes(authority, sizeof(*authority));
    status = vm_handoff_runtime_scratch_authority(
        authority
    );
    if (status == VM_SCRATCH_AUTHORITY_NONE) {
        return USER_ADDRESS_SPACE_OK;
    }
    if (status != VM_SCRATCH_AUTHORITY_ACTIVE) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    *active = true;
    return USER_ADDRESS_SPACE_OK;
}

bool user_address_space_leaf_matches_vm_scratch_authority(
    bool authority_active,
    const struct user_address_space_vm_scratch_authority
        *authority,
    struct process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct sv39_decoded_pte *leaf
)
{
    return (
        authority_active
        && authority != NULL
        && leaf != NULL
        && user_address_space_process_handles_equal(
            authority->process,
            process
        )
        && authority->root_physical_address
            == root_physical_address
        && authority->virtual_address == virtual_address
        && authority->physical_address == leaf->physical_address
        && leaf->permissions
            == (
                SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
                | SV39_PERMISSION_USER
            )
        && leaf->accessed
        && leaf->dirty
    );
}

enum user_address_space_error
user_address_space_classify_tty_device_leaf(
    bool authority_active,
    const struct tty_device_authority *authority,
    struct process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct sv39_decoded_pte *leaf,
    bool *is_device
)
{
    enum tty_device_leaf_class classification;

    if (leaf == NULL || is_device == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    *is_device = false;
    if (!authority_active) {
        return USER_ADDRESS_SPACE_OK;
    }
    if (
        tty_device_leaf_classify(
            authority,
            process,
            root_physical_address,
            virtual_address,
            leaf->physical_address,
            leaf->permissions,
            &classification
        ) != TTY_HANDOFF_OK
    ) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    if (classification == TTY_DEVICE_LEAF_INVALID) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    *is_device = classification == TTY_DEVICE_LEAF_EXACT;
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_reject_exceptional_leaf(
    struct process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct sv39_decoded_pte *leaf
)
{
    struct tty_device_authority authority;
    struct user_address_space_vm_scratch_authority
        scratch_authority;
    enum user_address_space_error error;
    bool authority_active;
    bool scratch_authority_active;
    bool is_device;

    error = user_address_space_load_vm_scratch_authority(
        &scratch_authority_active,
        &scratch_authority
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (
        user_address_space_leaf_matches_vm_scratch_authority(
            scratch_authority_active,
            &scratch_authority,
            process,
            root_physical_address,
            virtual_address
                - virtual_address % SV39_PAGE_SIZE,
            leaf
        )
    ) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    error = user_address_space_load_tty_device_authority(
        &authority_active,
        &authority
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_classify_tty_device_leaf(
        authority_active,
        &authority,
        process,
        root_physical_address,
        virtual_address
            - virtual_address % SV39_PAGE_SIZE,
        leaf,
        &is_device
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return is_device
        ? USER_ADDRESS_SPACE_ERROR_OWNERSHIP
        : USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error mark_managed_leaf(
    const struct frame_ownership *ledger,
    const struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    const struct sv39_decoded_pte *leaf,
    const struct user_address_space_vm_scratch_authority
        *scratch_authority,
    enum user_address_space_leaf_class *classification
)
{
    struct frame_owner observed;
    uint64_t frame_index;
    enum user_address_space_error error;

    if (
        frame_ownership_lookup(
            ledger,
            leaf->physical_address,
            &observed
        ) != FRAME_OWNERSHIP_OK
    ) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    error = user_address_space_classify_managed_leaf(
        ledger->phase,
        process,
        root_physical_address,
        virtual_address,
        leaf,
        observed,
        scratch_authority,
        classification
    );
    if (
        error != USER_ADDRESS_SPACE_OK
        || !frame_index_for_physical_address(
            ledger,
            leaf->physical_address,
            &frame_index
        )
    ) {
        return error == USER_ADDRESS_SPACE_OK
            ? USER_ADDRESS_SPACE_ERROR_OWNERSHIP
            : error;
    }
    if (observed.kind != FRAME_OWNER_VM_SHARED_RW) {
        if (
            scratch_bitmap_contains(
                lease,
                lease->reachable_bitmap,
                frame_index
            )
            || !scratch_bitmap_add(
                lease,
                lease->reachable_bitmap,
                frame_index
            )
        ) {
            return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

struct user_address_space_validation_context {
    const struct frame_ownership *ledger;
    const struct kernel_address_space_report *kernel_report;
    const struct process *resolved;
    const struct user_address_space_scratch_lease *lease;
    struct process_handle process;
    struct tty_device_authority device_authority;
    struct user_address_space_vm_scratch_authority
        scratch_authority;
    enum frame_owner_kind leaf_owner_kind;
    bool device_authority_active;
    bool device_leaf_found;
    bool scratch_authority_active;
    bool scratch_leaf_found;
};

static enum user_address_space_error
initialize_validation_context(
    struct user_address_space_runtime_view *runtime,
    const struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    struct user_address_space_validation_context *context
)
{
    const struct kernel_objects *objects;
    enum user_address_space_error error;

    user_address_space_clear_bitmap(
        lease->reachable_bitmap,
        lease->word_count
    );
    context->lease = lease;
    context->process = process;
    context->device_leaf_found = false;
    context->scratch_leaf_found = false;
    error = require_read_authority(
        runtime,
        &context->ledger,
        &objects,
        &context->kernel_report,
        &context->leaf_owner_kind
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error bind_validation_process(
    struct user_address_space_runtime_view *runtime,
    struct user_address_space_validation_context *context
)
{
    enum user_address_space_error error;

    if (frame_ownership_runtime_validate_metadata(runtime->objects) != FRAME_OWNERSHIP_OK) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    error = resolve_process(runtime, context->process, &context->resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (context->resolved->address_space_root == 0) {
        return USER_ADDRESS_SPACE_ERROR_STATE;
    }
    return mark_owned_frame(context->ledger, context->lease, context->resolved->address_space_root,
                            USER_ADDRESS_SPACE_FRAME_PRIVATE_TABLE, context->process);
}

static enum user_address_space_error load_validation_context(
    struct user_address_space_runtime_view *runtime,
    const struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    struct user_address_space_validation_context *context
)
{
    enum user_address_space_error error = initialize_validation_context(runtime, lease, process, context);

    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_load_vm_scratch_authority(
        &context->scratch_authority_active,
        &context->scratch_authority
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = user_address_space_load_tty_device_authority(
        &context->device_authority_active,
        &context->device_authority
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return bind_validation_process(runtime, context);
}

static bool kernel_root_user_half_is_empty(
    const struct user_address_space_page_table *kernel_root
)
{
    size_t root_index;

    for (root_index = 0; root_index < SV39_USER_ROOT_SLOT_COUNT; ++root_index) {
        if (kernel_root->entries[root_index] != 0) {
            return false;
        }
    }
    return true;
}

static enum user_address_space_error
validate_shared_kernel_entries(
    const struct user_address_space_validation_context *context
)
{
    const struct user_address_space_page_table *kernel_root =
        table_at(context->kernel_report->root_physical_address);
    const struct user_address_space_page_table *root =
        table_at(context->resolved->address_space_root);
    size_t root_index;

    if (!kernel_root_user_half_is_empty(kernel_root)) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    for (
        root_index = SV39_USER_ROOT_SLOT_COUNT;
        root_index < SV39_TABLE_ENTRY_COUNT;
        ++root_index
    ) {
        uint64_t expected = riscv_mmu_is_sv48()
            ? UINT64_C(0)
            : kernel_root->entries[root_index];

        if (root->entries[root_index] != expected) {
            return USER_ADDRESS_SPACE_ERROR_INVARIANT;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error
validate_leaf_table(
    struct user_address_space_validation_context *context,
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
        enum user_address_space_leaf_class leaf_class;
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
        ) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        virtual_address =
            ((uint64_t)root_index << 30)
            | ((uint64_t)middle_index << 21)
            | ((uint64_t)leaf_index << 12);
        if (!user_address_space_user_page_is_valid(virtual_address)) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        error = user_address_space_classify_tty_device_leaf(
            context->device_authority_active,
            &context->device_authority,
            context->process,
            context->resolved->address_space_root,
            virtual_address,
            &leaf_entry,
            &is_device
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (is_device) {
            if (context->device_leaf_found) {
                return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
            }
            context->device_leaf_found = true;
            continue;
        }
        if (device_runtime_classify_mmio_leaf(
            context->process,
            virtual_address,
            leaf_entry.physical_address,
            leaf_entry.permissions
        )) {
            continue;
        }
        error = mark_managed_leaf(
            context->ledger,
            context->lease,
            context->process,
            context->resolved->address_space_root,
            virtual_address,
            &leaf_entry,
            context->scratch_authority_active
                ? &context->scratch_authority
                : NULL,
            &leaf_class
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (
            leaf_class
                == USER_ADDRESS_SPACE_LEAF_VM_SCRATCH
        ) {
            if (context->scratch_leaf_found) {
                return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
            }
            context->scratch_leaf_found = true;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error
validate_middle_table(
    struct user_address_space_validation_context *context,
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
        error = mark_owned_frame(
            context->ledger,
            context->lease,
            middle_entry.physical_address,
            USER_ADDRESS_SPACE_FRAME_PRIVATE_TABLE,
            context->process
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        error = validate_leaf_table(
            context,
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

static enum user_address_space_error validate_user_tree(
    struct user_address_space_validation_context *context
)
{
    const struct user_address_space_page_table *root =
        table_at(context->resolved->address_space_root);
    size_t root_index;

    for (root_index = 0; root_index < SV39_USER_ROOT_SLOT_COUNT; ++root_index) {
        struct sv39_decoded_pte root_entry;
        enum user_address_space_error error;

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
        error = mark_owned_frame(
            context->ledger,
            context->lease,
            root_entry.physical_address,
            USER_ADDRESS_SPACE_FRAME_PRIVATE_TABLE,
            context->process
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        error = validate_middle_table(context, root_index, root_entry.physical_address);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error
validate_required_exceptional_leaves(
    const struct user_address_space_validation_context *context
)
{
    if (
        context->device_authority_active
        && tty_device_leaf_required(
            &context->device_authority,
            context->process,
            context->resolved->address_space_root
        )
        && !context->device_leaf_found
    ) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    if (
        context->scratch_authority_active
        && user_address_space_process_handles_equal(
            context->scratch_authority.process,
            context->process
        )
        && context->scratch_authority.root_physical_address
            == context->resolved->address_space_root
        && !context->scratch_leaf_found
    ) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error
validate_owned_frame_set(
    const struct user_address_space_validation_context *context
)
{
    uint64_t frame_index;

    for (
        frame_index = 0;
        frame_index < context->ledger->managed_frame_count;
        ++frame_index
    ) {
        struct frame_owner owner =
            context->ledger->owners[frame_index];
        bool exact_process = (
            owner.kind != FRAME_OWNER_VM_SHARED
            && owner.kind != FRAME_OWNER_VM_SHARED_RW
            && owner.slot == context->process.slot
            && owner.generation == context->process.generation
        );

        if (
            exact_process
            && (
                owner.kind
                    == FRAME_OWNER_PROCESS_PAGE_TABLE
                || owner.kind == context->leaf_owner_kind
            )
        ) {
            if (
                !scratch_bitmap_contains(
                    context->lease,
                    context->lease->reachable_bitmap,
                    frame_index
                )
            ) {
                return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
            }
        } else if (
            exact_process
            && owner.kind == FRAME_OWNER_VM_HIDDEN
        ) {
            if (
                scratch_bitmap_contains(
                    context->lease,
                    context->lease->reachable_bitmap,
                    frame_index
                )
            ) {
                return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
            }
        } else if (
            exact_process
            && owner.kind != FRAME_OWNER_FREE
        ) {
            return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error validate_context_root(
    struct user_address_space_validation_context *context,
    const struct process **resolved_process
)
{
    enum user_address_space_error error;

    error = validate_shared_kernel_entries(context);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = validate_user_tree(context);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = validate_required_exceptional_leaves(context);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = validate_owned_frame_set(context);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (resolved_process != NULL) {
        *resolved_process = context->resolved;
    }
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error user_address_space_validate_locked(
    struct user_address_space_runtime_view *runtime,
    const struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    const struct process **resolved_process
)
{
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    TEST_WORK_HIT("boot02-root-locked", WORK_OWNER_KERNEL_MEMORY,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    struct user_address_space_validation_context context;
    enum user_address_space_error error = load_validation_context(runtime, lease, process, &context);

    return error == USER_ADDRESS_SPACE_OK ? validate_context_root(&context, resolved_process) : error;
}

enum user_address_space_error
user_address_space_load_selected_bindings(
    const struct user_address_space_runtime_view *runtime,
    struct user_address_space_bindings *bindings)
{
    struct user_address_space_bindings candidate;
    enum vm_scratch_authority_status vm_status;
    enum tty_device_authority_status tty_status;

    if (runtime == NULL || bindings == NULL || runtime->ledger == NULL || runtime->objects == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    vm_status = vm_handoff_runtime_inspect_scratch_binding(&candidate.vm);
    if (vm_status != VM_SCRATCH_AUTHORITY_NONE && vm_status != VM_SCRATCH_AUTHORITY_ACTIVE) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    tty_status = tty_handoff_runtime_inspect_device_binding(runtime->objects, &candidate.tty);
    if (tty_status != TTY_DEVICE_AUTHORITY_NONE && tty_status != TTY_DEVICE_AUTHORITY_ACTIVE) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    candidate.tty_active = tty_status == TTY_DEVICE_AUTHORITY_ACTIVE;
    if (frame_ownership_runtime_validate_metadata(runtime->objects) != FRAME_OWNERSHIP_OK) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    (void)micros_runtime_memcpy(&bindings->vm, &candidate.vm, sizeof(bindings->vm));
    (void)micros_runtime_memcpy(&bindings->tty, &candidate.tty, sizeof(bindings->tty));
    bindings->tty_active = candidate.tty_active;
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error user_address_space_check_selected_table(
    const struct frame_ownership *ledger,
    struct process_handle process,
    uint64_t physical_address)
{
    struct frame_owner owner;

    if (frame_ownership_lookup_owner_prevalidated(ledger, physical_address, &owner)
        != FRAME_OWNERSHIP_OK) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    return user_address_space_validate_frame_owner(
        ledger->phase, USER_ADDRESS_SPACE_FRAME_PRIVATE_TABLE, process, owner
    );
}

enum user_address_space_error user_address_space_classify_selected_leaf(
    const struct user_address_space_runtime_view *runtime,
    struct process_handle process,
    uint64_t virtual_address,
    const struct sv39_decoded_pte *leaf,
    const struct user_address_space_bindings *bindings,
    bool *exceptional)
{
    struct frame_owner owner;
    enum user_address_space_leaf_class classification;
    enum user_address_space_error error;
    bool is_device;

    if (leaf->kind != SV39_PTE_LEAF || (leaf->permissions & SV39_PERMISSION_USER) == 0) {
        return USER_ADDRESS_SPACE_ERROR_PTE;
    }
    error = user_address_space_classify_tty_device_leaf(
        bindings->tty_active, &bindings->tty, process, runtime->process_root, virtual_address,
        leaf, &is_device
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (is_device) {
        *exceptional = true;
        return USER_ADDRESS_SPACE_OK;
    }
    if (device_runtime_classify_mmio_leaf(
        process, virtual_address, leaf->physical_address, leaf->permissions
    )) {
        *exceptional = true;
        return USER_ADDRESS_SPACE_OK;
    }
    if (frame_ownership_lookup_owner_prevalidated(
            runtime->ledger, leaf->physical_address, &owner
        ) != FRAME_OWNERSHIP_OK) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    error = user_address_space_classify_managed_leaf(
        runtime->ownership_phase, process, runtime->process_root, virtual_address,
        leaf, owner, &bindings->vm, &classification
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    *exceptional = classification != USER_ADDRESS_SPACE_LEAF_REGULAR;
    return USER_ADDRESS_SPACE_OK;
}

static bool kernel_root_owner_is_valid(struct frame_owner owner)
{
    return owner.kind == FRAME_OWNER_KERNEL_PAGE_TABLE
        && owner.generation == 0 && owner.slot == 0 && owner.reserved == 0;
}

static bool selected_kernel_root_is_valid(const struct user_address_space_runtime_view *runtime)
{
    struct frame_owner owner;

    return frame_ownership_lookup_owner_prevalidated(
        runtime->ledger, runtime->kernel_report->root_physical_address, &owner
    ) == FRAME_OWNERSHIP_OK && kernel_root_owner_is_valid(owner);
}

enum user_address_space_error user_address_space_validate_vm_kernel_root(
    const struct user_address_space_runtime_view *runtime
)
{
    struct frame_reference reference;

    if (frame_ownership_lookup_prevalidated(
            runtime->ledger, runtime->kernel_report->root_physical_address, &reference)
            != FRAME_OWNERSHIP_OK
        || !kernel_root_owner_is_valid(reference.owner)
        || !kernel_root_user_half_is_empty(table_at(runtime->kernel_report->root_physical_address))) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error validate_selected_shared_entries(
    const struct user_address_space_runtime_view *runtime)
{
    const struct user_address_space_page_table *kernel_root =
        table_at(runtime->kernel_report->root_physical_address);
    const struct user_address_space_page_table *root = table_at(runtime->process_root);
    size_t root_index;

    for (root_index = SV39_USER_ROOT_SLOT_COUNT;
         root_index < SV39_TABLE_ENTRY_COUNT; ++root_index) {
        uint64_t expected = riscv_mmu_is_sv48()
            ? UINT64_C(0)
            : kernel_root->entries[root_index];

        if (root->entries[root_index] != expected) {
            return USER_ADDRESS_SPACE_ERROR_INVARIANT;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error validate_selected_private_descriptor(
    const struct user_address_space_runtime_view *runtime,
    struct process_handle process)
{
    const struct user_address_space_page_table *root = table_at(runtime->process_root);
    size_t root_index;

    for (root_index = 0; root_index < SV39_USER_ROOT_SLOT_COUNT; ++root_index) {
        uint64_t raw = root->entries[root_index];
        struct sv39_decoded_pte entry;
        enum user_address_space_error error;

        if (raw == 0U) {
            continue;
        }
        error = decode_pte(raw, &entry);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (entry.kind != SV39_PTE_TABLE) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        if (entry.physical_address == runtime->process_root) {
            return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
        error = user_address_space_check_selected_table(
            runtime->ledger, process, entry.physical_address
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error validate_selected_controller_slots(
    struct user_address_space_runtime_view *runtime,
    struct process_handle process,
    const struct user_address_space_bindings *bindings)
{
    unsigned int slot;

    for (slot = 0; slot < 2; ++slot) {
        struct process_handle owner = slot == 0 ? bindings->vm.process : bindings->tty.process;
        uint64_t root = slot == 0 ? bindings->vm.root_physical_address : bindings->tty.root_physical_address;
        uint64_t virtual_address = slot == 0 ? bindings->vm.virtual_address : TTY_UART_VIRTUAL_BASE;
        struct user_address_space_path path;
        enum user_address_space_error error;

        if (owner.generation == 0 || !user_address_space_process_handles_equal(owner, process)
            || root != runtime->process_root) {
            continue;
        }
        error = user_address_space_select_path(runtime, process, virtual_address, bindings, &path);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error user_address_space_validate_selected_root(
    struct user_address_space_runtime_view *runtime,
    struct process_handle process,
    const struct user_address_space_bindings *bindings)
{
    enum user_address_space_error error;

    error = user_address_space_check_selected_table(runtime->ledger, process, runtime->process_root);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (!selected_kernel_root_is_valid(runtime)) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    error = validate_selected_shared_entries(runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = validate_selected_private_descriptor(runtime, process);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return validate_selected_controller_slots(runtime, process, bindings);
}

static bool next_root_process(
    const struct kernel_objects *objects,
    size_t *cursor,
    struct process_handle *process
)
{
    size_t index;

    for (index = *cursor; index < PROCESS_CAPACITY; ++index) {
        const struct process *record =
            &objects->processes[index];

        if (
            record->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || record->address_space_root == 0
        ) {
            continue;
        }
        *process = (struct process_handle){
            .slot = (uint16_t)index,
            .generation = record->generation,
        };
        *cursor = index + 1;
        return true;
    }
    *cursor = PROCESS_CAPACITY;
    return false;
}

enum user_address_space_error user_address_space_validate_all_process_roots_locked(
    struct user_address_space_runtime_view *runtime,
    const struct kernel_objects *objects,
    const struct user_address_space_scratch_lease *lease
)
{
    VM01_WORK_HIT("vm01-root-enumeration", WORK_OWNER_KERNEL_MEMORY,
                        WORK_KIND_RECORD_VISIT, 1);
    struct process_handle process;
    size_t cursor = 0;

    while (next_root_process(objects, &cursor, &process)) {
        enum user_address_space_error error =
            user_address_space_validate_locked(runtime, lease, process, NULL);

        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_validate(
    struct process_handle process
)
{
#if !MICROS_ENABLE_KERNEL_VALIDATORS
    return (process.slot < PROCESS_CAPACITY && process.generation != 0U)
        ? USER_ADDRESS_SPACE_OK : USER_ADDRESS_SPACE_ERROR_ARGUMENT;
#else
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    TEST_WORK_HIT("boot02-root", WORK_OWNER_KERNEL_MEMORY,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    const struct frame_ownership *ledger;
    const struct kernel_objects *objects;
    const struct kernel_address_space_report *kernel_report;
    const struct process *resolved;
    struct user_address_space_runtime_view runtime;
    struct user_address_space_scratch_lease scratch;
    enum user_address_space_error error;
    uintptr_t saved_status;

    saved_status = user_address_space_runtime_lock();
    error = require_read_authority(
        &runtime,
        &ledger,
        &objects,
        &kernel_report,
        NULL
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
        NULL
    );
    release_scratch(&scratch);

done:
    (void)ledger;
    (void)objects;
    (void)kernel_report;
    (void)resolved;
    user_address_space_runtime_unlock(saved_status);
    return error;
#endif
}

static bool vm_table_plan_matches_memory(
    const struct user_address_space_vm_table_plan *plan,
    const struct kernel_address_space_report *kernel_report
)
{
    const struct user_address_space_page_table *kernel_root;
    const struct user_address_space_page_table *root;
    const struct user_address_space_page_table *middle;
    const struct user_address_space_page_table *image;
    const struct user_address_space_page_table *stack;
    struct user_address_space_vm_leaf_plan stack_leaf;
    uint64_t root_physical, middle_physical, image_physical, stack_physical;
    uint64_t expected_link;
    size_t image_count;
    size_t index;

    if (
        plan == NULL
        || kernel_report == NULL
        || plan->entry_count < SPAWN_APP_IMAGE_PAGE_MIN + 1
        || plan->entry_count
            > APPLICATION_RESIDENT_PAGE_MAX
        || plan->reserved != 0
        || plan->root_index != USER_ADDRESS_SPACE_USER_ROOT_INDEX
        || plan->image_middle_index != 0
        || plan->stack_middle_index != SV39_TABLE_ENTRY_COUNT - 1
    ) {
        return false;
    }
    root_physical = plan->table_frames[USER_ADDRESS_SPACE_VM_TABLE_ROOT];
    middle_physical = plan->table_frames[USER_ADDRESS_SPACE_VM_TABLE_LEVEL_ONE];
    image_physical = plan->table_frames[USER_ADDRESS_SPACE_VM_TABLE_IMAGE];
    stack_physical = plan->table_frames[USER_ADDRESS_SPACE_VM_TABLE_STACK];
    if (sv39_make_table_pte(middle_physical, &expected_link) != SV39_OK
        || expected_link != plan->root_pte
        || sv39_make_table_pte(image_physical, &expected_link) != SV39_OK
        || expected_link != plan->image_middle_pte
        || sv39_make_table_pte(stack_physical, &expected_link) != SV39_OK
        || expected_link != plan->stack_middle_pte) {
        return false;
    }
    image_count = plan->entry_count - 1;
    stack_leaf = plan->leaves[image_count];
    if (stack_leaf.table_role != USER_ADDRESS_SPACE_VM_TABLE_STACK
        || stack_leaf.leaf_index != SV39_TABLE_ENTRY_COUNT - 1 || stack_leaf.reserved != 0) {
        return false;
    }
    kernel_root = table_at(kernel_report->root_physical_address);
    root = table_at(root_physical);
    middle = table_at(middle_physical);
    image = table_at(image_physical);
    stack = table_at(stack_physical);
    for (index = 0; index < SV39_TABLE_ENTRY_COUNT; ++index) {
        uint64_t expected_root = index == plan->root_index
            ? plan->root_pte
            : (riscv_mmu_is_sv48() ? UINT64_C(0) : kernel_root->entries[index]);
        uint64_t expected_middle = 0;
        uint64_t expected_image = 0;
        uint64_t expected_stack = index == stack_leaf.leaf_index ? stack_leaf.pte : 0;

        if (index == plan->image_middle_index) {
            expected_middle = plan->image_middle_pte;
        } else if (index == plan->stack_middle_index) {
            expected_middle = plan->stack_middle_pte;
        }
        if (index < image_count) {
            const struct user_address_space_vm_leaf_plan *leaf = &plan->leaves[index];

            if (leaf->table_role != USER_ADDRESS_SPACE_VM_TABLE_IMAGE
                || leaf->leaf_index != index || leaf->reserved != 0) {
                return false;
            }
            expected_image = leaf->pte;
        }
        if (
            root->entries[index] != expected_root
            || middle->entries[index] != expected_middle
            || image->entries[index] != expected_image
            || stack->entries[index] != expected_stack
        ) {
            return false;
        }
    }
    return true;
}

static enum user_address_space_error collect_vm_plan_frames(
    const struct frame_ownership *ledger,
    struct frame_selection *selection,
    const struct user_address_space_vm_table_plan *plan
)
{
    size_t total = plan->entry_count + VM_LOAD_PAGE_TABLE_FRAME_COUNT;

    for (size_t index = 0; index < total; ++index) {
        struct frame_reference reference;
        uint64_t physical;
        enum frame_owner_kind kind;

        if (index < plan->entry_count) {
            struct sv39_decoded_pte leaf;

            if (sv39_decode_pte(plan->leaves[index].pte, &leaf) != SV39_OK
                || leaf.kind != SV39_PTE_LEAF
                || (leaf.permissions & SV39_PERMISSION_USER) == 0) {
                return USER_ADDRESS_SPACE_ERROR_PTE;
            }
            physical = leaf.physical_address;
            kind = FRAME_OWNER_VM_WIRED;
        } else {
            physical = plan->table_frames[index - plan->entry_count];
            kind = FRAME_OWNER_PROCESS_PAGE_TABLE;
        }
        if (frame_ownership_lookup_prevalidated(ledger, physical, &reference)
                != FRAME_OWNERSHIP_OK
            || reference.owner.kind != kind || reference.owner.slot != plan->process.slot
            || reference.owner.generation != plan->process.generation || reference.owner.reserved != 0
            || frame_selection_contains(selection, reference.frame_index)
            || !frame_selection_add(selection, reference.frame_index)) {
            return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static bool vm_owner_chain_matches_selection(
    const struct frame_ownership *ledger,
    struct process_handle process,
    const struct frame_selection *selection,
    uint64_t expected_count
)
{
    uint32_t node = ledger->process_frames[process.slot].head;

    if (selection->frame_count != expected_count) {
        return false;
    }
    for (uint64_t index = 0; index < expected_count; ++index) {
        if (node == 0 || node > ledger->managed_frame_count
            || !frame_selection_contains(selection, node - 1)) {
            return false;
        }
        node = ledger->owner_links[node - 1].next;
    }
    return node == 0;
}

enum user_address_space_error user_address_space_validate_vm_table_plan_locked(
    struct user_address_space_runtime_view *runtime,
    struct user_address_space_scratch_lease *lease,
    const struct user_address_space_vm_table_plan *plan
)
{
    VM01_WORK_HIT("vm01-memory-root", WORK_OWNER_KERNEL_MEMORY,
                        WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
    const struct process *resolved;
    enum user_address_space_error error;
    enum frame_ownership_error ownership_error;
    uint64_t count;
    uint64_t expected_count;

    if (runtime == NULL || lease == NULL || plan == NULL
        || plan->entry_count < SPAWN_APP_IMAGE_PAGE_MIN + 1
        || plan->entry_count > APPLICATION_RESIDENT_PAGE_MAX) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    error = user_address_space_runtime_require_read(runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (runtime->ownership_phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        return USER_ADDRESS_SPACE_ERROR_PHASE;
    }
    error = user_address_space_runtime_resolve_process(runtime, plan->process, false, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (resolved->address_space_root != 0
        && resolved->address_space_root != plan->table_frames[USER_ADDRESS_SPACE_VM_TABLE_ROOT]) {
        return USER_ADDRESS_SPACE_ERROR_STATE;
    }
    if (!lease->active || lease->mode != USER_ADDRESS_SPACE_SCRATCH_SELECTED
        || lease->reachable_selection == NULL || lease->release_selection == NULL
        || lease->reachable_bitmap != lease->reachable_selection->bitmap
        || lease->release_bitmap != lease->release_selection->bitmap
        || lease->frame_count != runtime->ledger->managed_frame_count
        || lease->word_count != (size_t)((lease->frame_count + 63) / 64)
        || lease->reachable_selection->frame_count != 0 || lease->reachable_selection->word_count != 0
        || lease->release_selection->frame_count != 0 || lease->release_selection->word_count != 0) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    expected_count = plan->entry_count + VM_LOAD_PAGE_TABLE_FRAME_COUNT;
    if (runtime->ledger->process_frames[plan->process.slot].count > expected_count) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    ownership_error = frame_ownership_count_process(runtime->ledger, plan->process, &count);
    if (ownership_error != FRAME_OWNERSHIP_OK) {
        return user_address_space_map_ownership_error(ownership_error);
    }
    if (count != expected_count
        || runtime->ledger->process_frames[plan->process.slot].count != expected_count) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    error = collect_vm_plan_frames(runtime->ledger, lease->reachable_selection, plan);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (!vm_owner_chain_matches_selection(runtime->ledger, plan->process,
                                          lease->reachable_selection, expected_count)) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    error = user_address_space_validate_vm_kernel_root(runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return vm_table_plan_matches_memory(plan, runtime->kernel_report)
        ? USER_ADDRESS_SPACE_OK : USER_ADDRESS_SPACE_ERROR_PTE;
}

static enum user_address_space_error bootstrap_collect_frame(
    const struct frame_ownership *ledger,
    struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    uint64_t physical_address,
    enum frame_owner_kind kind,
    bool include_tables,
    struct user_address_space_bootstrap_plan *plan
)
{
    struct frame_owner owner;
    uint64_t frame_index;

    if (
        frame_ownership_lookup(ledger, physical_address, &owner) != FRAME_OWNERSHIP_OK
        || owner.kind != kind || owner.slot != process.slot || owner.generation != process.generation
        || !frame_index_for_physical_address(ledger, physical_address, &frame_index)
        || frame_selection_contains(lease->reachable_selection, frame_index)
        || !frame_selection_add(lease->reachable_selection, frame_index)
    ) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    if (include_tables || kind == FRAME_OWNER_PROCESS_USER) {
        if (frame_selection_contains(lease->release_selection, frame_index)
            || !frame_selection_add(lease->release_selection, frame_index)) {
            return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
    }
    if (kind == FRAME_OWNER_PROCESS_USER
        && ledger->handoff_targets[frame_index] != FRAME_HANDOFF_VM_WIRED) {
        plan->wired_targets = false;
    }
    ++plan->frame_count;
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error bootstrap_collect_leaf_table(
    const struct frame_ownership *ledger,
    struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    uint64_t physical_address,
    bool include_tables,
    struct user_address_space_bootstrap_plan *plan
)
{
    const struct user_address_space_page_table *table;
    struct sv39_decoded_pte entry;
    enum user_address_space_error error;
    size_t index;

    error = bootstrap_collect_frame(
        ledger, lease, process, physical_address, FRAME_OWNER_PROCESS_PAGE_TABLE, include_tables, plan
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    table = table_at(physical_address);
    for (index = 0; index < SV39_TABLE_ENTRY_COUNT; ++index) {
        error = decode_pte(table->entries[index], &entry);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (entry.kind == SV39_PTE_ABSENT) {
            continue;
        }
        if (entry.kind != SV39_PTE_LEAF || (entry.permissions & SV39_PERMISSION_USER) == 0) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        error = bootstrap_collect_frame(
            ledger, lease, process, entry.physical_address, FRAME_OWNER_PROCESS_USER, include_tables, plan
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error bootstrap_collect_middle_table(
    const struct frame_ownership *ledger,
    struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    uint64_t physical_address,
    bool include_tables,
    struct user_address_space_bootstrap_plan *plan
)
{
    const struct user_address_space_page_table *table;
    struct sv39_decoded_pte entry;
    enum user_address_space_error error;
    size_t index;

    error = bootstrap_collect_frame(
        ledger, lease, process, physical_address, FRAME_OWNER_PROCESS_PAGE_TABLE, include_tables, plan
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    table = table_at(physical_address);
    for (index = 0; index < SV39_TABLE_ENTRY_COUNT; ++index) {
        error = decode_pte(table->entries[index], &entry);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (entry.kind == SV39_PTE_ABSENT) {
            continue;
        }
        if (entry.kind != SV39_PTE_TABLE) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        error = bootstrap_collect_leaf_table(ledger, lease, process, entry.physical_address, include_tables, plan);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return USER_ADDRESS_SPACE_OK;
}

static enum user_address_space_error bootstrap_collect_root(
    struct user_address_space_runtime_view *runtime,
    struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    bool include_tables,
    struct user_address_space_bootstrap_plan *plan
)
{
    struct user_address_space_bootstrap_plan candidate;
    const struct process *resolved;
    const struct user_address_space_page_table *root;
    struct sv39_decoded_pte entry;
    enum user_address_space_error error;

    if (runtime == NULL || lease == NULL || plan == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    error = user_address_space_runtime_require_bootstrap(runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (
        !lease->active || lease->mode != USER_ADDRESS_SPACE_SCRATCH_SELECTED
        || lease->reachable_selection == NULL || lease->release_selection == NULL
        || lease->reachable_bitmap != lease->reachable_selection->bitmap
        || lease->release_bitmap != lease->release_selection->bitmap
        || lease->frame_count != runtime->ledger->managed_frame_count
        || lease->word_count != (size_t)((lease->frame_count + 63) / 64)
        || frame_ownership_runtime_validate_metadata(runtime->objects) != FRAME_OWNERSHIP_OK
        || !frame_selection_clear(lease->reachable_selection)
        || (include_tables && !frame_selection_clear(lease->release_selection))
    ) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    error = resolve_process_with_root(runtime, process, &resolved);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    candidate.process = resolved;
    candidate.root_physical_address = resolved->address_space_root;
    candidate.frame_count = 0;
    candidate.wired_targets = true;
    error = bootstrap_collect_frame(
        runtime->ledger, lease, process, candidate.root_physical_address,
        FRAME_OWNER_PROCESS_PAGE_TABLE, include_tables, &candidate
    );
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (!selected_kernel_root_is_valid(runtime)) {
        return USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    error = validate_selected_shared_entries(runtime);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    root = table_at(candidate.root_physical_address);
    for (size_t root_index = 0; root_index < SV39_USER_ROOT_SLOT_COUNT; ++root_index) {
        error = decode_pte(root->entries[root_index], &entry);
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
        if (entry.kind == SV39_PTE_ABSENT) {
            continue;
        }
        if (entry.kind != SV39_PTE_TABLE) {
            return USER_ADDRESS_SPACE_ERROR_PTE;
        }
        error = bootstrap_collect_middle_table(
            runtime->ledger, lease, process, entry.physical_address, include_tables, &candidate
        );
        if (error != USER_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    *plan = candidate;
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_collect_bootstrap_release_locked(
    struct user_address_space_runtime_view *runtime,
    struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    struct user_address_space_bootstrap_plan *plan
)
{
    struct user_address_space_bootstrap_plan candidate;
    struct frame_owner owner;
    struct frame_owner_links links;
    uint64_t count;
    uint64_t frame_index;
    uint32_t node;
    enum frame_ownership_error ownership_error;
    enum user_address_space_error error;

    if (plan == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    error = bootstrap_collect_root(runtime, lease, process, true, &candidate);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    ownership_error = frame_ownership_count_process(runtime->ledger, process, &count);
    if (ownership_error != FRAME_OWNERSHIP_OK) {
        return user_address_space_map_ownership_error(ownership_error);
    }
    if (count != candidate.frame_count) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    node = runtime->ledger->process_frames[process.slot].head;
    for (; node != 0; node = links.next) {
        frame_index = node - 1;
        owner = runtime->ledger->owners[frame_index];
        links = runtime->ledger->owner_links[frame_index];
        if (owner.generation == process.generation
            && !frame_selection_contains(lease->reachable_selection, frame_index)) {
            return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
        }
    }
    *plan = candidate;
    return USER_ADDRESS_SPACE_OK;
}

enum user_address_space_error
user_address_space_collect_bootstrap_handoff_locked(
    struct user_address_space_runtime_view *runtime,
    struct user_address_space_scratch_lease *lease,
    struct process_handle process,
    uint64_t expected_owned_frames,
    struct user_address_space_bootstrap_plan *plan
)
{
    struct user_address_space_bootstrap_plan candidate;
    enum user_address_space_error error;

    if (plan == NULL) {
        return USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    error = bootstrap_collect_root(runtime, lease, process, false, &candidate);
    if (error != USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (candidate.frame_count != expected_owned_frames) {
        return USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    }
    *plan = candidate;
    return USER_ADDRESS_SPACE_OK;
}
