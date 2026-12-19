#include "kernel/tests/execution/user_execution_test_internal.h"

#include "micros/kernel_object_runtime.h"
#include "micros/scheduler.h"

static bool release_completed_thread(
    struct user_execution_test_context *context,
    struct micros_kernel_objects *objects
)
{
    struct micros_user_context observed;

    return (
        context->test_state == USER_EXECUTION_TEST_SUPERVISOR
        && user_execution_inspect(
            context->test_thread,
            &observed
        ) == USER_EXECUTION_OK
        && observed.a0 == UINT64_C(0x0000000000000abd)
        && observed.a7 == 2
        && observed.sepc
            == user_execution_test_user_address_of(
                micros_user_execution_payload_second_ecall
            )
        && thread_scheduler_remove(
            objects,
            context->test_thread
        ) == KERNEL_OBJECT_OK
        && user_execution_detach(context->test_thread)
            == USER_EXECUTION_OK
        && thread_release(objects, context->test_thread)
            == KERNEL_OBJECT_OK
    );
}

static bool create_replacement_thread(
    struct user_execution_test_context *context,
    struct micros_kernel_objects *objects
)
{
    user_execution_test_fill_stack(
        context->kernel_stack_bottom,
        UINT64_C(0xa5a5a5a5a5a5a5a5)
    );
    user_execution_test_fill_stack(
        context->second_kernel_stack_bottom,
        UINT64_C(0x5a5a5a5a5a5a5a5a)
    );
    return (
        thread_create(
            objects,
            context->test_process,
            &context->replacement_thread
        ) == KERNEL_OBJECT_OK
        && context->replacement_thread.slot
            == context->test_thread.slot
        && context->replacement_thread.generation
            == context->test_thread.generation + 1
    );
}

static bool stale_thread_operations_are_rejected(
    struct user_execution_test_context *context
)
{
    struct micros_user_context observed;
    struct micros_user_context unchanged;

    user_execution_test_fill_context_pattern(
        &unchanged,
        UINT64_C(0xdead0000)
    );
    user_execution_test_copy_bytes(
        &observed,
        &unchanged,
        sizeof(observed)
    );
    return (
        user_execution_test_snapshot_prepare_state(context)
        && user_execution_prepare(
            context->test_thread,
            &context->initial_context
        ) == USER_EXECUTION_ERROR_STALE
        && user_execution_inspect(
            context->test_thread,
            &observed
        ) == USER_EXECUTION_ERROR_STALE
        && user_execution_test_bytes_equal(
            &observed,
            &unchanged,
            sizeof(observed)
        )
        && user_execution_detach(context->test_thread)
            == USER_EXECUTION_ERROR_STALE
        && user_execution_test_prepare_state_matches(context)
    );
}

static bool replacement_thread_lifecycle_is_valid(
    struct user_execution_test_context *context,
    struct micros_kernel_objects *objects
)
{
    return (
        user_execution_prepare(
            context->replacement_thread,
            &context->initial_context
        ) == USER_EXECUTION_OK
        && user_execution_test_stack_has_value(
            context->kernel_stack_bottom,
            0
        )
        && user_execution_detach(
            context->replacement_thread
        ) == USER_EXECUTION_OK
        && thread_release(
            objects,
            context->replacement_thread
        ) == KERNEL_OBJECT_OK
    );
}

static bool second_thread_is_released(
    struct user_execution_test_context *context,
    struct micros_kernel_objects *objects
)
{
    return (
        user_execution_detach(context->second_thread)
            == USER_EXECUTION_OK
        && thread_release(objects, context->second_thread)
            == KERNEL_OBJECT_OK
    );
}

static bool second_process_is_released(
    struct user_execution_test_context *context,
    struct micros_kernel_objects *objects
)
{
    uint64_t released;

    return (
        user_address_space_release_page(
            context->second_process,
            USER_EXECUTION_TEST_CODE_VIRTUAL_ADDRESS,
            &released
        ) == USER_ADDRESS_SPACE_OK
        && released == context->second_code_physical_address
        && user_address_space_release_page(
            context->second_process,
            USER_EXECUTION_TEST_STACK_VIRTUAL_ADDRESS,
            &released
        ) == USER_ADDRESS_SPACE_OK
        && released == context->second_stack_physical_address
        && user_address_space_destroy(context->second_process)
            == USER_ADDRESS_SPACE_OK
        && process_release(objects, context->second_process)
            == KERNEL_OBJECT_OK
    );
}

static bool test_process_is_released(
    struct user_execution_test_context *context,
    struct micros_kernel_objects *objects
)
{
    uint64_t released;

    return (
        user_address_space_release_page(
            context->test_process,
            USER_EXECUTION_TEST_CODE_VIRTUAL_ADDRESS,
            &released
        ) == USER_ADDRESS_SPACE_OK
        && released == context->code_physical_address
        && user_address_space_release_page(
            context->test_process,
            USER_EXECUTION_TEST_STACK_VIRTUAL_ADDRESS,
            &released
        ) == USER_ADDRESS_SPACE_OK
        && released == context->stack_physical_address
        && user_address_space_destroy(context->test_process)
            == USER_ADDRESS_SPACE_OK
        && frame_ownership_runtime_release_process(
            objects,
            context->test_process
        ) == KERNEL_OBJECT_OK
    );
}

static bool baseline_is_restored(
    const struct user_execution_test_context *context,
    const struct micros_frame_ownership *ledger,
    struct micros_kernel_objects *objects
)
{
    return (
        ledger->owned_frame_count == context->baseline_owned
        && ledger->allocator->free_frame_count
            == context->baseline_free
        && kernel_objects_validate(objects)
            == KERNEL_OBJECT_OK
        && frame_ownership_runtime_validate(objects)
            == FRAME_OWNERSHIP_OK
    );
}

bool user_execution_test_finish(
    struct user_execution_test_context *context
)
{
    const struct micros_frame_ownership *ledger =
        frame_ownership_runtime_ledger();
    struct micros_kernel_objects *objects =
        kernel_object_runtime_test_registry();

    return (
        context != NULL
        && ledger != NULL
        && objects != NULL
        && release_completed_thread(context, objects)
        && create_replacement_thread(context, objects)
        && stale_thread_operations_are_rejected(context)
        && replacement_thread_lifecycle_is_valid(context, objects)
        && second_thread_is_released(context, objects)
        && second_process_is_released(context, objects)
        && test_process_is_released(context, objects)
        && baseline_is_restored(context, ledger, objects)
    );
}
