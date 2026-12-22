#include "tests/host/vfs_core_test_fixture.h"
#include "tests/host/vfs_test_suites.h"

#include <stdio.h>
#include <string.h>

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static const uint8_t input[] = "ok\n";
static const uint8_t output[] = "hello";

struct console_write_case {
    struct vfs_request request;
};

static bool delayed_read_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    grant_t destination;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        NULL,
        16
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 16;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_READ_WAIT_COMPLETION
        && context->state.tty_page_owner
            == VFS_PAGE_TTY_READ
        && context->fixture.backend_grant_count == 1
        && context->state.next_tty_request_id == 2
    );
    struct vfs_request control = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
    struct termios_wire attributes = {.c_lflag = TERMIOS_ICANON};

    control.command = VFS_TTY_IOCTL_TCSETS;
    control.count = sizeof(attributes);
    control.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
        (const uint8_t *)&attributes, control.count
    );
    EXPECT_TRUE(vfs_handle_request(&context->state, &control, &context->fixture.io, &action)
                == VFS_CORE_OK && action.result == VFS_RESULT_OK
                && action.transferred_count == 0
                && context->state.next_tty_request_id == 2 && context->fixture.backend_grant_count == 1);
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_CLOSE
    );
    selected.descriptor = 2;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.result == VFS_RESULT_BUSY
    );
    selected.descriptor = VFS_DESCRIPTOR_CAPACITY;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.result == VFS_RESULT_DESCRIPTOR
    );
    EXPECT_TRUE(
        vfs_test_fixture_complete_read(
            &context->fixture,
            input,
            sizeof(input) - 1
        )
        && vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.active
        && action.request_type == VFS_MESSAGE_READ
        && action.result == VFS_RESULT_OK
        && action.transferred_count == sizeof(input) - 1
        && action.position == 0
        && memcmp(
            vfs_test_fixture_application_bytes(
                &context->fixture,
                destination
            ),
            input,
            sizeof(input) - 1
        ) == 0
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && context->fixture.backend_grant_count == 0
    );
    return true;
}

static bool prequeued_read_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    grant_t destination;

    EXPECT_TRUE(
        vfs_core_test_initialize_full(context)
        && vfs_test_fixture_queue_input(
            &context->fixture,
            input,
            sizeof(input) - 1
        )
    );
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        NULL,
        16
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 16;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_READ_WAIT_COMPLETION
        && !context->fixture.pending_read.active
        && context->fixture.read_completion.active
        && vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.active
        && action.transferred_count == sizeof(input) - 1
        && memcmp(
            vfs_test_fixture_application_bytes(
                &context->fixture,
                destination
            ),
            input,
            sizeof(input) - 1
        ) == 0
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && context->fixture.backend_grant_count == 0
    );
    return true;
}

static bool direct_write_completion_is_exact(
    struct vfs_core_test_context *context,
    struct console_write_case *test_case
)
{
    struct vfs_result_action action;
    struct vfs_result_action action_snapshot;
    grant_t source;

    source = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_READ,
        output,
        sizeof(output) - 1
    );
    test_case->request = vfs_core_test_request(
        context,
        VFS_MESSAGE_WRITE
    );
    test_case->request.descriptor = 1;
    test_case->request.grant = source;
    test_case->request.count = sizeof(output) - 1;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &test_case->request,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        && context->fixture.backend_grant_count == 1
        && context->state.pending_ops[0].tty_grant != GRANT_NONE
        && context->state.tty_page_owner != VFS_PAGE_FREE
        && context->state.next_tty_request_id == 3
        && context->fixture.tty_output_length
            == sizeof(output) - 1
        && memcmp(
            context->fixture.tty_output,
            output,
            sizeof(output) - 1
        ) == 0
    );
    memset(&action, UINT8_C(0xa5), sizeof(action));
    action_snapshot = action;
    context->snapshot = context->state;
    EXPECT_TRUE(
        vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION
                | TTY_EVENT_WRITABLE,
            &context->fixture.io,
            &action
        ) == VFS_CORE_ERROR_INVARIANT
        && memcmp(
            &context->state,
            &context->snapshot,
            sizeof(context->state)
        ) == 0
        && memcmp(
            &action,
            &action_snapshot,
            sizeof(action)
        ) == 0
    );
    EXPECT_TRUE(
        vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.active
        && action.request_type == VFS_MESSAGE_WRITE
        && action.result == VFS_RESULT_OK
        && action.transferred_count == sizeof(output) - 1
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && context->fixture.backend_grant_count == 0
    );
    return true;
}

static bool deferred_write_completion_is_exact(
    struct vfs_core_test_context *context,
    const struct console_write_case *test_case
)
{
    struct vfs_result_action action;
    uint64_t events;

    context->fixture.defer_tty_write = true;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &test_case->request,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        && context->fixture.backend_grant_count == 1
        && context->state.next_tty_request_id == 4
        && context->fixture.pending_write.active
    );
    events = vfs_test_fixture_drain_output(&context->fixture);
    context->snapshot = context->state;
    EXPECT_TRUE(
        events == TTY_EVENT_COMPLETION
        && vfs_handle_tty_notification(
            &context->state,
            events | TTY_EVENT_WRITABLE,
            &context->fixture.io,
            &action
        ) == VFS_CORE_ERROR_INVARIANT
        && memcmp(
            &context->state,
            &context->snapshot,
            sizeof(context->state)
        ) == 0
        && context->fixture.backend_grant_count == 1
        && context->state.next_tty_request_id == 4
        && vfs_handle_tty_notification(
            &context->state,
            events,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.active
        && action.transferred_count == sizeof(output) - 1
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && context->fixture.backend_grant_count == 0
        && context->state.next_tty_request_id == 4
    );
    return true;
}

static bool detach_before_read_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    enum vfs_trusted_result trusted_result;
    grant_t destination;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        NULL,
        8
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 8;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && vfs_detach(
            &context->state,
            context->application_endpoint,
            &context->fixture.io,
            &trusted_result
        ) == VFS_CORE_OK
        && trusted_result == VFS_TRUSTED_OK
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && context->fixture.backend_grant_count == 0
        && context->state.vnodes[0].local_reference_count == 1
    );
    return true;
}

static bool detach_after_read_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    enum vfs_trusted_result trusted_result;
    grant_t destination;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        NULL,
        8
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 8;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && vfs_test_fixture_complete_read(
            &context->fixture,
            input,
            sizeof(input) - 1
        )
        && vfs_detach(
            &context->state,
            context->application_endpoint,
            &context->fixture.io,
            &trusted_result
        ) == VFS_CORE_OK
        && trusted_result == VFS_TRUSTED_PENDING
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
        && context->fixture.backend_grant_count == 0
        && vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && vfs_state_validate(&context->state)
            == VFS_CORE_OK
    );
    return true;
}

static bool detach_during_write_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    enum vfs_trusted_result trusted_result;
    grant_t source;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    source = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_READ,
        output,
        sizeof(output) - 1
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_WRITE
    );
    selected.descriptor = 1;
    selected.grant = source;
    selected.count = sizeof(output) - 1;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        && vfs_detach(
            &context->state,
            context->application_endpoint,
            &context->fixture.io,
            &trusted_result
        ) == VFS_CORE_OK
        && trusted_result == VFS_TRUSTED_PENDING
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
        && context->fixture.backend_grant_count == 0
        && context->state.vnodes[0].local_reference_count == 1
        && vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
    );
    return true;
}

static bool detach_during_pending_write_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    enum vfs_trusted_result trusted_result;
    grant_t source;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    context->fixture.tty_output_busy = true;
    context->fixture.defer_tty_write = true;
    source = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_READ,
        output,
        sizeof(output) - 1
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_WRITE
    );
    selected.descriptor = 1;
    selected.grant = source;
    selected.count = sizeof(output) - 1;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        && context->fixture.pending_write.active
        && vfs_detach(
            &context->state,
            context->application_endpoint,
            &context->fixture.io,
            &trusted_result
        ) == VFS_CORE_OK
        && trusted_result == VFS_TRUSTED_OK
        && context->state.pending_ops[0].state
            == VFS_PENDING_NONE
        && context->fixture.backend_grant_count == 0
        && context->state.next_tty_request_id == 2
        && !context->fixture.pending_write.active
        && context->fixture.tty_output_busy
    );
    return true;
}

static bool exit_before_read_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    struct vfs_control_request exit;
    struct vfs_control_result_action control_action;
    grant_t destination;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        NULL,
        8
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 8;
    exit = vfs_core_test_exit_request(
        context,
        context->application_endpoint
    );
    EXPECT_TRUE(
        destination != GRANT_NONE
        && vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && vfs_handle_control(
            &context->state,
            &exit,
            &context->fixture.io,
            &control_action
        ) == VFS_CORE_OK
        && vfs_core_test_control_action_is_exact(
            &control_action,
            &exit,
            VFS_CONTROL_RESULT_OK
        )
        && context->state.pending_ops[0].state
            == VFS_PENDING_NONE
        && context->fixture.backend_grant_count == 0
        && !vfs_core_test_state_names_endpoint(
            &context->state,
            context->application_endpoint
        )
    );
    return true;
}

static bool exit_after_read_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    struct vfs_control_request exit;
    struct vfs_control_result_action control_action;
    grant_t destination;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        NULL,
        8
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 8;
    exit = vfs_core_test_exit_request(
        context,
        context->application_endpoint
    );
    EXPECT_TRUE(
        destination != GRANT_NONE
        && vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && vfs_test_fixture_complete_read(
            &context->fixture,
            input,
            sizeof(input) - 1
        )
        && vfs_handle_control(
            &context->state,
            &exit,
            &context->fixture.io,
            &control_action
        ) == VFS_CORE_OK
        && vfs_core_test_control_action_is_exact(
            &control_action,
            &exit,
            VFS_CONTROL_RESULT_OK
        )
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
        && context->state.pending_ops[0].endpoint == 0
        && context->fixture.backend_grant_count == 0
        && !vfs_core_test_state_names_endpoint(
            &context->state,
            context->application_endpoint
        )
        && vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state
            == VFS_PENDING_NONE
    );
    return true;
}

static bool exit_during_write_completion_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    struct vfs_control_request exit;
    struct vfs_control_result_action control_action;
    grant_t source;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    source = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_READ,
        output,
        sizeof(output) - 1
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_WRITE
    );
    selected.descriptor = 1;
    selected.grant = source;
    selected.count = sizeof(output) - 1;
    exit = vfs_core_test_exit_request(
        context,
        context->application_endpoint
    );
    EXPECT_TRUE(
        source != GRANT_NONE
        && vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        && vfs_handle_control(
            &context->state,
            &exit,
            &context->fixture.io,
            &control_action
        ) == VFS_CORE_OK
        && vfs_core_test_control_action_is_exact(
            &control_action,
            &exit,
            VFS_CONTROL_RESULT_OK
        )
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
        && context->state.pending_ops[0].endpoint == 0
        && !vfs_core_test_state_names_endpoint(
            &context->state,
            context->application_endpoint
        )
        && vfs_handle_tty_notification(
            &context->state,
            TTY_EVENT_COMPLETION,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state
            == VFS_PENDING_NONE
    );
    return true;
}

static bool exit_during_pending_write_is_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    struct vfs_control_request exit;
    struct vfs_control_result_action control_action;
    grant_t source;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    context->fixture.tty_output_busy = true;
    context->fixture.defer_tty_write = true;
    source = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_READ,
        output,
        sizeof(output) - 1
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_WRITE
    );
    selected.descriptor = 1;
    selected.grant = source;
    selected.count = sizeof(output) - 1;
    exit = vfs_core_test_exit_request(
        context,
        context->application_endpoint
    );
    EXPECT_TRUE(
        source != GRANT_NONE
        && vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        && context->fixture.backend_grant_count == 1
        && vfs_handle_control(
            &context->state,
            &exit,
            &context->fixture.io,
            &control_action
        ) == VFS_CORE_OK
        && vfs_core_test_control_action_is_exact(
            &control_action,
            &exit,
            VFS_CONTROL_RESULT_OK
        )
        && context->state.pending_ops[0].state
            == VFS_PENDING_NONE
        && context->state.pending_ops[0].endpoint == 0
        && context->fixture.backend_grant_count == 0
        && !context->fixture.pending_write.active
        && context->fixture.tty_output_busy
        && !vfs_core_test_state_names_endpoint(
            &context->state,
            context->application_endpoint
        )
    );
    return true;
}

bool vfs_core_console_exit_cleanup_run(
    struct vfs_core_test_context *context
)
{
    return (
        exit_before_read_completion_is_exact(context)
        && exit_after_read_completion_is_exact(context)
        && exit_during_write_completion_is_exact(context)
        && exit_during_pending_write_is_exact(context)
    );
}

static bool grant_and_request_id_failures_are_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request selected;
    struct vfs_result_action action;
    grant_t destination;
    grant_t source;
    size_t tty_calls;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_READ,
        NULL,
        8
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 8;
    tty_calls = context->fixture.tty_calls;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.result == VFS_RESULT_GRANT
        && context->fixture.tty_calls == tty_calls
    );
    context->state.next_tty_request_id = 0;
    source = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        output,
        sizeof(output) - 1
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_WRITE
    );
    selected.descriptor = 1;
    selected.grant = source;
    selected.count = sizeof(output) - 1;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.result == VFS_RESULT_GRANT
        && context->fixture.tty_calls == tty_calls
    );
    source = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_READ,
        output,
        sizeof(output) - 1
    );
    selected.grant = source;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.result == VFS_RESULT_NO_SPACE
        && context->fixture.tty_calls == tty_calls
    );
    destination = vfs_test_fixture_add_application_grant(
        &context->fixture,
        context->application_endpoint,
        GRANT_PERMISSION_WRITE,
        NULL,
        8
    );
    selected = vfs_core_test_request(
        context,
        VFS_MESSAGE_READ
    );
    selected.descriptor = 0;
    selected.grant = destination;
    selected.count = 8;
    EXPECT_TRUE(
        vfs_handle_request(
            &context->state,
            &selected,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.result == VFS_RESULT_NO_SPACE
        && context->fixture.tty_calls == tty_calls
    );
    return true;
}

static bool nonblocking_console_read_releases_grant(struct vfs_core_test_context *context)
{
    struct vfs_result_action action;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    struct vfs_request request = vfs_core_test_request(context, VFS_MESSAGE_READ);

    request.flags = VFS_READ_FLAG_NONBLOCK;
    request.count = 8;
    request.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, request.count
    );
    EXPECT_TRUE(vfs_handle_request(&context->state, &request, &context->fixture.io, &action)
                == VFS_CORE_OK);
    EXPECT_TRUE(action.active && action.reply_token == request.reply_token && action.result == VFS_RESULT_AGAIN
                && context->state.pending_ops[0].state == VFS_PENDING_NONE
                && context->state.backend_page_owner == VFS_PAGE_FREE
                && !context->fixture.pending_read.active && context->fixture.backend_grant_count == 0);
    return true;
}

static bool multi_pending_tty_and_cross_process_io_is_exact(
    struct vfs_core_test_context *context
)
{
    endpoint_t peers[VFS_PENDING_OPERATION_CAPACITY + 1];
    grant_t grants[VFS_PENDING_OPERATION_CAPACITY + 1];
    struct vfs_request req;
    struct vfs_result_action action;
    enum vfs_trusted_result attached;
    size_t active_slot;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    /* Attach 33 distinct processes (ep[0] is context->application_endpoint). */
    peers[0] = context->application_endpoint;
    for (size_t i = 1; i <= VFS_PENDING_OPERATION_CAPACITY; ++i) {
        peers[i] = UINT32_C(0x00001010) + (uint32_t)i;
        EXPECT_TRUE(
            vfs_attach_console(&context->state, peers[i], 0, &attached) == VFS_CORE_OK
            && attached == VFS_TRUSTED_OK
        );
    }

    /* 1. peers[0] blocks on /dev/console read (owns tty_page; backend_page stays FREE). */
    grants[0] = vfs_test_fixture_add_application_grant(
        &context->fixture, peers[0], GRANT_PERMISSION_WRITE, NULL, 8
    );
    req = vfs_core_test_request(context, VFS_MESSAGE_READ);
    req.source = peers[0];
    req.reply_token = UINT64_C(0x5000);
    req.descriptor = 0;
    req.grant = grants[0];
    req.count = 8;
    EXPECT_TRUE(
        vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
        && !action.active
        && context->state.tty_page_owner == VFS_PAGE_TTY_READ
        && context->state.backend_page_owner == VFS_PAGE_FREE
    );

    /* 2. Cross-process concurrency: while peers[0] is blocked on TTY, peers[1] opens,
     *    writes, reads, and closes a regular file with ZERO VFS_RESULT_BUSY! */
    {
        static const uint8_t path[] = "/concurrent";
        static const uint8_t payload[] = "hello32";
        grant_t pg = vfs_test_fixture_add_application_grant(
            &context->fixture, peers[1], GRANT_PERMISSION_READ, path, sizeof(path)
        );
        grant_t wg = vfs_test_fixture_add_application_grant(
            &context->fixture, peers[1], GRANT_PERMISSION_READ, payload, sizeof(payload) - 1
        );
        grant_t rg = vfs_test_fixture_add_application_grant(
            &context->fixture, peers[1], GRANT_PERMISSION_WRITE, NULL, 8
        );
        uint32_t fd;

        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = peers[1];
        req.reply_token = UINT64_C(0x5050);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE;
        req.mode = 0644;
        req.grant = pg;
        req.path_length = sizeof(path);
        EXPECT_TRUE(
            vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
            && action.active && action.result == VFS_RESULT_OK
        );
        fd = action.descriptor;

        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = peers[1];
        req.reply_token = UINT64_C(0x5051);
        req.descriptor = fd;
        req.grant = wg;
        req.count = sizeof(payload) - 1;
        EXPECT_TRUE(
            vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
            && action.active && action.result == VFS_RESULT_OK
            && action.transferred_count == sizeof(payload) - 1
        );

        req = vfs_core_test_request(context, VFS_MESSAGE_LSEEK);
        req.source = peers[1];
        req.reply_token = UINT64_C(0x5052);
        req.descriptor = fd;
        req.command = VFS_SEEK_SET;
        req.seek_offset = 0;
        EXPECT_TRUE(
            vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
            && action.active && action.result == VFS_RESULT_OK
        );

        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = peers[1];
        req.reply_token = UINT64_C(0x5053);
        req.descriptor = fd;
        req.grant = rg;
        req.count = sizeof(payload) - 1;
        EXPECT_TRUE(
            vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
            && action.active && action.result == VFS_RESULT_OK
            && action.transferred_count == sizeof(payload) - 1
            && memcmp(vfs_test_fixture_application_bytes(&context->fixture, rg), payload, sizeof(payload) - 1) == 0
        );

        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.source = peers[1];
        req.reply_token = UINT64_C(0x5054);
        req.descriptor = fd;
        EXPECT_TRUE(
            vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
            && action.active && action.result == VFS_RESULT_OK
            && context->state.tty_page_owner == VFS_PAGE_TTY_READ
            && context->state.backend_page_owner == VFS_PAGE_FREE
        );
        EXPECT_TRUE(
            vfs_test_fixture_revoke_application_grant(&context->fixture, pg)
            && vfs_test_fixture_revoke_application_grant(&context->fixture, wg)
            && vfs_test_fixture_revoke_application_grant(&context->fixture, rg)
        );
    }

    /* 3. Fill all remaining 31 pending TTY slots (total 32 concurrent pending ops),
     *    and verify the 33rd returns VFS_RESULT_BUSY cleanly. */
    for (size_t i = 1; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        grants[i] = vfs_test_fixture_add_application_grant(
            &context->fixture, peers[i], GRANT_PERMISSION_WRITE, NULL, 8
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = peers[i];
        req.reply_token = UINT64_C(0x5000) + (uint64_t)i;
        req.descriptor = 0;
        req.grant = grants[i];
        req.count = 8;
        EXPECT_TRUE(
            vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
            && !action.active
        );
    }
    EXPECT_TRUE(vfs_state_validate(&context->state) == VFS_CORE_OK);

    grants[VFS_PENDING_OPERATION_CAPACITY] = vfs_test_fixture_add_application_grant(
        &context->fixture, peers[VFS_PENDING_OPERATION_CAPACITY], GRANT_PERMISSION_WRITE, NULL, 8
    );
    req = vfs_core_test_request(context, VFS_MESSAGE_READ);
    req.source = peers[VFS_PENDING_OPERATION_CAPACITY];
    req.reply_token = UINT64_C(0x5000) + VFS_PENDING_OPERATION_CAPACITY;
    req.descriptor = 0;
    req.grant = grants[VFS_PENDING_OPERATION_CAPACITY];
    req.count = 8;
    EXPECT_TRUE(
        vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
        && action.active && action.result == VFS_RESULT_BUSY
    );

    /* 4. Mid-queue detach of peers[15] removes its queued slot cleanly without disturbing others. */
    EXPECT_TRUE(
        vfs_detach(&context->state, peers[15], &context->fixture.io, &attached) == VFS_CORE_OK
        && attached == VFS_TRUSTED_OK
        && vfs_state_validate(&context->state) == VFS_CORE_OK
    );

    /* 5. Complete peers[0] -> auto-promotes peers[1] in strict FIFO order. */
    {
        uint8_t b0[2] = {'P', '0'};
        EXPECT_TRUE(
            vfs_test_fixture_complete_read(&context->fixture, b0, 2)
            && vfs_handle_tty_notification(&context->state, TTY_EVENT_COMPLETION, &context->fixture.io, &action)
                == VFS_CORE_OK
            && action.active && action.reply_token == UINT64_C(0x5000)
            && action.result == VFS_RESULT_OK && action.transferred_count == 2
            && memcmp(vfs_test_fixture_application_bytes(&context->fixture, grants[0]), b0, 2) == 0
        );
        active_slot = vfs_find_active_tty_pending(&context->state);
        EXPECT_TRUE(
            active_slot < VFS_PENDING_OPERATION_CAPACITY
            && context->state.pending_ops[active_slot].state == VFS_PENDING_TTY_READ_WAIT_COMPLETION
            && context->state.pending_ops[active_slot].endpoint == peers[1]
            && vfs_state_validate(&context->state) == VFS_CORE_OK
        );
    }

    /* 6. Detach peers[1] AFTER TTY completion is ready -> debt holds active slot while peers[2..31]
     *    stay queued; late TTY_EVENT_COMPLETION clears debt and auto-promotes peers[2]! */
    {
        uint8_t b1[2] = {'X', '1'};
        EXPECT_TRUE(
            vfs_test_fixture_complete_read(&context->fixture, b1, 2)
            && vfs_detach(&context->state, peers[1], &context->fixture.io, &attached) == VFS_CORE_OK
            && attached == VFS_TRUSTED_PENDING
        );
        active_slot = vfs_find_active_tty_pending(&context->state);
        EXPECT_TRUE(
            active_slot < VFS_PENDING_OPERATION_CAPACITY
            && context->state.pending_ops[active_slot].state == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
            && vfs_state_validate(&context->state) == VFS_CORE_OK
        );
        EXPECT_TRUE(
            vfs_handle_tty_notification(&context->state, TTY_EVENT_COMPLETION, &context->fixture.io, &action)
                == VFS_CORE_OK
            && !action.active
        );
        active_slot = vfs_find_active_tty_pending(&context->state);
        EXPECT_TRUE(
            active_slot < VFS_PENDING_OPERATION_CAPACITY
            && context->state.pending_ops[active_slot].state == VFS_PENDING_TTY_READ_WAIT_COMPLETION
            && context->state.pending_ops[active_slot].endpoint == peers[2]
            && vfs_state_validate(&context->state) == VFS_CORE_OK
        );
    }

    /* 7. Drain remaining queued peers[2..31] (skipping detached peers[15]) in strict FIFO order. */
    for (size_t i = 2; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        if (i == 15) {
            continue;
        }
        uint8_t tag[2] = {'Q', (uint8_t)('A' + (i % 26))};
        EXPECT_TRUE(
            vfs_test_fixture_complete_read(&context->fixture, tag, 2)
            && vfs_handle_tty_notification(&context->state, TTY_EVENT_COMPLETION, &context->fixture.io, &action)
                == VFS_CORE_OK
            && action.active && action.reply_token == UINT64_C(0x5000) + (uint64_t)i
            && action.result == VFS_RESULT_OK && action.transferred_count == 2
            && memcmp(vfs_test_fixture_application_bytes(&context->fixture, grants[i]), tag, 2) == 0
        );
    }
    EXPECT_TRUE(
        vfs_find_active_tty_pending(&context->state) == VFS_PENDING_OPERATION_CAPACITY
        && context->state.tty_page_owner == VFS_PAGE_FREE
        && context->state.backend_page_owner == VFS_PAGE_FREE
        && context->fixture.backend_grant_count == 0
        && vfs_state_validate(&context->state) == VFS_CORE_OK
    );
    return true;
}

static bool fb_input_multivt_devices_are_exact(struct vfs_core_test_context *context)
{
    struct vfs_request req;
    struct vfs_result_action action;
    enum vfs_trusted_result attached;
    endpoint_t drv_ep = UINT32_C(0x00001015);
    endpoint_t usr_ep = UINT32_C(0x00001016);
    grant_t g1;
    grant_t g2;
    uint32_t fd_tty0;
    uint32_t fd_tty2;
    uint32_t fd_vtm0;
    uint32_t fd_vtm2;
    uint32_t fd_in_drv;
    uint32_t fd_ev0;
    uint32_t fd_fb_drv;
    uint32_t fd_fb0;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    EXPECT_TRUE(
        vfs_attach_console(&context->state, drv_ep, 0, &attached) == VFS_CORE_OK
        && attached == VFS_TRUSTED_OK
        && vfs_attach_console(&context->state, usr_ep, 0, &attached) == VFS_CORE_OK
        && attached == VFS_TRUSTED_OK
    );
    /* Make usr_ep non-root (uid=1000) to verify root-only enforcement */
    {
        bool found_usr = false;

        for (size_t uslot = 0U; uslot < VFS_PROCESS_CAPACITY; ++uslot) {
            if (context->state.processes[uslot].state == VFS_PROCESS_ACTIVE
                && context->state.processes[uslot].endpoint == usr_ep) {
                context->state.processes[uslot].ruid = 1000U;
                context->state.processes[uslot].euid = 1000U;
                found_usr = true;
                break;
            }
        }
        EXPECT_TRUE(found_usr);
    }

    /* 1. Multi-VT: open /dev/tty0, /dev/tty2, /dev/vtm0, /dev/vtm2; non-root vtm0 rejected */
    {
        static const uint8_t p_vtm0[] = "/dev/vtm0";
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, usr_ep, GRANT_PERMISSION_READ, p_vtm0, sizeof(p_vtm0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = usr_ep;
        req.grant = g1;
        req.path_length = sizeof(p_vtm0);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_PERM);
    }
    {
        static const uint8_t p_tty0[] = "/dev/tty0";
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_tty0, sizeof(p_tty0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1;
        req.path_length = sizeof(p_tty0);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_tty0 = action.descriptor;

        /* Non-root VT_ACTIVATE must fail with PERM */
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, usr_ep, GRANT_PERMISSION_READ, p_tty0, sizeof(p_tty0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = usr_ep;
        req.grant = g2;
        req.path_length = sizeof(p_tty0);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        uint32_t ufd = action.descriptor;
        req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
        req.source = usr_ep;
        req.descriptor = ufd;
        req.command = VFS_TTY_IOCTL_VT_ACTIVATE;
        req.grant_offset = 2U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_PERM);

        /* Blocking VT_WAITACTIVE parks until VT_ACTIVATE switches to target VT! */
        req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
        req.source = usr_ep;
        req.descriptor = ufd;
        req.command = VFS_TTY_IOCTL_VT_WAITACTIVE;
        req.grant_offset = 2U;
        req.reply_token = 0x555U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);

        /* Root VT_ACTIVATE 2 succeeds, wakes blocking VT_WAITACTIVE, and VT_GETSTATE reports active=2 */
        req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
        req.descriptor = fd_tty0;
        req.command = VFS_TTY_IOCTL_VT_ACTIVATE;
        req.grant_offset = 2U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        {
            size_t uslot = 0U;

            for (size_t i = 0U; i < VFS_PROCESS_CAPACITY; ++i) {
                if (context->state.processes[i].state == VFS_PROCESS_ACTIVE
                    && context->state.processes[i].endpoint == usr_ep) {
                    uslot = i;
                    break;
                }
            }
            EXPECT_TRUE(context->state.processes[uslot].waiter_kind == VFS_WAITER_NONE);
        }

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, sizeof(struct vt_stat)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
        req.descriptor = fd_tty0;
        req.command = VFS_TTY_IOCTL_VT_GETSTATE;
        req.grant = g2;
        req.count = sizeof(struct vt_stat);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        struct vt_stat vs;
        memcpy(&vs, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(vs));
        EXPECT_TRUE(vs.v_active == 2U);
    }
    /* Master /dev/vtm0 writes "ok\n" -> routed to active VT2 (/dev/tty2) */
    {
        static const uint8_t p_tty2[] = "/dev/tty2";
        static const uint8_t p_vtm0[] = "/dev/vtm0";
        static const uint8_t p_vtm2[] = "/dev/vtm2";
        static const uint8_t keys[] = "ok\n";

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_tty2, sizeof(p_tty2)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_tty2); req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_tty2 = action.descriptor;

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, p_vtm0, sizeof(p_vtm0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_vtm0); req.open_flags = VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_vtm0 = action.descriptor;

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, p_vtm2, sizeof(p_vtm2)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_vtm2); req.open_flags = VFS_OPEN_READ;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_vtm2 = action.descriptor;

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, keys, 3U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_vtm0; req.grant = g1; req.count = 3U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.transferred_count == 3U);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, 16U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.descriptor = fd_tty2; req.grant = g2; req.count = 16U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.transferred_count == 3U
                    && memcmp(vfs_test_fixture_application_bytes(&context->fixture, g2), "ok\n", 3U) == 0);
        /* Echoed bytes readable on /dev/vtm2 */
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, 16U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_vtm2; req.grant = g2; req.count = 16U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.transferred_count >= 3U);
    }

    /* 2. Input: /proc/input_driver -> /dev/input/event0 + EVIOCGNAME */
    {
        static const uint8_t p_idrv[] = "/proc/input_driver";
        static const uint8_t p_ev0[] = "/dev/input/event0";
        struct input_driver_packet pkt;

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, p_idrv, sizeof(p_idrv)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_idrv); req.open_flags = VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_in_drv = action.descriptor;

        memset(&pkt, 0, sizeof(pkt));
        pkt.kind = INPUT_DRV_MSG_SET_NAME;
        memcpy(pkt.u.name, "QEMU Virtio Keyboard", 21U);
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&pkt, sizeof(pkt)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_in_drv; req.grant = g1; req.count = sizeof(pkt);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);

        memset(&pkt, 0, sizeof(pkt));
        pkt.kind = INPUT_DRV_MSG_EVENT;
        pkt.u.ev.type = EV_KEY;
        pkt.u.ev.code = KEY_A;
        pkt.u.ev.value = 1;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&pkt, sizeof(pkt)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_in_drv; req.grant = g1; req.count = sizeof(pkt);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);

        /* Non-root open of /dev/input/event0 must be denied (prevents keystroke sniffing) */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, usr_ep, GRANT_PERMISSION_READ, p_ev0, sizeof(p_ev0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = usr_ep; req.grant = g1; req.path_length = sizeof(p_ev0); req.open_flags = VFS_OPEN_READ;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_PERM);

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_ev0, sizeof(p_ev0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_ev0); req.open_flags = VFS_OPEN_READ;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_ev0 = action.descriptor;

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, 64U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
        req.descriptor = fd_ev0; req.command = VFS_TTY_IOCTL_EV_GET_NAME; req.grant = g2; req.count = 64U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && strcmp((const char *)vfs_test_fixture_application_bytes(&context->fixture, g2),
                              "QEMU Virtio Keyboard") == 0);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, sizeof(struct input_event)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.descriptor = fd_ev0; req.grant = g2; req.count = sizeof(struct input_event);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.transferred_count == sizeof(struct input_event));
        struct input_event got_ev;
        memcpy(&got_ev, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(got_ev));
        EXPECT_TRUE(got_ev.type == EV_KEY && got_ev.code == KEY_A && got_ev.value == 1);
    }

    /* 3. Framebuffer: /dev/fb0 unregistered -> ENXIO; /proc/fb_driver REGISTER -> async write + close EIO wake */
    {
        static const uint8_t p_fb0[] = "/dev/fb0";
        static const uint8_t p_fdrv[] = "/proc/fb_driver";
        struct fb_driver_resp reg;
        uint8_t px[4] = {0x33, 0x22, 0x11, 0x00};

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_fb0, sizeof(p_fb0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_fb0); req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_NO_DEVICE);

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, p_fdrv, sizeof(p_fdrv)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_fdrv);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_fb_drv = action.descriptor;

        memset(&reg, 0, sizeof(reg));
        reg.op = FB_DRV_OP_REGISTER;
        memcpy(reg.fix.id, "bochs-display", 14U);
        reg.fix.smem_len = 640U * 400U * 4U;
        reg.fix.line_length = 640U * 4U;
        reg.var.xres = 640U;
        reg.var.yres = 400U;
        reg.var.bits_per_pixel = 32U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_fb_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);

        /* Non-root O_RDONLY open of /dev/fb0 must be denied (prevents screen-scraping/BAR0 leak) */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, usr_ep, GRANT_PERMISSION_READ, p_fb0, sizeof(p_fb0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = usr_ep; req.grant = g1; req.path_length = sizeof(p_fb0); req.open_flags = VFS_OPEN_READ;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_PERM);

        /* Unrelated root process opening & closing /proc/fb_driver must NOT deregister active fbd */
        {
            uint32_t other_fd;

            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_fdrv, sizeof(p_fdrv)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
            req.grant = g1; req.path_length = sizeof(p_fdrv); req.open_flags = VFS_OPEN_READ;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK);
            other_fd = action.descriptor;
            req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
            req.descriptor = other_fd;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK && context->state.fb_dev.registered);
        }

        /* Open /dev/fb0 and query FBIOGET_VSCREENINFO */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_fb0, sizeof(p_fb0)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_fb0); req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_fb0 = action.descriptor;

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, sizeof(struct fb_var_screeninfo)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
        req.descriptor = fd_fb0; req.command = VFS_TTY_IOCTL_FB_GET_VAR;
        req.grant = g2; req.count = sizeof(struct fb_var_screeninfo);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        struct fb_var_screeninfo got_var;
        memcpy(&got_var, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(got_var));
        EXPECT_TRUE(got_var.xres == 640U && got_var.yres == 400U && got_var.bits_per_pixel == 32U);

        /* Client writes 4 bytes -> parked asynchronously; driver reads req and writes resp */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, px, 4U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.descriptor = fd_fb0; req.grant = g1; req.count = 4U; req.reply_token = 0x777U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active && context->state.fb_dev.req_active);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(struct fb_driver_req)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_fb_drv; req.grant = g2; req.count = sizeof(struct fb_driver_req);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        struct fb_driver_req dreq;
        memcpy(&dreq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(dreq));
        EXPECT_TRUE(dreq.op == FB_DRV_OP_WRITE && dreq.length == 4U && memcmp(dreq.data, px, 4U) == 0);

        reg.req_id = dreq.req_id;
        reg.op = FB_DRV_OP_WRITE;
        reg.status = 0;
        reg.length = 4U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_fb_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && !context->state.fb_dev.req_active);

        /* Write past smem_len returns NO_SPACE (ENOSPC), not 0-byte OK */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, px, 4U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_MAP_IO);
        req.descriptor = fd_fb0;
        req.command = VFS_MAP_IO_PWRITE;
        req.argument = VFS_MAP_IO_USER_FD;
        req.grant = g1; req.count = 4U;
        req.seek_offset = (int64_t)reg.fix.smem_len;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_NO_SPACE);

        /* Regression: VT_ACTIVATE 4 must NOT wake a parked FBIOPUT_VSCREENINFO (FB_DRV_OP_SET_VAR==4) waiter! */
        {
            struct fb_var_screeninfo set_v = got_var;
            uint32_t drv_tty0;
            static const uint8_t p_tty0_r[] = "/dev/tty0";

            set_v.xres = 320U;
            set_v.yres = 240U;
            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
                (const uint8_t *)&set_v, sizeof(set_v)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
            req.descriptor = fd_fb0; req.command = VFS_TTY_IOCTL_FB_PUT_VAR;
            req.grant = g1; req.count = sizeof(set_v); req.reply_token = 0x779U;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && !action.active && context->state.fb_dev.req_active);

            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, drv_ep, GRANT_PERMISSION_READ, p_tty0_r, sizeof(p_tty0_r)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
            req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_tty0_r);
            req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK);
            drv_tty0 = action.descriptor;

            req = vfs_core_test_request(context, VFS_MESSAGE_TTY_IOCTL);
            req.source = drv_ep; req.descriptor = drv_tty0;
            req.command = VFS_TTY_IOCTL_VT_ACTIVATE; req.grant_offset = 4U;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK);
            /* Parked FBIOPUT_VSCREENINFO waiter must still be active and untouched! */
            size_t aslot = context->state.fb_dev.req_waiter_slot - 1U;
            EXPECT_TRUE(context->state.fb_dev.req_active
                        && context->state.fb_dev.req_waiter_slot != 0U
                        && context->state.processes[aslot].waiter_kind == VFS_WAITER_DEV
                        && context->state.waiters[aslot].dev.special == VFS_VIRT_DEV_FB0);

            /* Driver reads & completes the FBIOPUT_VSCREENINFO request cleanly */
            g2 = vfs_test_fixture_add_application_grant(
                &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(struct fb_driver_req)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = drv_ep; req.descriptor = fd_fb_drv; req.grant = g2; req.count = sizeof(struct fb_driver_req);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK);
            memcpy(&dreq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(dreq));
            EXPECT_TRUE(dreq.op == FB_DRV_OP_SET_VAR);
            reg.req_id = dreq.req_id;
            reg.op = FB_DRV_OP_SET_VAR;
            reg.status = 0;
            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
            req.source = drv_ep; req.descriptor = fd_fb_drv; req.grant = g1; req.count = sizeof(reg);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK && !context->state.fb_dev.req_active
                        && context->state.processes[aslot].waiter_kind == VFS_WAITER_NONE);
        }

        /* Second write parked while driver closes /proc/fb_driver -> immediate EIO wake! */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, px, 4U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.descriptor = fd_fb0; req.grant = g1; req.count = 4U; req.reply_token = 0x778U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active && context->state.fb_dev.req_active);

        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.source = drv_ep; req.descriptor = fd_fb_drv;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && !context->state.fb_dev.registered
                    && !context->state.fb_dev.req_active);
    }
    EXPECT_TRUE(vfs_state_validate(&context->state) == VFS_CORE_OK);
    return true;
}

static bool userfs_bridge_and_mount_lifecycle_are_exact(
    struct vfs_core_test_context *context
)
{
    struct vfs_request req;
    struct vfs_result_action action;
    enum vfs_trusted_result attached;
    endpoint_t drv_ep = UINT32_C(0x00001015);
    endpoint_t drv2_ep = UINT32_C(0x00001016);
    endpoint_t usr_ep = UINT32_C(0x00001017);
    uint32_t fd_drv = 0U, fd_drv2 = 0U, fd_file = 0U, fd_dir = 0U;
    grant_t g1, g2;
    static const uint8_t p_fsdrv[] = "/proc/fs_driver";
    static const uint8_t p_mnt[] = "/mnt";
    static const uint8_t p_file[] = "/mnt/hello.txt";
    static const uint8_t p_link[] = "/mnt/link.txt";
    static const uint8_t p_root_dst[] = "/hello.txt";
    static const uint8_t p_dotdot[] = "..";
    static const uint8_t p_mounts[] = "/proc/mounts";
    uint8_t mid = 0U;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    EXPECT_TRUE(
        vfs_attach_console(&context->state, drv_ep, 0, &attached) == VFS_CORE_OK
        && attached == VFS_TRUSTED_OK
        && vfs_attach_console(&context->state, drv2_ep, 0, &attached) == VFS_CORE_OK
        && attached == VFS_TRUSTED_OK
        && vfs_attach_console(&context->state, usr_ep, 0, &attached) == VFS_CORE_OK
        && attached == VFS_TRUSTED_OK
    );
    for (size_t i = 0U; i < VFS_PROCESS_CAPACITY; ++i) {
        if (context->state.processes[i].state == VFS_PROCESS_ACTIVE
            && context->state.processes[i].endpoint == usr_ep) {
            context->state.processes[i].ruid = 1000U;
            context->state.processes[i].euid = 1000U;
        }
    }

    /* 1. Non-root open of /proc/fs_driver denied with EPERM; root succeeds */
    g1 = vfs_test_fixture_add_application_grant(
        &context->fixture, usr_ep, GRANT_PERMISSION_READ, p_fsdrv, sizeof(p_fsdrv)
    );
    req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
    req.source = usr_ep; req.grant = g1; req.path_length = sizeof(p_fsdrv);
    req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                && action.result == VFS_RESULT_PERM);

    g1 = vfs_test_fixture_add_application_grant(
        &context->fixture, drv_ep, GRANT_PERMISSION_READ, p_fsdrv, sizeof(p_fsdrv)
    );
    req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
    req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_fsdrv);
    req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                && action.result == VFS_RESULT_OK);
    fd_drv = action.descriptor;

    /* 2. Register ("memfs", "mem0") and verify duplicate registration fails with BUSY */
    {
        struct userfs_resp reg;
        memset(&reg, 0, sizeof(reg));
        reg.magic = USERFS_PROTO_MAGIC;
        reg.version = USERFS_PROTO_VERSION;
        reg.op = USERFS_DRV_OP_REGISTER;
        reg.node_id = 1U;
        strcpy(reg.fs_type, "mem/bad");
        strcpy(reg.tag, "mem0");
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_MALFORMED);

        strcpy(reg.fs_type, "memfs");
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);

        /* Same /proc/fs_driver fd cannot bind a second distinct tag */
        strcpy(reg.tag, "mem1");
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_BUSY);
        strcpy(reg.tag, "mem0");

        /* Second driver cannot steal connected ("memfs", "mem0") */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv2_ep, GRANT_PERMISSION_READ, p_fsdrv, sizeof(p_fsdrv)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = drv2_ep; req.grant = g1; req.path_length = sizeof(p_fsdrv);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_drv2 = action.descriptor;

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv2_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv2_ep; req.descriptor = fd_drv2; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_BUSY);
    }

    /* 3. mkdir /mnt && mount -t memfs mem0 /mnt */
    g1 = vfs_test_fixture_add_application_grant(
        &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt)
    );
    req = vfs_core_test_request(context, VFS_MESSAGE_MKDIR);
    req.grant = g1; req.path_length = sizeof(p_mnt); req.mode = 0755U;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                && action.result == VFS_RESULT_OK);

    {
        struct vfs_mount_wire wire;
        memset(&wire, 0, sizeof(wire));
        strcpy(wire.source, "mem0"); wire.source_len = 4U;
        strcpy(wire.target, "/mnt"); wire.target_len = 4U;
        strcpy(wire.fstype, "memfs"); wire.fstype_len = 5U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
            (const uint8_t *)&wire, sizeof(wire)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_MOUNT);
        req.grant = g1; req.path_length = sizeof(wire);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->state.userfs_mount_mask == 1U);
        mid = context->state.userfs_slots[0].mount_id;
        EXPECT_TRUE(mid > 0U && context->state.mounts[mid].kind == VFS_MOUNT_KIND_USERFS);
    }

    /* Verify /proc/mounts lists mem0 /mnt memfs */
    {
        uint32_t fd_pm;
        char mbuf[512];
        memset(mbuf, 0, sizeof(mbuf));
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
            p_mounts, sizeof(p_mounts)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_mounts); req.open_flags = VFS_OPEN_READ;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        fd_pm = action.descriptor;
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, sizeof(mbuf) - 1U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.descriptor = fd_pm; req.grant = g2; req.count = sizeof(mbuf) - 1U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        memcpy(mbuf, vfs_test_fixture_application_bytes(&context->fixture, g2), action.transferred_count);
        EXPECT_TRUE(strstr(mbuf, "mem0 /mnt memfs rw 0 0\n") != NULL);
        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.descriptor = fd_pm;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
    }

    /* 4. Client OPEN /mnt/hello.txt (O_CREAT|O_RDWR, 0444) -> parks -> driver replies CREATED -> wakes! */
    {
        struct userfs_req ureq;
        struct userfs_resp uresp;

        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_file, sizeof(p_file)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_file);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE;
        req.mode = 0444U; req.reply_token = 0xA01U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active && context->state.userfs_slots[0].queued_count == 1U);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.transferred_count == sizeof(ureq));
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
        EXPECT_TRUE(ureq.op == USERFS_OP_OPEN && strcmp(ureq.path, "/hello.txt") == 0);

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_OPEN;
        uresp.status = USERFS_OK; uresp.flags = USERFS_FLAG_CREATED;
        uresp.node_id = 42U; uresp.mode = RAMFS_MODE_REGULAR | 0444U; uresp.nlink = 1U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].reply_token == 0xA01U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK);
        fd_file = context->fixture.async_replies[0].descriptor;
    }

    /* 5. Client WRITE "hello userfs", LSEEK, PREAD */
    {
        static const uint8_t payload[] = "hello userfs";
        struct userfs_req ureq;
        struct userfs_resp uresp;

        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, payload, 12U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.descriptor = fd_file; req.grant = g1; req.count = 12U; req.reply_token = 0xA02U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
        EXPECT_TRUE(ureq.op == USERFS_OP_WRITE && ureq.node_id == 42U
                    && ureq.length == 12U && memcmp(ureq.data, payload, 12U) == 0);

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_WRITE;
        uresp.status = USERFS_OK; uresp.length = 12U; uresp.size = 12U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK
                    && context->fixture.async_replies[0].transferred_count == 12U);

        /* LSEEK SEEK_END -> 12, then SEEK_SET 0 */
        req = vfs_core_test_request(context, VFS_MESSAGE_LSEEK);
        req.descriptor = fd_file; req.command = VFS_SEEK_END; req.seek_offset = 0;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.position == 12U);
        req = vfs_core_test_request(context, VFS_MESSAGE_LSEEK);
        req.descriptor = fd_file; req.command = VFS_SEEK_SET; req.seek_offset = 0;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.position == 0U);
    }

    /* 6. Client STAT with vfs_stat_info -> verify dev == mid and tagged ino */
    {
        struct userfs_req ureq;
        struct userfs_resp uresp;
        struct vfs_stat_info st;

        uint8_t sbuf[sizeof(struct vfs_stat_info)];

        memset(sbuf, 0, sizeof(sbuf));
        memcpy(sbuf, p_file, sizeof(p_file));
        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint,
            GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE, sbuf, sizeof(sbuf)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_STAT);
        req.grant = g1; req.path_length = sizeof(p_file); req.count = sizeof(struct vfs_stat_info);
        req.reply_token = 0xA03U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
        EXPECT_TRUE(ureq.op == USERFS_OP_STAT && strcmp(ureq.path, "/hello.txt") == 0);

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_STAT;
        uresp.status = USERFS_OK; uresp.node_id = 42U; uresp.mode = RAMFS_MODE_REGULAR | 0644U;
        uresp.size = 12U; uresp.nlink = 1U;
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK);
        memcpy(&st, vfs_test_fixture_application_bytes(&context->fixture, g1), sizeof(st));
        EXPECT_TRUE(st.dev == (uint32_t)mid && st.size == 12U
                    && st.ino == (VFS_TMPFS_NODE_TAG | ((uint64_t)mid << 48) | 42U));
    }

    /* 7. Open /mnt dir + POSIX GETDENTS + CHDIR /mnt + CHDIR ".." escape */
    {
        struct userfs_req ureq;
        struct userfs_resp uresp;
        struct userfs_dirent de;

        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_mnt);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_DIRECTORY; req.reply_token = 0xA04U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_OPEN;
        uresp.status = USERFS_OK; uresp.node_id = 1U; uresp.mode = RAMFS_MODE_DIRECTORY | 0755U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK);
        fd_dir = context->fixture.async_replies[0].descriptor;

        /* POSIX getdents */
        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, 256U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_GETDENTS);
        req.descriptor = fd_dir; req.flags = VFS_GETDENTS_POSIX; req.grant = g1; req.count = 256U;
        req.reply_token = 0xA05U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
        memset(&de, 0, sizeof(de));
        de.node_id = 42U; de.mode = RAMFS_MODE_REGULAR | 0644U;
        de.name_len = 9U; de.next_cursor = 1U; strcpy(de.name, "hello.txt");
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_GETDENTS;
        uresp.status = USERFS_OK; uresp.length = sizeof(de); uresp.next_cursor = 1U;
        memcpy(uresp.data, &de, sizeof(de));
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK
                    && context->fixture.async_replies[0].mode == VFS_GETDENTS_POSIX
                    && context->fixture.async_replies[0].transferred_count == 24U);
        const uint8_t *db = vfs_test_fixture_application_bytes(&context->fixture, g1);
        EXPECT_TRUE(db[10] == 8U && strcmp((const char *)(db + 11U), "hello.txt") == 0);

        /* Non-POSIX GETDENTS > VFS_TRANSFER_MAX must be rejected with MALFORMED (no VFS crash) */
        req = vfs_core_test_request(context, VFS_MESSAGE_GETDENTS);
        req.descriptor = fd_dir; req.flags = 0U; req.grant = g1; req.count = 4352U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.active && action.result == VFS_RESULT_MALFORMED);

        /* OPEN with conflicting VFS_OPEN_READ | VFS_OPEN_EXEC rejected with MALFORMED */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_file, sizeof(p_file)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.grant = g1; req.path_length = sizeof(p_file);
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_EXEC;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.active && action.result == VFS_RESULT_MALFORMED);

        /* chroot onto USERFS mount rejected with NOT_SUPPORTED */
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_CHROOT);
        req.grant = g1; req.path_length = sizeof(p_mnt);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.active && action.result == VFS_RESULT_NOT_SUPPORTED);

        /* FCHDIR into /mnt, then CHDIR ".." escapes back to root mount 0 */
        {
            size_t app_slot = 0U;

            for (size_t i = 0U; i < VFS_PROCESS_CAPACITY; ++i) {
                if (context->state.processes[i].state == VFS_PROCESS_ACTIVE
                    && context->state.processes[i].endpoint == context->application_endpoint) {
                    app_slot = i;
                    break;
                }
            }
            req = vfs_core_test_request(context, VFS_MESSAGE_FCHDIR);
            req.descriptor = fd_dir;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK
                        && context->state.processes[app_slot].cwd_mount_id == mid);

            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_dotdot, sizeof(p_dotdot)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_CHDIR);
            req.grant = g1; req.path_length = sizeof(p_dotdot);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK
                        && context->state.processes[app_slot].cwd_mount_id == 0U);
        }
    }

    /* 8. Cross-mount RENAME -> EXDEV without waking daemon; SYMLINK + READLINK + STATVFS */
    {
        struct userfs_req ureq;
        struct userfs_resp uresp;
        uint8_t rbuf[64];
        static const uint8_t sym_tgt[] = "hello.txt";

        memcpy(rbuf, p_file, sizeof(p_file));
        memcpy(rbuf + sizeof(p_file), p_root_dst, sizeof(p_root_dst));
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
            rbuf, sizeof(p_file) + sizeof(p_root_dst)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_RENAME);
        req.grant = g1; req.path_length = sizeof(p_file); req.count = sizeof(p_root_dst);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.active && action.result == VFS_RESULT_EXDEV);

        /* SYMLINK target="hello.txt" link="/mnt/link.txt" */
        context->fixture.async_reply_count = 0U;
        memcpy(rbuf, sym_tgt, sizeof(sym_tgt));
        memcpy(rbuf + sizeof(sym_tgt), p_link, sizeof(p_link));
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
            rbuf, sizeof(sym_tgt) + sizeof(p_link)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_SYMLINK);
        req.grant = g1; req.path_length = sizeof(sym_tgt); req.count = sizeof(p_link);
        req.reply_token = 0xA08U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
        EXPECT_TRUE(ureq.op == USERFS_OP_SYMLINK
                    && strcmp(ureq.path, "/link.txt") == 0
                    && strcmp(ureq.path2, "hello.txt") == 0);
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_SYMLINK; uresp.status = USERFS_OK;
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK);

        /* STATVFS /mnt */
        {
            uint8_t svbuf[sizeof(struct vfs_statvfs)];
            struct vfs_statvfs sv;

            memset(svbuf, 0, sizeof(svbuf));
            memcpy(svbuf, p_mnt, sizeof(p_mnt));
            context->fixture.async_reply_count = 0U;
            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, context->application_endpoint,
                GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE, svbuf, sizeof(svbuf)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_STATVFS);
            req.grant = g1; req.path_length = sizeof(p_mnt); req.count = sizeof(sv);
            req.reply_token = 0xA09U;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && !action.active);
            g2 = vfs_test_fixture_add_application_grant(
                &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
            memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
            EXPECT_TRUE(ureq.op == USERFS_OP_STATVFS);
            memset(&uresp, 0, sizeof(uresp));
            uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
            uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_STATVFS; uresp.status = USERFS_OK;
            uresp.f_bsize = 1024U; uresp.f_blocks = 128U; uresp.f_bfree = 120U; uresp.f_bavail = 120U;
            uresp.f_files = 64U; uresp.f_ffree = 60U; uresp.f_namemax = 107U;
            g2 = vfs_test_fixture_add_application_grant(
                &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(uresp);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && context->fixture.async_reply_count == 1U
                        && context->fixture.async_replies[0].result == VFS_RESULT_OK);
            memcpy(&sv, vfs_test_fixture_application_bytes(&context->fixture, g1), sizeof(sv));
            EXPECT_TRUE(sv.bsize == 1024U && sv.blocks == 128U && sv.bfree == 120U
                        && sv.fsid == (uint64_t)mid);
        }
    }

    /* 9. SEF Live Update: driver1 DETACH_LU -> driver2 REGISTER reattach -> open fd_file still works! */
    {
        struct userfs_req ureq;
        struct userfs_resp uresp;

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.op = USERFS_DRV_OP_DETACH_LU;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->state.userfs_slots[0].connected == 0U
                    && context->state.userfs_slots[0].mount_id == mid);

        /* Reattach from driver2 */
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.op = USERFS_DRV_OP_REGISTER; uresp.node_id = 1U;
        strcpy(uresp.fs_type, "memfs"); strcpy(uresp.tag, "mem0");
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv2_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv2_ep; req.descriptor = fd_drv2; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->state.userfs_slots[0].connected == 1U
                    && context->state.userfs_slots[0].mount_id == mid);

        /* Existing fd_file READ works through new driver2! */
        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, 12U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.descriptor = fd_file; req.grant = g1; req.count = 12U; req.reply_token = 0xA06U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);

        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv2_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv2_ep; req.descriptor = fd_drv2; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));
        EXPECT_TRUE(ureq.op == USERFS_OP_READ && ureq.node_id == 42U);

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_READ;
        uresp.status = USERFS_OK; uresp.length = 12U;
        memcpy(uresp.data, "hello userfs", 12U);
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv2_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv2_ep; req.descriptor = fd_drv2; req.grant = g2; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK
                    && memcmp(vfs_test_fixture_application_bytes(&context->fixture, g1), "hello userfs", 12U) == 0);
    }

    /* 10. Driver2 crash while client READ is parked -> immediate EIO wake! */
    {
        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_WRITE, NULL, 12U
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.descriptor = fd_file; req.grant = g1; req.count = 12U; req.reply_token = 0xA07U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);

        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.source = drv2_ep; req.descriptor = fd_drv2;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].reply_token == 0xA07U
                    && context->fixture.async_replies[0].result == VFS_RESULT_IO);
    }

    /* 11. Busy umount rejected with EBUSY; succeeds after closing fds */
    {
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_UMOUNT);
        req.grant = g1; req.path_length = sizeof(p_mnt);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_BUSY);

        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.descriptor = fd_file;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.descriptor = fd_dir;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_UMOUNT);
        req.grant = g1; req.path_length = sizeof(p_mnt);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->state.userfs_mount_mask == 0U
                    && context->state.userfs_slots[0].in_use == 0U);
    }

    EXPECT_TRUE(vfs_state_validate(&context->state) == VFS_CORE_OK);
    return true;
}

static bool userfs_multi_inflight_async_engine_is_exact(
    struct vfs_core_test_context *context
)
{
    static const uint8_t p_fsdrv[] = "/proc/fs_driver";
    static const uint8_t p_mnt[] = "/mnt";
    static const uint8_t p_f1[] = "/mnt/a.txt";
    static const uint8_t p_f2[] = "/mnt/b.txt";
    const endpoint_t drv_ep = UINT32_C(0x00001020);
    const endpoint_t c_ep[4] = {
        UINT32_C(0x00001021),
        UINT32_C(0x00001022),
        UINT32_C(0x00001023),
        UINT32_C(0x00001024),
    };
    enum vfs_trusted_result attached;
    struct vfs_request req;
    struct vfs_result_action action;
    uint32_t fd_drv = 0U;
    uint32_t c_fd1[3] = {0U, 0U, 0U};
    uint32_t c_fd2 = 0U;
    grant_t g1;
    grant_t g2;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    EXPECT_TRUE(vfs_attach_console(&context->state, drv_ep, 0, &attached) == VFS_CORE_OK
                && attached == VFS_TRUSTED_OK);
    for (size_t i = 0U; i < 4U; ++i) {
        EXPECT_TRUE(vfs_attach_console(&context->state, c_ep[i], 0, &attached) == VFS_CORE_OK
                    && attached == VFS_TRUSTED_OK);
    }

    /* Open /proc/fs_driver with O_NONBLOCK for pipelined drain tests. */
    g1 = vfs_test_fixture_add_application_grant(
        &context->fixture, drv_ep, GRANT_PERMISSION_READ, p_fsdrv, sizeof(p_fsdrv)
    );
    req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
    req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_fsdrv);
    req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_NONBLOCK;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                && action.result == VFS_RESULT_OK);
    fd_drv = action.descriptor;

    /* 1. Reject max_inflight > USERFS_SLOT_INFLIGHT_MAX; accept max_inflight = 4. */
    {
        struct userfs_resp reg;
        memset(&reg, 0, sizeof(reg));
        reg.magic = USERFS_PROTO_MAGIC; reg.version = USERFS_PROTO_VERSION;
        reg.op = USERFS_DRV_OP_REGISTER; reg.node_id = 1U;
        reg.max_inflight = USERFS_SLOT_INFLIGHT_MAX + 1U;
        strcpy(reg.fs_type, "memfs"); strcpy(reg.tag, "mem_async");
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_MALFORMED);

        reg.max_inflight = USERFS_SLOT_INFLIGHT_MAX;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->state.userfs_slots[0].max_inflight == USERFS_SLOT_INFLIGHT_MAX);
    }

    /* mkdir /mnt && mount -t memfs mem_async /mnt */
    g1 = vfs_test_fixture_add_application_grant(
        &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt)
    );
    req = vfs_core_test_request(context, VFS_MESSAGE_MKDIR);
    req.grant = g1; req.path_length = sizeof(p_mnt); req.mode = 0755U;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                && action.result == VFS_RESULT_OK);
    {
        struct vfs_mount_wire wire;
        memset(&wire, 0, sizeof(wire));
        strcpy(wire.source, "mem_async"); wire.source_len = 9U;
        strcpy(wire.target, "/mnt"); wire.target_len = 4U;
        strcpy(wire.fstype, "memfs"); wire.fstype_len = 5U;
        g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
            (const uint8_t *)&wire, sizeof(wire)
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_MOUNT);
        req.grant = g1; req.path_length = sizeof(wire);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
    }

    /* 2. 4 concurrent STAT requests dispatch simultaneously & complete OUT OF ORDER! */
    {
        struct userfs_req ureqs[4];
        const size_t reply_order[4] = {3U, 1U, 0U, 2U};

        context->fixture.async_reply_count = 0U;
        for (size_t i = 0U; i < 4U; ++i) {
            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, c_ep[i], GRANT_PERMISSION_READ, p_f1, sizeof(p_f1)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_STAT);
            req.source = c_ep[i]; req.grant = g1; req.path_length = sizeof(p_f1);
            req.reply_token = 0xB10U + i;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && !action.active);
        }
        EXPECT_TRUE(context->state.userfs_slots[0].queued_count == 4U
                    && context->state.userfs_slots[0].dispatched_count == 0U);

        for (size_t i = 0U; i < 4U; ++i) {
            g2 = vfs_test_fixture_add_application_grant(
                &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureqs[i])
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureqs[i]);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK && action.transferred_count == sizeof(ureqs[i]));
            memcpy(&ureqs[i], vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureqs[i]));
        }
        EXPECT_TRUE(context->state.userfs_slots[0].queued_count == 0U
                    && context->state.userfs_slots[0].dispatched_count == 4U
                    && context->state.userfs_slots[0].max_observed_inflight == 4U);

        /* 5th non-blocking read returns VFS_RESULT_AGAIN */
        g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureqs[0])
        );
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureqs[0]);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_AGAIN);

        /* Complete out of order: 3, 1, 0, 2 */
        for (size_t k = 0U; k < 4U; ++k) {
            size_t idx = reply_order[k];
            struct userfs_resp uresp;

            memset(&uresp, 0, sizeof(uresp));
            uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
            uresp.req_id = ureqs[idx].req_id; uresp.op = USERFS_OP_STAT;
            uresp.status = USERFS_OK; uresp.node_id = 10U;
            uresp.mode = RAMFS_MODE_REGULAR | 0644U; uresp.size = 100U + idx;
            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_OK);
            EXPECT_TRUE(context->fixture.async_reply_count == k + 1U
                        && context->fixture.async_replies[k].reply_token == 0xB10U + idx
                        && context->fixture.async_replies[k].transferred_count == 100U + idx);
        }
        EXPECT_TRUE(context->state.userfs_slots[0].dispatched_count == 0U);
    }

    /* Open /mnt/a.txt (node=10, size=50, O_APPEND) on c_ep[0..2] and /mnt/b.txt (node=20) on c_ep[3]. */
    for (size_t i = 0U; i < 4U; ++i) {
        const uint8_t *pp = (i < 3U) ? p_f1 : p_f2;
        size_t plen = (i < 3U) ? sizeof(p_f1) : sizeof(p_f2);
        struct userfs_req ureq;
        struct userfs_resp uresp;

        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[i], GRANT_PERMISSION_READ, pp, plen);
        req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
        req.source = c_ep[i]; req.grant = g1; req.path_length = (uint32_t)plen;
        req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_APPEND;
        req.reply_token = 0xB20U + i;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq.req_id; uresp.op = USERFS_OP_OPEN;
        uresp.status = USERFS_OK; uresp.node_id = (i < 3U) ? 10U : 20U;
        uresp.mode = RAMFS_MODE_REGULAR | 0644U; uresp.size = 50U; uresp.nlink = 1U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK);
        if (i < 3U) {
            c_fd1[i] = context->fixture.async_replies[0].descriptor;
        } else {
            c_fd2 = context->fixture.async_replies[0].descriptor;
        }
    }

    /* 3. Per-node write/read barrier + anti-starvation + cross-node parallelism + O_APPEND refresh! */
    {
        static const uint8_t w1[] = "AAAAA";
        static const uint8_t w2[] = "BBBBBBB";
        struct userfs_req r_c0, r_c3, r_c1, r_c2;
        struct userfs_resp uresp;

        context->fixture.async_reply_count = 0U;
        /* c0: PREAD(node=10) */
        g2 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[0], GRANT_PERMISSION_WRITE, NULL, 8U);
        req = vfs_core_test_request(context, VFS_MESSAGE_MAP_IO);
        req.source = c_ep[0]; req.command = VFS_MAP_IO_PREAD; req.argument = VFS_MAP_IO_USER_FD;
        req.descriptor = c_fd1[0]; req.seek_offset = 0; req.grant = g2; req.count = 8U; req.reply_token = 0xB30U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        /* c1: O_APPEND WRITE(node=10, 5B) -> blocked by c0 */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[1], GRANT_PERMISSION_READ, w1, 5U);
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = c_ep[1]; req.descriptor = c_fd1[1]; req.grant = g1; req.count = 5U; req.reply_token = 0xB31U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        /* c2: O_APPEND WRITE(node=10, 7B) -> blocked by c0 & c1 */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[2], GRANT_PERMISSION_READ, w2, 7U);
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = c_ep[2]; req.descriptor = c_fd1[2]; req.grant = g1; req.count = 7U; req.reply_token = 0xB32U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        /* c3: WRITE(node=20, 5B) -> DIFFERENT node -> dispatches concurrently with c0! */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[3], GRANT_PERMISSION_READ, w1, 5U);
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = c_ep[3]; req.descriptor = c_fd2; req.grant = g1; req.count = 5U; req.reply_token = 0xB33U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        /* Driver pulls c0 (node=10 PREAD) and c3 (node=20 WRITE); 3rd pull must return AGAIN! */
        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r_c0));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r_c0);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r_c0, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r_c0));
        EXPECT_TRUE(r_c0.op == USERFS_OP_READ && r_c0.node_id == 10U);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r_c3));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r_c3);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r_c3, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r_c3));
        EXPECT_TRUE(r_c3.op == USERFS_OP_WRITE && r_c3.node_id == 20U);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r_c1));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r_c1);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_AGAIN
                    && context->state.userfs_slots[0].dispatched_count == 2U
                    && context->state.userfs_slots[0].queued_count == 2U);

        /* Complete c0 -> now c1 (O_APPEND at offset=50) becomes dispatchable! */
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = r_c0.req_id; uresp.op = USERFS_OP_READ; uresp.status = USERFS_OK; uresp.length = 4U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r_c1));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r_c1);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r_c1, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r_c1));
        EXPECT_TRUE(r_c1.op == USERFS_OP_WRITE && r_c1.node_id == 10U && r_c1.offset == 50U && r_c1.length == 5U);

        /* Complete c1 with size=55 -> c2's O_APPEND offset refreshes from 50 to 55 at dispatch! */
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = r_c1.req_id; uresp.op = USERFS_OP_WRITE; uresp.status = USERFS_OK; uresp.length = 5U; uresp.size = 55U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r_c2));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r_c2);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r_c2, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r_c2));
        EXPECT_TRUE(r_c2.op == USERFS_OP_WRITE && r_c2.node_id == 10U && r_c2.offset == 55U && r_c2.length == 7U);

        /* Complete c2 and c3 */
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = r_c2.req_id; uresp.op = USERFS_OP_WRITE; uresp.status = USERFS_OK; uresp.length = 7U; uresp.size = 62U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

        uresp.req_id = r_c3.req_id; uresp.length = 5U; uresp.size = 55U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        EXPECT_TRUE(context->state.userfs_slots[0].dispatched_count == 0U
                    && context->state.userfs_slots[0].queued_count == 0U);
    }

    /* 4. Canceled DISPATCHED WRITE still syncs h->size for queued O_APPEND + path TRUNCATE sync +
     *    dispatch-time RLIMIT_FSIZE re-check + shared-open_file sequential READ serialization! */
    {
        static const uint8_t w5[] = "12345";
        static const uint8_t w6[] = "ABCDEF";
        struct userfs_req r0, r1;
        struct userfs_resp uresp;
        struct vfs_control_request creq;
        struct vfs_control_result_action cact;

        /* 4a. Canceled DISPATCHED WRITE late reply updates h->size for queued O_APPEND writer! */
        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[0], GRANT_PERMISSION_READ, w5, 5U);
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = c_ep[0]; req.descriptor = c_fd1[0]; req.grant = g1; req.count = 5U; req.reply_token = 0xB35U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r0));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r0);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r0, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r0));
        EXPECT_TRUE(r0.op == USERFS_OP_WRITE && r0.offset == 62U);

        /* Queue c1 O_APPEND WRITE behind dispatched c0 */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[1], GRANT_PERMISSION_READ, w5, 5U);
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = c_ep[1]; req.descriptor = c_fd1[1]; req.grant = g1; req.count = 5U; req.reply_token = 0xB36U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        /* Cancel dispatched c0 */
        memset(&creq, 0, sizeof(creq));
        creq.command = VFS_CONTROL_INTERRUPT_PROCESS;
        creq.version = VFS_PROTOCOL_VERSION;
        creq.source = context->state.pm_endpoint;
        creq.reply_token = 0xC00U;
        creq.lifecycle_token = VFS_INTERRUPT_ALL;
        creq.child_endpoint = c_ep[0];
        EXPECT_TRUE(vfs_handle_control(&context->state, &creq, &context->fixture.io, &cact) == VFS_CORE_OK
                    && cact.result == VFS_CONTROL_RESULT_OK);

        /* Daemon replies OK with size=67 for canceled c0 -> c1 MUST dispatch at refreshed offset=67! */
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = r0.req_id; uresp.op = USERFS_OP_WRITE; uresp.status = USERFS_OK; uresp.length = 5U; uresp.size = 67U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r1));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r1);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r1, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r1));
        EXPECT_TRUE(r1.op == USERFS_OP_WRITE && r1.offset == 67U);

        uresp.req_id = r1.req_id; uresp.size = 72U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

        /* 4b. Path-based VFS_MESSAGE_TRUNCATE syncs h->size across existing open handles via resp.node_id */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[2], GRANT_PERMISSION_READ, p_f1, sizeof(p_f1));
        req = vfs_core_test_request(context, VFS_MESSAGE_TRUNCATE);
        req.source = c_ep[2]; req.grant = g1; req.path_length = sizeof(p_f1); req.seek_offset = 12; req.reply_token = 0xB37U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r0));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r0);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r0, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r0));

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = r0.req_id; uresp.op = USERFS_OP_TRUNCATE; uresp.status = USERFS_OK; uresp.node_id = 10U; uresp.size = 12U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

        req = vfs_core_test_request(context, VFS_MESSAGE_LSEEK);
        req.source = c_ep[0]; req.descriptor = c_fd1[0]; req.command = VFS_SEEK_END; req.seek_offset = 0;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK && action.position == 12U);

        /* 4c. Dispatch-time RLIMIT_FSIZE re-check fails queued O_APPEND inline when earlier write grows past limit */
        for (size_t i = 0U; i < VFS_PROCESS_CAPACITY; ++i) {
            if (context->state.processes[i].state == VFS_PROCESS_ACTIVE
                && context->state.processes[i].endpoint == c_ep[1]) {
                context->state.process_rlimits[i][PM_RLIMIT_FSIZE].cur = 20U;
            }
        }
        context->fixture.async_reply_count = 0U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[0], GRANT_PERMISSION_READ, w6, 6U);
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = c_ep[0]; req.descriptor = c_fd1[0]; req.grant = g1; req.count = 6U; req.reply_token = 0xB38U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        /* c1 submits 5B when size=12 (12+5=17 <= 20 passes submit check), queued behind c0 */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[1], GRANT_PERMISSION_READ, w5, 5U);
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = c_ep[1]; req.descriptor = c_fd1[1]; req.grant = g1; req.count = 5U; req.reply_token = 0xB39U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r0));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r0);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&r0, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r0));

        /* Complete c0 with size=18 -> ufs_wake_driver_reader -> ufs_pick_ready_txn fails c1 inline (18+5=23 > 20)! */
        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = r0.req_id; uresp.op = USERFS_OP_WRITE; uresp.status = USERFS_OK; uresp.length = 6U; uresp.size = 18U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 2U
                    && context->fixture.async_replies[0].reply_token == 0xB38U
                    && context->fixture.async_replies[0].result == VFS_RESULT_OK
                    && context->fixture.async_replies[1].reply_token == 0xB39U
                    && context->fixture.async_replies[1].result == VFS_RESULT_FILE_TOO_LARGE
                    && context->state.userfs_slots[0].queued_count == 0U);

        /* 4d. Shared open_file sequential READ serialization (UFS_BARRIER_OPEN_FILE) & offset refresh */
        {
            uint16_t shared_of_ref = 0U;
            uint32_t dup_fd = 10U;

            for (size_t i = 0U; i < VFS_PROCESS_CAPACITY; ++i) {
                if (context->state.processes[i].state == VFS_PROCESS_ACTIVE
                    && context->state.processes[i].endpoint == c_ep[0]) {
                    shared_of_ref = context->state.processes[i].descriptors[c_fd1[0]];
                }
            }
            EXPECT_TRUE(shared_of_ref >= 1U);
            context->state.open_files[shared_of_ref - 1U].position = 0U;
            ++context->state.open_files[shared_of_ref - 1U].reference_count;
            for (size_t i = 0U; i < VFS_PROCESS_CAPACITY; ++i) {
                if (context->state.processes[i].state == VFS_PROCESS_ACTIVE
                    && context->state.processes[i].endpoint == c_ep[1]) {
                    context->state.processes[i].descriptors[dup_fd] = shared_of_ref;
                }
            }

            g2 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[0], GRANT_PERMISSION_WRITE, NULL, 4U);
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = c_ep[0]; req.descriptor = c_fd1[0]; req.grant = g2; req.count = 4U; req.reply_token = 0xB3AU;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

            g2 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[1], GRANT_PERMISSION_WRITE, NULL, 4U);
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = c_ep[1]; req.descriptor = dup_fd; req.grant = g2; req.count = 4U; req.reply_token = 0xB3BU;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

            /* Only first READ dispatches (offset=0); second stays queued on same open_file_ref! */
            g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r0));
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r0);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
            memcpy(&r0, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r0));
            EXPECT_TRUE(r0.op == USERFS_OP_READ && r0.offset == 0U);

            g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r1));
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r1);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_AGAIN);

            /* Complete first READ (4B) -> second READ dispatches at refreshed offset=4! */
            memset(&uresp, 0, sizeof(uresp));
            uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
            uresp.req_id = r0.req_id; uresp.op = USERFS_OP_READ; uresp.status = USERFS_OK; uresp.length = 4U;
            g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
            req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

            g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(r1));
            req = vfs_core_test_request(context, VFS_MESSAGE_READ);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(r1);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
            memcpy(&r1, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(r1));
            EXPECT_TRUE(r1.op == USERFS_OP_READ && r1.offset == 4U);

            uresp.req_id = r1.req_id;
            g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
            req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
            req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);

            req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
            req.source = c_ep[1]; req.descriptor = dup_fd;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
        }
    }

    EXPECT_TRUE(vfs_state_validate(&context->state) == VFS_CORE_OK);
    return true;
}

static bool userfs_multi_inflight_barriers_and_limits_are_exact(
    struct vfs_core_test_context *context
)
{
    static const uint8_t p_fsdrv[] = "/proc/fs_driver";
    static const uint8_t p_mnt[] = "/mnt";
    static const uint8_t p_mnt2[] = "/mnt2";
    static const uint8_t p_f1[] = "/mnt/a.txt";
    static const uint8_t p_f2[] = "/mnt/b.txt";
    static const uint8_t p_dir[] = "/mnt/newdir";
    static const uint8_t p_sib[] = "/mnt2/x.txt";
    const endpoint_t drv_ep = UINT32_C(0x00001018);
    const endpoint_t drv2_ep = UINT32_C(0x00001019);
    const endpoint_t c_ep[4] = {
        UINT32_C(0x0000101a),
        UINT32_C(0x0000101b),
        UINT32_C(0x0000101c),
        UINT32_C(0x0000101d),
    };
    enum vfs_trusted_result attached;
    struct vfs_request req;
    struct vfs_result_action action;
    uint32_t fd_drv = 0U;
    uint32_t fd_drv2 = 0U;
    grant_t g1;
    grant_t g2;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    EXPECT_TRUE(vfs_attach_console(&context->state, drv_ep, 0, &attached) == VFS_CORE_OK && attached == VFS_TRUSTED_OK);
    EXPECT_TRUE(vfs_attach_console(&context->state, drv2_ep, 0, &attached) == VFS_CORE_OK && attached == VFS_TRUSTED_OK);
    for (size_t i = 0U; i < 4U; ++i) {
        EXPECT_TRUE(vfs_attach_console(&context->state, c_ep[i], 0, &attached) == VFS_CORE_OK && attached == VFS_TRUSTED_OK);
    }

    /* Register two userfs mounts: mem_a (/mnt, max_inflight=4) and mem_b (/mnt2, max_inflight=1) */
    g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, p_fsdrv, sizeof(p_fsdrv));
    req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
    req.source = drv_ep; req.grant = g1; req.path_length = sizeof(p_fsdrv);
    req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_NONBLOCK;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
    fd_drv = action.descriptor;

    g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv2_ep, GRANT_PERMISSION_READ, p_fsdrv, sizeof(p_fsdrv));
    req = vfs_core_test_request(context, VFS_MESSAGE_OPEN);
    req.source = drv2_ep; req.grant = g1; req.path_length = sizeof(p_fsdrv);
    req.open_flags = VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_NONBLOCK;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
    fd_drv2 = action.descriptor;

    {
        struct userfs_resp reg;
        memset(&reg, 0, sizeof(reg));
        reg.magic = USERFS_PROTO_MAGIC; reg.version = USERFS_PROTO_VERSION;
        reg.op = USERFS_DRV_OP_REGISTER; reg.node_id = 1U; reg.max_inflight = USERFS_SLOT_INFLIGHT_MAX;
        strcpy(reg.fs_type, "memfs"); strcpy(reg.tag, "mem_a");
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);

        reg.max_inflight = 1U;
        strcpy(reg.tag, "mem_b");
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv2_ep, GRANT_PERMISSION_READ, (const uint8_t *)&reg, sizeof(reg));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv2_ep; req.descriptor = fd_drv2; req.grant = g1; req.count = sizeof(reg);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
    }

    g1 = vfs_test_fixture_add_application_grant(&context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt));
    req = vfs_core_test_request(context, VFS_MESSAGE_MKDIR);
    req.grant = g1; req.path_length = sizeof(p_mnt); req.mode = 0755U;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);

    g1 = vfs_test_fixture_add_application_grant(&context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt2, sizeof(p_mnt2));
    req = vfs_core_test_request(context, VFS_MESSAGE_MKDIR);
    req.grant = g1; req.path_length = sizeof(p_mnt2); req.mode = 0755U;
    EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);

    {
        struct vfs_mount_wire wire;
        memset(&wire, 0, sizeof(wire));
        strcpy(wire.source, "mem_a"); wire.source_len = 5U;
        strcpy(wire.target, "/mnt"); wire.target_len = 4U;
        strcpy(wire.fstype, "memfs"); wire.fstype_len = 5U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, (const uint8_t *)&wire, sizeof(wire));
        req = vfs_core_test_request(context, VFS_MESSAGE_MOUNT);
        req.grant = g1; req.path_length = sizeof(wire);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);

        memset(&wire, 0, sizeof(wire));
        strcpy(wire.source, "mem_b"); wire.source_len = 5U;
        strcpy(wire.target, "/mnt2"); wire.target_len = 5U;
        strcpy(wire.fstype, "memfs"); wire.fstype_len = 5U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, (const uint8_t *)&wire, sizeof(wire));
        req = vfs_core_test_request(context, VFS_MESSAGE_MOUNT);
        req.grant = g1; req.path_length = sizeof(wire);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
    }

    /* 1. Namespace barrier + remount,ro busy check + immediate unblock on QUEUED cancel + umount busy check */
    {
        struct userfs_req ureq;
        struct userfs_req ureq3;
        struct userfs_resp uresp;
        struct vfs_control_request creq;
        struct vfs_control_result_action cact;

        context->fixture.async_reply_count = 0U;
        /* c0: STAT(/mnt/a.txt) -> dispatched */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[0], GRANT_PERMISSION_READ, p_f1, sizeof(p_f1));
        req = vfs_core_test_request(context, VFS_MESSAGE_STAT);
        req.source = c_ep[0]; req.grant = g1; req.path_length = sizeof(p_f1); req.reply_token = 0xE00U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        g2 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_WRITE, NULL, sizeof(ureq));
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && action.result == VFS_RESULT_OK);
        memcpy(&ureq, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq));

        /* c1: MKDIR(/mnt/newdir) (MOUNT barrier, QUEUED behind c0); c3: STAT(/mnt/b.txt) (QUEUED behind MKDIR!) */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[1], GRANT_PERMISSION_READ, p_dir, sizeof(p_dir));
        req = vfs_core_test_request(context, VFS_MESSAGE_MKDIR);
        req.source = c_ep[1]; req.grant = g1; req.path_length = sizeof(p_dir); req.mode = 0755U; req.reply_token = 0xE01U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[3], GRANT_PERMISSION_READ, p_f2, sizeof(p_f2));
        req = vfs_core_test_request(context, VFS_MESSAGE_STAT);
        req.source = c_ep[3]; req.grant = g1; req.path_length = sizeof(p_f2); req.reply_token = 0xE02U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK && !action.active);

        /* Driver read returns AGAIN because c1 (MKDIR barrier) blocks c3! */
        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq3);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_AGAIN);

        /* Zero open writable fds, yet queued MKDIR MUST cause mount -o remount,ro to return BUSY! */
        {
            struct vfs_mount_wire wire;
            memset(&wire, 0, sizeof(wire));
            strcpy(wire.target, "/mnt"); wire.target_len = 4U;
            wire.flags = VFS_MOUNT_REMOUNT | VFS_MOUNT_RDONLY;
            g1 = vfs_test_fixture_add_application_grant(
                &context->fixture, context->application_endpoint, GRANT_PERMISSION_READ,
                (const uint8_t *)&wire, sizeof(wire)
            );
            req = vfs_core_test_request(context, VFS_MESSAGE_MOUNT);
            req.grant = g1; req.path_length = sizeof(wire);
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                        && action.result == VFS_RESULT_BUSY);
        }

        /* Cancel QUEUED c1 (MKDIR barrier) -> IMMEDIATELY unblocks c3 while c0 is STILL dispatched! */
        memset(&creq, 0, sizeof(creq));
        creq.command = VFS_CONTROL_INTERRUPT_PROCESS;
        creq.version = VFS_PROTOCOL_VERSION;
        creq.source = context->state.pm_endpoint;
        creq.reply_token = 0xE10U;
        creq.lifecycle_token = VFS_INTERRUPT_ALL;
        creq.child_endpoint = c_ep[1];
        EXPECT_TRUE(vfs_handle_control(&context->state, &creq, &context->fixture.io, &cact) == VFS_CORE_OK
                    && cact.result == VFS_CONTROL_RESULT_OK
                    && context->state.userfs_slots[0].queued_count == 1U);

        req = vfs_core_test_request(context, VFS_MESSAGE_READ);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g2; req.count = sizeof(ureq3);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_OK
                    && context->state.userfs_slots[0].dispatched_count == 2U);
        memcpy(&ureq3, vfs_test_fixture_application_bytes(&context->fixture, g2), sizeof(ureq3));
        EXPECT_TRUE(ureq3.op == USERFS_OP_STAT && strcmp(ureq3.path, "/b.txt") == 0);

        /* Cancel DISPATCHED c0; complete c3; umount MUST still fail BUSY while canceled c0 is in flight! */
        creq.reply_token = 0xE11U;
        creq.child_endpoint = c_ep[0];
        EXPECT_TRUE(vfs_handle_control(&context->state, &creq, &context->fixture.io, &cact) == VFS_CORE_OK
                    && cact.result == VFS_CONTROL_RESULT_OK
                    && context->state.userfs_slots[0].dispatched_count == 2U);

        memset(&uresp, 0, sizeof(uresp));
        uresp.magic = USERFS_PROTO_MAGIC; uresp.version = USERFS_PROTO_VERSION;
        uresp.req_id = ureq3.req_id; uresp.op = USERFS_OP_STAT; uresp.status = USERFS_OK;
        uresp.node_id = 20U; uresp.mode = RAMFS_MODE_REGULAR | 0644U;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->state.userfs_slots[0].dispatched_count == 1U
                    && context->state.userfs_slots[0].queued_count == 0U);

        g1 = vfs_test_fixture_add_application_grant(&context->fixture, context->application_endpoint, GRANT_PERMISSION_READ, p_mnt, sizeof(p_mnt));
        req = vfs_core_test_request(context, VFS_MESSAGE_UMOUNT);
        req.grant = g1; req.path_length = sizeof(p_mnt);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && action.result == VFS_RESULT_BUSY);

        /* Late reply for canceled c0 frees its slot cleanly */
        uresp.req_id = ureq.req_id;
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, drv_ep, GRANT_PERMISSION_READ, (const uint8_t *)&uresp, sizeof(uresp));
        req = vfs_core_test_request(context, VFS_MESSAGE_WRITE);
        req.source = drv_ep; req.descriptor = fd_drv; req.grant = g1; req.count = sizeof(uresp);
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->state.userfs_slots[0].dispatched_count == 0U);
    }

    /* 2. Queue cap (USERFS_SLOT_QUEUE_MAX=8) overflow -> BUSY + sibling mount still succeeds + crash drain! */
    {
        endpoint_t q_ep[9];
        for (size_t i = 0U; i < 9U; ++i) {
            q_ep[i] = UINT32_C(0x00001020) + (endpoint_t)i;
            EXPECT_TRUE(vfs_attach_console(&context->state, q_ep[i], 0, &attached) == VFS_CORE_OK
                        && attached == VFS_TRUSTED_OK);
            g1 = vfs_test_fixture_add_application_grant(&context->fixture, q_ep[i], GRANT_PERMISSION_READ, p_f1, sizeof(p_f1));
            req = vfs_core_test_request(context, VFS_MESSAGE_STAT);
            req.source = q_ep[i]; req.grant = g1; req.path_length = sizeof(p_f1); req.reply_token = 0xF00U + i;
            EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK);
            if (i < USERFS_SLOT_QUEUE_MAX) {
                EXPECT_TRUE(!action.active);
            } else {
                EXPECT_TRUE(action.active && action.result == VFS_RESULT_BUSY);
            }
        }
        EXPECT_TRUE(context->state.userfs_slots[0].queued_count == USERFS_SLOT_QUEUE_MAX);

        /* Sibling mount /mnt2 still accepts requests even while /mnt is at full queue cap! */
        g1 = vfs_test_fixture_add_application_grant(&context->fixture, c_ep[0], GRANT_PERMISSION_READ, p_sib, sizeof(p_sib));
        req = vfs_core_test_request(context, VFS_MESSAGE_STAT);
        req.source = c_ep[0]; req.grant = g1; req.path_length = sizeof(p_sib); req.reply_token = 0xF20U;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && !action.active && context->state.userfs_slots[1].queued_count == 1U);

        /* Driver 1 crash fails all 8 queued waiters on /mnt with VFS_RESULT_IO while leaving /mnt2 intact! */
        context->fixture.async_reply_count = 0U;
        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.source = drv_ep; req.descriptor = fd_drv;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == USERFS_SLOT_QUEUE_MAX
                    && context->state.userfs_slots[0].queued_count == 0U
                    && context->state.userfs_slots[1].queued_count == 1U);

        /* Driver 2 crash fails remaining /mnt2 waiter cleanly */
        context->fixture.async_reply_count = 0U;
        req = vfs_core_test_request(context, VFS_MESSAGE_CLOSE);
        req.source = drv2_ep; req.descriptor = fd_drv2;
        EXPECT_TRUE(vfs_handle_request(&context->state, &req, &context->fixture.io, &action) == VFS_CORE_OK
                    && context->fixture.async_reply_count == 1U
                    && context->fixture.async_replies[0].reply_token == 0xF20U
                    && context->fixture.async_replies[0].result == VFS_RESULT_IO);
    }

    EXPECT_TRUE(vfs_state_validate(&context->state) == VFS_CORE_OK);
    return true;
}

bool vfs_core_console_async_cleanup_run(
    struct vfs_core_test_context *context
)
{
    struct console_write_case write_case;

    return (
        nonblocking_console_read_releases_grant(context)
        && delayed_read_completion_is_exact(context)
        && prequeued_read_completion_is_exact(context)
        && direct_write_completion_is_exact(
            context,
            &write_case
        )
        && deferred_write_completion_is_exact(
            context,
            &write_case
        )
        && detach_before_read_completion_is_exact(context)
        && detach_after_read_completion_is_exact(context)
        && detach_during_write_completion_is_exact(context)
        && detach_during_pending_write_is_exact(context)
        && grant_and_request_id_failures_are_exact(context)
        && multi_pending_tty_and_cross_process_io_is_exact(context)
        && fb_input_multivt_devices_are_exact(context)
        && userfs_bridge_and_mount_lifecycle_are_exact(context)
        && userfs_multi_inflight_async_engine_is_exact(context)
        && userfs_multi_inflight_barriers_and_limits_are_exact(context)
    );
}

bool vfs_core_console_test_drain_run(
    struct vfs_core_test_context *context
)
{
    struct vfs_result_action action;
    uint64_t events;

    EXPECT_TRUE(vfs_core_test_initialize_full(context));
    context->fixture.tty_output_busy = true;
    EXPECT_TRUE(
        vfs_begin_test_drain(
            &context->state,
            context->application_endpoint,
            99,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && !action.active
        && context->state.pending_ops[0].state
            == VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE
        && context->state.pending_ops[0].reply_token == 99
        && context->state.pending_ops[0].request_id == 1
        && context->state.pending_ops[0].tty_grant == GRANT_NONE
        && context->fixture.backend_grant_count == 0
        && context->fixture.tty_output_length == 0
    );
    events = vfs_test_fixture_drain_output(&context->fixture);
    EXPECT_TRUE(
        events == TTY_EVENT_WRITABLE
        && vfs_handle_tty_notification(
            &context->state,
            events,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.active
        && action.reply_token == 99
        && action.request_type == VFS_TEST_MESSAGE_DRAIN
        && action.result == VFS_RESULT_OK
        && action.transferred_count == 0
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && context->state.next_tty_request_id == 2
        && context->fixture.backend_grant_count == 0
        && context->fixture.tty_output_length == 0
    );
    EXPECT_TRUE(
        vfs_begin_test_drain(
            &context->state,
            context->application_endpoint,
            100,
            &context->fixture.io,
            &action
        ) == VFS_CORE_OK
        && action.active
        && action.reply_token == 100
        && action.result == VFS_RESULT_OK
        && context->state.pending_ops[0].state == VFS_PENDING_NONE
        && context->state.next_tty_request_id == 3
    );
    return true;
}
