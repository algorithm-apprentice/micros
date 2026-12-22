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
