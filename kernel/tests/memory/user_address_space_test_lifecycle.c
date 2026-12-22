#include "kernel/tests/memory/user_address_space_test_internal.h"

#include "arch/riscv64/mmu.h"
#include "micros/kernel_object_runtime.h"
#include "micros/sv39.h"

static uint32_t user_permissions(void)
{
    return (SV39_PERMISSION_READ | SV39_PERMISSION_WRITE);
}

bool user_address_space_test_create_roots(
    struct user_address_space_test_context *context
)
{
    return (
        context != NULL
        && process_create(
               context->objects,
               &context->process_one
           ) == KERNEL_OBJECT_OK
        && process_create(
               context->objects,
               &context->process_two
           ) == KERNEL_OBJECT_OK
        && user_address_space_create(context->process_one)
            == USER_ADDRESS_SPACE_OK
        && user_address_space_create(context->process_two)
            == USER_ADDRESS_SPACE_OK
    );
}

bool user_address_space_test_last_page_lifecycle(
    struct user_address_space_test_context *context
)
{
    uint64_t baseline_free;
    uint64_t baseline_owned;
    uint64_t baseline_process_owned;
    uint64_t observed_process_owned;
    uint64_t allocated_frame;
    uint64_t lookup_frame = UINT64_MAX;
    uint64_t released_frame;
    uint32_t lookup_permissions = UINT32_MAX;

    const size_t top_root_index = user_address_space_test_root_index(
        USER_VIRTUAL_END - SV39_PAGE_SIZE
    );

    if (context == NULL) {
        return false;
    }
    baseline_free = context->ledger->allocator->free_frame_count;
    baseline_owned = context->ledger->owned_frame_count;
    if (frame_ownership_count_process(
            context->ledger,
            context->process_one,
            &baseline_process_owned
        ) != FRAME_OWNERSHIP_OK
        || user_address_space_test_table_at(
               context->process_one_root
           )
                ->entries[top_root_index]
            != 0
        || user_address_space_allocate_page(
               context->process_one,
               USER_VIRTUAL_END - SV39_PAGE_SIZE,
               user_permissions(),
               &allocated_frame
           ) != USER_ADDRESS_SPACE_OK
        || user_address_space_lookup(
               context->process_one,
               USER_VIRTUAL_END - SV39_PAGE_SIZE,
               &lookup_frame,
               &lookup_permissions
           ) != USER_ADDRESS_SPACE_OK
        || lookup_frame != allocated_frame
        || lookup_permissions != user_permissions()
        || user_address_space_release_page(
               context->process_one,
               USER_VIRTUAL_END - SV39_PAGE_SIZE,
               &released_frame
           ) != USER_ADDRESS_SPACE_OK
        || released_frame != allocated_frame) {
        return false;
    }
    return (
        context->ledger->allocator->free_frame_count == baseline_free
        && context->ledger->owned_frame_count == baseline_owned
        && frame_ownership_count_process(
               context->ledger,
               context->process_one,
               &observed_process_owned
           ) == FRAME_OWNERSHIP_OK
        && observed_process_owned == baseline_process_owned
        && user_address_space_test_table_at(
               context->process_one_root
           )
                ->entries[top_root_index]
            == 0
        && user_address_space_validate(context->process_one)
            == USER_ADDRESS_SPACE_OK
    );
}

static bool stale_create_is_rejected(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_runtime(
            context,
            context->replacement_process,
            USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS
        )
        && user_address_space_create(context->process_one)
            == USER_ADDRESS_SPACE_ERROR_STALE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool stale_destroy_is_rejected(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_runtime(
            context,
            context->replacement_process,
            USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS
        )
        && user_address_space_destroy(context->process_one)
            == USER_ADDRESS_SPACE_ERROR_STALE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool stale_allocate_is_rejected(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    uint64_t physical_address = UINT64_C(0xfeedfacefeedface);

    return (
        user_address_space_test_snapshot_runtime(
            context,
            context->replacement_process,
            USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS
        )
        && user_address_space_allocate_page(
               context->process_one,
               USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS,
               user_permissions(),
               &physical_address
           ) == USER_ADDRESS_SPACE_ERROR_STALE
        && physical_address == UINT64_C(0xfeedfacefeedface)
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool stale_release_is_rejected(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    uint64_t physical_address = UINT64_C(0xfeedfacefeedface);

    return (
        user_address_space_test_snapshot_runtime(
            context,
            context->replacement_process,
            USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS
        )
        && user_address_space_release_page(
               context->process_one,
               USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS,
               &physical_address
           ) == USER_ADDRESS_SPACE_ERROR_STALE
        && physical_address == UINT64_C(0xfeedfacefeedface)
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool stale_lookup_is_rejected(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    uint64_t physical_address = UINT64_C(0xfeedfacefeedface);
    uint32_t permissions = UINT32_MAX;

    return (
        user_address_space_test_snapshot_runtime(
            context,
            context->replacement_process,
            USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS
        )
        && user_address_space_lookup(
               context->process_one,
               USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS,
               &physical_address,
               &permissions
           ) == USER_ADDRESS_SPACE_ERROR_STALE
        && physical_address == UINT64_C(0xfeedfacefeedface)
        && permissions == UINT32_MAX
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool stale_validate_is_rejected(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_runtime(
            context,
            context->replacement_process,
            USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS
        )
        && user_address_space_validate(context->process_one)
            == USER_ADDRESS_SPACE_ERROR_STALE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool stale_activate_is_rejected(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_runtime(
            context,
            context->replacement_process,
            USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS
        )
        && user_address_space_activate(context->process_one)
            == USER_ADDRESS_SPACE_ERROR_STALE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool stale_operations_are_rejected(
    struct user_address_space_test_context *context
)
{
    uint64_t expected_satp = user_address_space_test_read_satp();

    return (
        stale_create_is_rejected(context, expected_satp)
        && stale_destroy_is_rejected(context, expected_satp)
        && stale_allocate_is_rejected(context, expected_satp)
        && stale_release_is_rejected(context, expected_satp)
        && stale_lookup_is_rejected(context, expected_satp)
        && stale_validate_is_rejected(context, expected_satp)
        && stale_activate_is_rejected(context, expected_satp)
    );
}

bool user_address_space_test_destroy_and_reuse(
    struct user_address_space_test_context *context
)
{
    if (context == NULL
        || thread_create(
               context->objects,
               context->process_one,
               &context->thread
           ) != KERNEL_OBJECT_OK
        || !user_address_space_test_snapshot_runtime(
            context,
            context->process_one,
            USER_ADDRESS_SPACE_TEST_REUSE_VIRTUAL_ADDRESS
        )
        || user_address_space_destroy(context->process_one)
            != USER_ADDRESS_SPACE_ERROR_STATE
        || !user_address_space_test_snapshot_matches(context)
        || thread_release(context->objects, context->thread)
            != KERNEL_OBJECT_OK
        || user_address_space_destroy(context->process_one)
            != USER_ADDRESS_SPACE_OK) {
        return false;
    }
    user_address_space_test_fill_page(
        context->process_one_root,
        UINT64_C(0xa5a5a5a5a5a5a5a5)
    );
    if (frame_ownership_runtime_release_process(
            context->objects,
            context->process_one
        ) != KERNEL_OBJECT_OK
        || process_create(
               context->objects,
               &context->replacement_process
           ) != KERNEL_OBJECT_OK
        || context->replacement_process.slot
            != context->process_one.slot
        || context->replacement_process.generation
            != context->process_one.generation + 1
        || user_address_space_create(
               context->replacement_process
           ) != USER_ADDRESS_SPACE_OK
        || !user_address_space_test_root_matches_kernel(
            context,
            context->replacement_process,
            &context->replacement_root
        )
        || context->replacement_root != context->process_one_root) {
        return false;
    }
    return stale_operations_are_rejected(context);
}

bool user_address_space_test_enter_handoff(
    struct user_address_space_test_context *context
)
{
    uint64_t released_frame;

    return (
        context != NULL
        && user_address_space_release_page(
               context->process_two,
               USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS,
               &released_frame
           ) == USER_ADDRESS_SPACE_OK
        && released_frame == context->process_two_frame
        && user_address_space_destroy(context->process_two)
            == USER_ADDRESS_SPACE_OK
        && frame_ownership_runtime_release_process(
               context->objects,
               context->process_two
           ) == KERNEL_OBJECT_OK
        && user_address_space_destroy(
               context->replacement_process
           ) == USER_ADDRESS_SPACE_OK
        && context->ledger->owned_frame_count == context->baseline_owned
        && context->ledger->allocator->free_frame_count
            == context->baseline_free
        && frame_ownership_runtime_validate(context->objects)
            == FRAME_OWNERSHIP_OK
        && frame_ownership_runtime_complete_handoff(
               context->objects
           ) == FRAME_OWNERSHIP_OK
    );
}

static bool post_handoff_create_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_create(
               context->replacement_process
           ) == USER_ADDRESS_SPACE_ERROR_PHASE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_translate_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    uint64_t physical_address = UINT64_C(0xfeedfacefeedface);
    uint32_t permissions = UINT32_MAX;
    size_t contiguous_bytes = SIZE_MAX;

    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_translate(
               context->replacement_process,
               USER_VIRTUAL_END,
               &physical_address,
               &permissions,
               &contiguous_bytes
           ) == USER_ADDRESS_SPACE_ERROR_STATE
        && physical_address == UINT64_C(0xfeedfacefeedface)
        && permissions == UINT32_MAX && contiguous_bytes == SIZE_MAX
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_destroy_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_destroy(
               context->replacement_process
           ) == USER_ADDRESS_SPACE_ERROR_PHASE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_allocate_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    uint64_t physical_address = UINT64_C(0xfeedfacefeedface);

    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_allocate_page(
               context->replacement_process,
               USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS,
               user_permissions(),
               &physical_address
           ) == USER_ADDRESS_SPACE_ERROR_PHASE
        && physical_address == UINT64_C(0xfeedfacefeedface)
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_release_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    uint64_t physical_address = UINT64_C(0xfeedfacefeedface);

    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_release_page(
               context->replacement_process,
               USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS,
               &physical_address
           ) == USER_ADDRESS_SPACE_ERROR_PHASE
        && physical_address == UINT64_C(0xfeedfacefeedface)
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_lookup_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    uint64_t physical_address = UINT64_C(0xfeedfacefeedface);
    uint32_t permissions = UINT32_MAX;

    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_lookup(
               context->replacement_process,
               USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS,
               &physical_address,
               &permissions
           ) == USER_ADDRESS_SPACE_ERROR_STATE
        && physical_address == UINT64_C(0xfeedfacefeedface)
        && permissions == UINT32_MAX
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_validate_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_validate(
               context->replacement_process
           ) == USER_ADDRESS_SPACE_ERROR_STATE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_activate_is_revoked(
    struct user_address_space_test_context *context,
    uint64_t expected_satp
)
{
    return (
        user_address_space_test_snapshot_core(context)
        && user_address_space_activate(
               context->replacement_process
           ) == USER_ADDRESS_SPACE_ERROR_STATE
        && user_address_space_test_snapshot_matches(context)
        && user_address_space_test_read_satp() == expected_satp
    );
}

static bool post_handoff_kernel_activation_works(
    struct user_address_space_test_context *context
)
{
    return (
        context->kernel_report != NULL
        && user_address_space_test_snapshot_core(context)
        && user_address_space_activate_kernel()
            == USER_ADDRESS_SPACE_OK
        && user_address_space_test_read_satp()
            == riscv_mmu_expected_satp(
                context->kernel_report->root_physical_address
            )
        && user_address_space_test_snapshot_matches(context)
    );
}

bool user_address_space_test_post_handoff_revocation(
    struct user_address_space_test_context *context
)
{
    uint64_t expected_satp;

    if (context == NULL) {
        return false;
    }
    expected_satp = user_address_space_test_read_satp();
    return (
        post_handoff_create_is_revoked(context, expected_satp)
        && post_handoff_translate_is_revoked(context, expected_satp)
        && post_handoff_destroy_is_revoked(context, expected_satp)
        && post_handoff_allocate_is_revoked(context, expected_satp)
        && post_handoff_release_is_revoked(context, expected_satp)
        && post_handoff_lookup_is_revoked(context, expected_satp)
        && post_handoff_validate_is_revoked(context, expected_satp)
        && post_handoff_activate_is_revoked(context, expected_satp)
        && post_handoff_kernel_activation_works(context)
    );
}

bool user_address_space_test_finish_lifecycle(
    struct user_address_space_test_context *context
)
{
    return (
        context != NULL
        && frame_ownership_runtime_release_process(
               context->objects,
               context->replacement_process
           ) == KERNEL_OBJECT_OK
        && context->objects->live_process_count == 0
        && kernel_objects_validate(context->objects)
            == KERNEL_OBJECT_OK
        && frame_ownership_runtime_validate(context->objects)
            == FRAME_OWNERSHIP_OK
    );
}
