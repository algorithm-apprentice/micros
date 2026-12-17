#include "tests/host/vfs_core_test_fixture.h"
#include "tests/host/vfs_test_suites.h"
#include "lib/spawn/spawn_request.h"
#include "lib/vfs/vfs_protocol.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expression) \
    do { \
        if (!(expression)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); \
            return false; \
        } \
    } while (false)

static bool dispatch(
    struct vfs_core_test_context *context, const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    return micros_vfs_handle_request(&context->state, request, &context->fixture.io, action)
        == MICROS_VFS_CORE_OK;
}

static bool fd_call(
    struct vfs_core_test_context *context, micros_endpoint_t endpoint,
    uint32_t type, uint32_t fd, enum micros_vfs_result result
)
{
    struct micros_vfs_request request = vfs_core_test_request(context, type);
    struct micros_vfs_result_action action;

    request.source = endpoint;
    request.descriptor = fd;
    return dispatch(context, &request, &action) && action.active && action.result == result;
}

static bool shared_offset_and_flags(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_request request;
    uint32_t original;
    uint32_t duplicate;
    uint32_t writable;
    uint64_t node;
    uint64_t size;

    CHECK(vfs_core_test_initialize_full(context));
    request = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/etc/motd",
                                         MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CLOEXEC, 0);
    CHECK(dispatch(context, &request, &action) && action.active
          && action.result == MICROS_VFS_RESULT_OK);
    original = action.descriptor;
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, request.grant));

    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
    request.descriptor = original;
    request.target_descriptor = 6;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.descriptor == 6);
    duplicate = action.descriptor;
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
    request.descriptor = original;
    request.command = MICROS_VFS_FCNTL_GETFD;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.descriptor == MICROS_VFS_FD_CLOEXEC);
    request.descriptor = duplicate;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.descriptor == 0);
    request.command = MICROS_VFS_FCNTL_SETFD;
    request.argument = MICROS_VFS_FD_CLOEXEC;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request.command = MICROS_VFS_FCNTL_GETFL;
    request.argument = 0;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.descriptor == MICROS_VFS_OPEN_READ);

    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
    request.descriptor = duplicate;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.mode == (MICROS_RAMFS_MODE_REGULAR | 0644)
          && action.transferred_count == sizeof("micros test fixture\n") - 1);
    size = action.transferred_count;
    node = action.position;
    uint64_t old_put_count = context->fixture.putnode_count;
    request = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/etc/motd", 0, 0);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.position == node && action.transferred_count == size
          && context->fixture.putnode_count == old_put_count + 1);

    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    request.descriptor = original;
    request.command = MICROS_VFS_SEEK_END;
    request.seek_offset = -2;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.position == size - 2);
    request.descriptor = duplicate;
    request.command = MICROS_VFS_SEEK_CUR;
    request.seek_offset = INT64_MIN;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_RANGE);
    request.seek_offset = INT64_MAX;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_RANGE);
    request.seek_offset = 3;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.position == size + 1);
    request.descriptor = original;
    request.seek_offset = 0;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.position == size + 1);
    request.descriptor = 0;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_NOT_SEEKABLE);

    request = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/etc/motd", MICROS_VFS_OPEN_WRITE, 0);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    writable = action.descriptor;
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, request.grant));
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    request.descriptor = writable;
    request.command = MICROS_VFS_SEEK_SET;
    request.seek_offset = INT64_MAX;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.position == INT64_MAX);
    const uint8_t byte = 'x';
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    request.descriptor = writable;
    request.count = 1;
    request.grant = vfs_test_fixture_add_application_grant(&context->fixture, context->application_endpoint,
        MICROS_GRANT_PERMISSION_READ, &byte, sizeof(byte));
    size_t backend_calls = context->fixture.ramfs_calls;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_RANGE
          && context->fixture.ramfs_calls == backend_calls);
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    request.descriptor = writable;
    request.command = MICROS_VFS_SEEK_CUR;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.position == INT64_MAX);
    request.command = MICROS_VFS_SEEK_SET;
    request.seek_offset = MICROS_RAMFS_FILE_SIZE_MAX - 1;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    static const uint8_t excess[] = {'x', 'y'};
    request.descriptor = writable;
    request.count = sizeof(excess);
    request.grant = vfs_test_fixture_add_application_grant(&context->fixture, context->application_endpoint,
        MICROS_GRANT_PERMISSION_READ, excess, sizeof(excess));
    context->fixture.force_backend_grant_capacity = true;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_NO_SPACE);
    context->fixture.force_backend_grant_capacity = false;
    context->fixture.inject_ramfs_result = true;
    context->fixture.injected_ramfs_operation = MICROS_VFS_RAMFS_WRITE;
    context->fixture.injected_ramfs_result = MICROS_RAMFS_RESULT_RANGE;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_RANGE);

    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    request.descriptor = MICROS_VFS_DESCRIPTOR_CAPACITY;
    request.command = 3;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_MALFORMED);

    /* Directory rewind: lseek(dirfd, 0, SEEK_SET) resets position; other seeks return IS_DIRECTORY. */
    {
        uint32_t dir_fd;

        request = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/etc", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
        dir_fd = action.descriptor;
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, request.grant));

        request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
        request.descriptor = dir_fd;
        request.command = MICROS_VFS_SEEK_SET;
        request.seek_offset = 0;
        CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK && action.position == 0);

        request.seek_offset = 1;
        CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_IS_DIRECTORY);

        request.command = MICROS_VFS_SEEK_END;
        request.seek_offset = 0;
        CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_IS_DIRECTORY);

        request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_CLOSE);
        request.descriptor = dir_fd;
        CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    }
    request.type = MICROS_VFS_MESSAGE_FCNTL;
    request.command = MICROS_VFS_FCNTL_SETFD;
    request.argument = 4;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_MALFORMED);
    request.type = MICROS_VFS_MESSAGE_DUP;
    request.command = 0;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_MALFORMED);
    return true;
}

static const micros_endpoint_t first_writer = UINT32_C(0x2008);
static const micros_endpoint_t second_writer = UINT32_C(0x2009);

static bool share_end(
    struct vfs_core_test_context *context, uint32_t fd, micros_endpoint_t endpoint
)
{
    enum micros_vfs_trusted_result result;

    return micros_vfs_attach_console(&context->state, endpoint, 0, &result) == MICROS_VFS_CORE_OK
        && result == MICROS_VFS_TRUSTED_OK
        && micros_vfs_share_descriptor(&context->state, context->application_endpoint, fd,
                                       endpoint, fd, &result) == MICROS_VFS_CORE_OK
        && result == MICROS_VFS_TRUSTED_OK;
}

static struct micros_vfs_request transfer(
    struct vfs_core_test_context *context, micros_endpoint_t endpoint, uint32_t fd,
    uint64_t token, const uint8_t *data, uint32_t count
)
{
    struct micros_vfs_request request = vfs_core_test_request(context,
        data == NULL ? MICROS_VFS_MESSAGE_READ : MICROS_VFS_MESSAGE_WRITE);

    request.source = endpoint;
    request.descriptor = fd;
    request.reply_token = token;
    request.count = count;
    request.grant = vfs_test_fixture_add_application_grant(&context->fixture, endpoint,
        data == NULL ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ, data, count);
    return request;
}

static bool exit_process(struct vfs_core_test_context *context, micros_endpoint_t endpoint)
{
    struct micros_vfs_control_request request = vfs_core_test_exit_request(context, endpoint);
    struct micros_vfs_control_result_action action;

    return micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action)
        == MICROS_VFS_CORE_OK && action.active && action.result == MICROS_VFS_CONTROL_RESULT_OK;
}

static bool write_fifo_and_last_reader(struct vfs_core_test_context *context)
{
    uint8_t initial[MICROS_VFS_PIPE_BUF - 1];
    const uint8_t first[] = {'a', 'b'};
    const uint8_t second[] = {'c'};
    struct micros_vfs_result_action action;
    struct micros_vfs_request request;
    uint32_t rd;
    uint32_t wr;

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t owner = context->application_endpoint;
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    request.argument = MICROS_VFS_FD_CLOEXEC;
    CHECK(dispatch(context, &request, &action) && action.active
          && action.result == MICROS_VFS_RESULT_OK && action.descriptor == 3 && action.mode == 4);
    rd = action.descriptor;
    wr = action.mode;
    CHECK(share_end(context, wr, first_writer) && share_end(context, wr, second_writer));
    memset(initial, 'x', sizeof(initial));
    request = transfer(context, owner, wr, 10, initial, sizeof(initial));
    CHECK(dispatch(context, &request, &action) && action.active
          && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == sizeof(initial));
    request = transfer(context, first_writer, wr, 11, first, sizeof(first));
    CHECK(dispatch(context, &request, &action) && !action.active);
    request = transfer(context, second_writer, wr, 12, second, sizeof(second));
    CHECK(dispatch(context, &request, &action) && !action.active);

    request = transfer(context, owner, rd, 13, NULL, 1);
    CHECK(dispatch(context, &request, &action) && action.active && action.transferred_count == 1
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 11
          && context->fixture.async_replies[0].transferred_count == 2);
    request = transfer(context, owner, rd, 14, NULL, MICROS_VFS_PIPE_BUF);
    CHECK(dispatch(context, &request, &action) && action.active
          && action.transferred_count == MICROS_VFS_PIPE_BUF
          && context->fixture.async_reply_count == 2
          && context->fixture.async_replies[1].reply_token == 12);
    const uint8_t *bytes = vfs_test_fixture_application_bytes(&context->fixture, request.grant);
    CHECK(bytes != NULL && memcmp(bytes, initial, sizeof(initial) - 1) == 0
          && memcmp(bytes + sizeof(initial) - 1, first, sizeof(first)) == 0);
    request = transfer(context, owner, rd, 15, NULL, 4);
    CHECK(dispatch(context, &request, &action) && action.active && action.transferred_count == 1
          && vfs_test_fixture_application_bytes(&context->fixture, request.grant)[0] == 'c');

    request = transfer(context, first_writer, wr, 16, initial, sizeof(initial));
    CHECK(dispatch(context, &request, &action) && action.active && action.result == MICROS_VFS_RESULT_OK);
    request = transfer(context, second_writer, wr, 17, first, sizeof(first));
    CHECK(dispatch(context, &request, &action) && !action.active);
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
    request.descriptor = 15; /* A bad source must leave the last read end intact. */
    request.target_descriptor = rd;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_DESCRIPTOR
          && context->fixture.async_reply_count == 2);
    request.descriptor = wr;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.descriptor == rd && context->fixture.async_reply_count == 3
          && context->fixture.async_replies[2].reply_token == 17
          && context->fixture.async_replies[2].result == MICROS_VFS_RESULT_BROKEN_PIPE
          && context->fixture.async_replies[2].transferred_count == 0);
    request = transfer(context, owner, wr, 18, second, sizeof(second));
    CHECK(dispatch(context, &request, &action) && action.active
          && action.result == MICROS_VFS_RESULT_BROKEN_PIPE);
    CHECK(exit_process(context, first_writer) && exit_process(context, second_writer));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, rd, MICROS_VFS_RESULT_OK)
          && fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, wr, MICROS_VFS_RESULT_OK));
    return true;
}

static bool exit_unlinks_waiter(struct vfs_core_test_context *context, bool owns_last_reader)
{
    uint8_t bytes[MICROS_VFS_PIPE_BUF - 1] = {0};
    const uint8_t large[] = {1, 2};
    const uint8_t small = 3;
    struct micros_vfs_result_action action;
    struct micros_vfs_request request;
    enum micros_vfs_trusted_result trusted;

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t owner = context->application_endpoint;
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    uint32_t rd = action.descriptor;
    uint32_t wr = action.mode;

    CHECK(share_end(context, wr, first_writer) && share_end(context, wr, second_writer));
    if (owns_last_reader) {
        CHECK(micros_vfs_share_descriptor(&context->state, owner, rd, first_writer, rd, &trusted)
              == MICROS_VFS_CORE_OK && trusted == MICROS_VFS_TRUSTED_OK);
        CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, rd, MICROS_VFS_RESULT_OK));
    }
    request = transfer(context, owner, wr, 1, bytes, sizeof(bytes));
    CHECK(dispatch(context, &request, &action) && action.active && action.result == MICROS_VFS_RESULT_OK);
    request = transfer(context, first_writer, wr, 2, large, sizeof(large));
    CHECK(dispatch(context, &request, &action) && !action.active);
    request = transfer(context, second_writer, wr, 3, &small, 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    CHECK(exit_process(context, first_writer) && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 3);
    CHECK(context->fixture.async_replies[0].result == (owns_last_reader
          ? MICROS_VFS_RESULT_BROKEN_PIPE : MICROS_VFS_RESULT_OK));
    CHECK(context->fixture.async_replies[0].transferred_count == (owns_last_reader ? 0U : 1U));
    /* Reuse the process slot with a new endpoint generation. */
    CHECK(share_end(context, wr, first_writer + UINT32_C(0x1000)));
    CHECK(exit_process(context, first_writer + UINT32_C(0x1000)));
    return true;
}

static bool deferred_read_and_eof(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_request request;
    const uint8_t byte = 'q';

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t owner = context->application_endpoint;
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    uint32_t rd = action.descriptor;
    uint32_t wr = action.mode;

    CHECK(share_end(context, rd, first_writer) && share_end(context, rd, second_writer));
    request = transfer(context, first_writer, rd, 1, NULL, 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, request.grant));
    request = transfer(context, second_writer, rd, 2, NULL, 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    micros_grant_t read_grant = request.grant;
    request = transfer(context, owner, wr, 3, &byte, 1);
    CHECK(dispatch(context, &request, &action) && action.active && action.transferred_count == 1
          && context->fixture.async_reply_count == 2
          && context->fixture.async_replies[0].reply_token == 1
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_GRANT
          && context->fixture.async_replies[1].reply_token == 2
          && context->fixture.async_replies[1].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[1].transferred_count == 1
          && vfs_test_fixture_application_bytes(&context->fixture, read_grant)[0] == byte);
    request = transfer(context, first_writer, rd, 4, NULL, 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    request = transfer(context, second_writer, rd, 5, NULL, 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    CHECK(exit_process(context, owner) && context->fixture.async_reply_count == 4);
    for (size_t index = 2; index < 4; ++index) {
        const struct micros_vfs_result_action *reply = &context->fixture.async_replies[index];

        CHECK(reply->reply_token == index + 2 && reply->result == MICROS_VFS_RESULT_OK
              && reply->transferred_count == 0);
    }
    CHECK(exit_process(context, second_writer) && exit_process(context, first_writer));
    return true;
}

static bool pipe_progress_while_console_waits(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_request request;
    const uint8_t byte = 't';

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t owner = context->application_endpoint;
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    uint32_t rd = action.descriptor;
    uint32_t wr = action.mode;

    CHECK(share_end(context, rd, first_writer));
    request = transfer(context, first_writer, 0, 28, NULL, 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
    request.descriptor = wr;
    request.target_descriptor = 1;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK && action.descriptor == 1);
    request.source = first_writer;
    request.descriptor = rd;
    request.target_descriptor = 0;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_BUSY);
    request = transfer(context, owner, wr, 29, &byte, 1);
    CHECK(dispatch(context, &request, &action) && action.active
          && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 1);
    request = transfer(context, owner, rd, 30, NULL, 1);
    CHECK(dispatch(context, &request, &action) && action.active && action.transferred_count == 1
          && vfs_test_fixture_application_bytes(&context->fixture, request.grant)[0] == byte);
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, wr, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, 1, MICROS_VFS_RESULT_OK));
    request = transfer(context, owner, rd, 31, NULL, 1);
    CHECK(dispatch(context, &request, &action) && action.active && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 0);
    CHECK(vfs_test_fixture_complete_read(&context->fixture, &byte, 1));
    CHECK(micros_vfs_handle_tty_notification(&context->state, MICROS_TTY_EVENT_COMPLETION,
          &context->fixture.io, &action) == MICROS_VFS_CORE_OK && action.active
          && action.reply_token == 28 && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 1);
    return true;
}

static bool pipe_creation_failure_is_atomic(struct vfs_core_test_context *context)
{
    struct micros_vfs_request request;
    struct micros_vfs_result_action action;

    CHECK(vfs_core_test_initialize_full(context));
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
    request.descriptor = 1;
    for (uint32_t fd = 3; fd < MICROS_VFS_DESCRIPTOR_CAPACITY - 1; ++fd) {
        CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
              && action.descriptor == fd);
    }
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT);
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, 6, MICROS_VFS_RESULT_OK));
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.descriptor == 6 && action.mode == MICROS_VFS_DESCRIPTOR_CAPACITY - 1);
    return true;
}

static bool pipe_queue_checks_selected_links(struct vfs_core_test_context *context)
{
    struct micros_vfs_request request;
    struct micros_vfs_result_action action;
    const uint8_t byte = 'v';

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t owner = context->application_endpoint;
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    uint32_t rd = action.descriptor;
    uint32_t wr = action.mode;

    CHECK(share_end(context, rd, first_writer));
    request = transfer(context, first_writer, rd, 1, NULL, 1);
    CHECK(dispatch(context, &request, &action) && !action.active);

    size_t waiting_slot = 0;
    while (context->state.processes[waiting_slot].endpoint != first_writer) {
        ++waiting_slot;
        CHECK(waiting_slot < MICROS_VFS_PROCESS_CAPACITY);
    }
    struct micros_vfs_pipe_waiter *waiter = &context->state.waiters[waiting_slot].pipe;
    waiter->previous = (uint16_t)(waiting_slot + 1);
    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_ERROR_INVARIANT);

    /* A request for another pipe must not walk this queue. A selected
     * transfer still rejects the invalid neighbor before copying any data. */
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request = transfer(context, owner, action.mode, 2, &byte, 1);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request = transfer(context, owner, wr, 3, &byte, 1);
    size_t copies = context->fixture.client_copy_calls;
    CHECK(micros_vfs_handle_request(&context->state, &request, &context->fixture.io, &action)
          == MICROS_VFS_CORE_ERROR_INVARIANT && context->fixture.client_copy_calls == copies);
    waiter->previous = 0;
    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && context->fixture.async_reply_count == 1 && context->fixture.async_replies[0].reply_token == 1);
    return true;
}

static struct micros_vfs_request path_request(
    struct vfs_core_test_context *context, micros_endpoint_t endpoint, uint32_t type,
    uint64_t token, const char *path
)
{
    size_t length = strlen(path) + 1;
    struct micros_vfs_request request = vfs_core_test_request(context, type);

    request.source = endpoint;
    request.reply_token = token;
    request.path_length = (uint32_t)length;
    request.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, endpoint, MICROS_GRANT_PERMISSION_READ,
        (const uint8_t *)path, length
    );
    return request;
}

static struct micros_vfs_request two_path_request(
    struct vfs_core_test_context *context, micros_endpoint_t endpoint, uint32_t type,
    uint64_t token, const char *old_path, const char *new_path
)
{
    uint8_t packed[MICROS_VFS_PATH_MAX * 2 + 2];
    size_t old_len = strlen(old_path) + 1;
    size_t new_len = strlen(new_path) + 1;
    struct micros_vfs_request request = vfs_core_test_request(context, type);

    memcpy(packed, old_path, old_len);
    memcpy(packed + old_len, new_path, new_len);
    request.source = endpoint;
    request.reply_token = token;
    request.path_length = (uint32_t)old_len;
    request.count = (uint32_t)new_len;
    request.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, endpoint, MICROS_GRANT_PERMISSION_READ,
        packed, old_len + new_len
    );
    return request;
}

static bool flags_truncate_mutations_and_fsync(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    uint32_t fd_a;
    uint32_t fd_b;
    uint32_t rd;
    uint32_t wr;
    uint8_t fill[MICROS_VFS_PIPE_BUF];
    const uint8_t one = 'Z';

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t owner = context->application_endpoint;

    /* 1. O_CREAT | O_APPEND + F_GETFL/F_SETFL toggling O_APPEND and O_NONBLOCK. */
    req = path_request(context, owner, MICROS_VFS_MESSAGE_OPEN, 100, "/log");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
        | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_APPEND;
    req.mode = 0644;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_a = act.descriptor;

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
    req.descriptor = fd_a;
    req.command = MICROS_VFS_FCNTL_GETFL;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE | MICROS_VFS_OPEN_APPEND));

    /* Write "ab", seek to 0, write "cd" under O_APPEND -> file must be "abcd"! */
    req = transfer(context, owner, fd_a, 101, (const uint8_t *)"ab", 2);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 2);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    req.descriptor = fd_a;
    req.command = MICROS_VFS_SEEK_SET;
    req.seek_offset = 0;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 0);
    req = transfer(context, owner, fd_a, 102, (const uint8_t *)"cd", 2);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 4);

    /* Clear O_APPEND via F_SETFL, seek to 1, overwrite "XY" -> file becomes "aXYd"! */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
    req.descriptor = fd_a;
    req.command = MICROS_VFS_FCNTL_SETFL;
    req.argument = 0;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req.command = MICROS_VFS_FCNTL_GETFL;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE));
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    req.descriptor = fd_a;
    req.command = MICROS_VFS_SEEK_SET;
    req.seek_offset = 1;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = transfer(context, owner, fd_a, 103, (const uint8_t *)"XY", 2);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 3);

    /* 2. FTRUNCATE shrink & TRUNCATE by path sync cached vnode->size across open descriptors! */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FTRUNCATE);
    req.descriptor = fd_a;
    req.seek_offset = 2;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
    req.descriptor = fd_a;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 2);

    req = path_request(context, owner, MICROS_VFS_MESSAGE_TRUNCATE, 104, "/log");
    req.seek_offset = 5;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
    req.descriptor = fd_a;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5);

    /* 3. O_TRUNC on OPEN (rejected without O_WRITE; truncates to 0 with O_WRITE). */
    req = path_request(context, owner, MICROS_VFS_MESSAGE_OPEN, 105, "/log");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_TRUNC;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, owner, MICROS_VFS_MESSAGE_OPEN, 106, "/log");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_b = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
    req.descriptor = fd_a;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 0);

    /* 4. FSYNC (OK on regular file, NOT_SEEKABLE on console & pipe). */
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_FSYNC, fd_a, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_FSYNC, 0, MICROS_VFS_RESULT_NOT_SEEKABLE));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, fd_a, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, fd_b, MICROS_VFS_RESULT_OK));

    /* 5. RENAME, LINK (NOT_SUPPORTED on RAMFS), UNLINK, MKDIR, RMDIR. */
    req = two_path_request(context, owner, MICROS_VFS_MESSAGE_LINK, 107, "/log", "/log2");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);
    req = two_path_request(context, owner, MICROS_VFS_MESSAGE_RENAME, 108, "/log", "/log2");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, owner, MICROS_VFS_MESSAGE_STAT, 109, "/log");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, owner, MICROS_VFS_MESSAGE_UNLINK, 110, "/log2");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = path_request(context, owner, MICROS_VFS_MESSAGE_MKDIR, 111, "/d1");
    req.mode = 0755;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, owner, MICROS_VFS_MESSAGE_MKDIR, 112, "/d1/sub");
    req.mode = 0755;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, owner, MICROS_VFS_MESSAGE_RMDIR, 113, "/d1");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_EMPTY);
    req = path_request(context, owner, MICROS_VFS_MESSAGE_RMDIR, 114, "/d1/sub");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, owner, MICROS_VFS_MESSAGE_RMDIR, 115, "/d1");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 6. O_NONBLOCK on anonymous pipes via F_SETFL -> EAGAIN on empty read & full write! */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    rd = act.descriptor;
    wr = act.mode;
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_FSYNC, rd, MICROS_VFS_RESULT_NOT_SEEKABLE));
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
    req.descriptor = rd;
    req.command = MICROS_VFS_FCNTL_SETFL;
    req.argument = MICROS_VFS_OPEN_NONBLOCK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req.descriptor = wr;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = transfer(context, owner, rd, 116, NULL, 1);
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_AGAIN);
    memset(fill, 'p', sizeof(fill));
    req = transfer(context, owner, wr, 117, fill, sizeof(fill));
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    req = transfer(context, owner, wr, 118, &one, 1);
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_AGAIN);
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, rd, MICROS_VFS_RESULT_OK));
    req = transfer(context, owner, wr, 119, &one, 1);
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_BROKEN_PIPE);
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, wr, MICROS_VFS_RESULT_OK));
    return true;
}

static bool named_fifo_rendezvous_and_lifecycle(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    enum micros_vfs_trusted_result trusted;
    uint32_t fd_rd;
    uint32_t fd_wr;
    uint32_t fd_rw;
    const uint8_t msg[] = "fifo-ok";

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t p1 = context->application_endpoint;
    CHECK(micros_vfs_attach_console(&context->state, first_writer, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_attach_console(&context->state, second_writer, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);

    /* 1. mkfifo + stat sees MICROS_VFS_MODE_FIFO + backend handle. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKFIFO, 200, "/myfifo");
    req.mode = 0640;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 201, "/myfifo");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_VFS_MODE_FIFO | 0640U) && act.transferred_count == 0
          && (act.position >> 32) != 0);

    /* 2. O_WRONLY | O_NONBLOCK with no reader -> NO_DEVICE (ENXIO). */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 202, "/myfifo");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_NONBLOCK;
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_NO_DEVICE);

    /* 3. O_RDONLY | O_NONBLOCK succeeds immediately without writer; read returns EOF. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 203, "/myfifo");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NONBLOCK;
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    fd_rd = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
    req.descriptor = fd_rd;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_VFS_MODE_FIFO | 0640U) && (act.position >> 32) != 0);
    req = transfer(context, p1, fd_rd, 204, NULL, 4);
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_rd, MICROS_VFS_RESULT_OK));

    /* 4. Blocking open rendezvous: p1 and second_writer block in O_RDONLY;
     * first_writer opens O_WRONLY -> wakes BOTH readers! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 205, "/myfifo");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CLOEXEC;
    CHECK(dispatch(context, &req, &act) && !act.active);
    req = path_request(context, second_writer, MICROS_VFS_MESSAGE_OPEN, 206, "/myfifo");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch(context, &req, &act) && !act.active);

    req = path_request(context, first_writer, MICROS_VFS_MESSAGE_OPEN, 207, "/myfifo");
    req.open_flags = MICROS_VFS_OPEN_WRITE;
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK
          && context->fixture.async_reply_count == 2
          && context->fixture.async_replies[0].reply_token == 205
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[1].reply_token == 206
          && context->fixture.async_replies[1].result == MICROS_VFS_RESULT_OK);
    fd_wr = act.descriptor;
    fd_rd = context->fixture.async_replies[0].descriptor;
    uint32_t fd_rd2 = context->fixture.async_replies[1].descriptor;

    /* Unlink FIFO while open: path gone, existing descriptors still pass bytes! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 208, "/myfifo");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = transfer(context, first_writer, fd_wr, 209, msg, sizeof(msg));
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == sizeof(msg));
    req = transfer(context, p1, fd_rd, 210, NULL, sizeof(msg));
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == sizeof(msg)
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), msg, sizeof(msg)) == 0);
    CHECK(fd_call(context, first_writer, MICROS_VFS_MESSAGE_CLOSE, fd_wr, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_rd, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, second_writer, MICROS_VFS_MESSAGE_CLOSE, fd_rd2, MICROS_VFS_RESULT_OK));

    /* 5. O_RDWR opens immediately and loops bytes back; exit while blocked in open reclaims pipe! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKFIFO, 211, "/fifo2");
    req.mode = 0600;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 212, "/fifo2");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE;
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    fd_rw = act.descriptor;
    req = transfer(context, p1, fd_rw, 213, msg, 4);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 4);
    req = transfer(context, p1, fd_rw, 214, NULL, 4);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 4);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_rw, MICROS_VFS_RESULT_OK));

    /* Exit while sole blocked opener on /fifo2 must cleanly cancel and reclaim pipe & vnode! */
    req = path_request(context, first_writer, MICROS_VFS_MESSAGE_OPEN, 215, "/fifo2");
    req.open_flags = MICROS_VFS_OPEN_WRITE;
    CHECK(dispatch(context, &req, &act) && !act.active);
    CHECK(exit_process(context, first_writer));
    CHECK(exit_process(context, second_writer));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 216, "/fifo2");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Creating or traversing ".." inside an unlinked cwd fails cleanly with NOT_FOUND. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 217, "/gone");
    req.mode = 0755;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHDIR, 218, "/gone");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_RMDIR, 219, "/gone");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 220, "sub");
    req.mode = 0755;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKFIFO, 221, "p");
    req.mode = 0600;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 222, "f");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0600;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 223, "..");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHDIR, 224, "/");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    return true;
}

static uint64_t recorded_pm_notifications;
static bool fake_notify_pm_result = true;

static bool fake_notify_pm(void *context, uint64_t events)
{
    (void)context;
    recorded_pm_notifications |= events;
    return fake_notify_pm_result;
}

static bool fake_file_pending_true(void *context, micros_endpoint_t application)
{
    (void)context;
    (void)application;
    return true;
}

static bool fifo_session_reset_and_edge_cases(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    enum micros_vfs_trusted_result trusted;

    CHECK(vfs_core_test_initialize_full(context));
    micros_endpoint_t p1 = context->application_endpoint;

    /* Finding 4: closing all active FIFO ends while a new opener is parked clears stale bytes. */
    {
        const micros_endpoint_t w2 = p1 + 0x10U;
        const micros_endpoint_t w3 = p1 + 0x20U;
        const micros_endpoint_t r4 = p1 + 0x30U;
        uint32_t fd_r1;
        uint32_t fd_w2;
        uint32_t fd_w3;
        uint32_t fd_r4;

        CHECK(micros_vfs_attach_console(&context->state, w2, 0, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK
              && micros_vfs_attach_console(&context->state, w3, 0, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK
              && micros_vfs_attach_console(&context->state, r4, 0, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_MKFIFO, 225, "/fifo3");
        req.mode = 0600;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 226, "/fifo3");
        req.open_flags = MICROS_VFS_OPEN_READ;
        CHECK(dispatch(context, &req, &act) && !act.active);
        context->fixture.async_reply_count = 0;
        req = path_request(context, w2, MICROS_VFS_MESSAGE_OPEN, 227, "/fifo3");
        req.open_flags = MICROS_VFS_OPEN_WRITE;
        CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK
              && context->fixture.async_reply_count == 1);
        fd_w2 = act.descriptor;
        fd_r1 = context->fixture.async_replies[0].descriptor;
        req = transfer(context, w2, fd_w2, 228, (const uint8_t *)"STALE", 5);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == 5);
        /* Close reader; w3 blocks on open(O_WRONLY); then w2 closes -> session ends, bytes cleared. */
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_r1, MICROS_VFS_RESULT_OK));
        req = path_request(context, w3, MICROS_VFS_MESSAGE_OPEN, 229, "/fifo3");
        req.open_flags = MICROS_VFS_OPEN_WRITE;
        CHECK(dispatch(context, &req, &act) && !act.active);
        CHECK(fd_call(context, w2, MICROS_VFS_MESSAGE_CLOSE, fd_w2, MICROS_VFS_RESULT_OK));
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
        /* New session: r4 opens O_RDONLY, wakes w3; w3 writes "NEW", r4 must read "NEW" not "STALE". */
        context->fixture.async_reply_count = 0;
        req = path_request(context, r4, MICROS_VFS_MESSAGE_OPEN, 230, "/fifo3");
        req.open_flags = MICROS_VFS_OPEN_READ;
        CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK
              && context->fixture.async_reply_count == 1);
        fd_r4 = act.descriptor;
        fd_w3 = context->fixture.async_replies[0].descriptor;
        req = transfer(context, w3, fd_w3, 231, (const uint8_t *)"NEW", 3);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == 3);
        req = transfer(context, r4, fd_r4, 232, NULL, 5);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == 3
              && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "NEW", 3) == 0);
        CHECK(fd_call(context, w3, MICROS_VFS_MESSAGE_CLOSE, fd_w3, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, r4, MICROS_VFS_MESSAGE_CLOSE, fd_r4, MICROS_VFS_RESULT_OK));
        CHECK(exit_process(context, w2) && exit_process(context, w3) && exit_process(context, r4));
        req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 233, "/fifo3");
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    /* Finding 5: O_RDONLY | O_CREAT | O_TRUNC on missing path fails ACCESS without creating file. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 234, "/no_orphan");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC;
    req.mode = 0600;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 235, "/no_orphan");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    /* Finding 6: rename with trailing slash on non-directory fails NOT_DIRECTORY; dir succeeds. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 236, "/rf");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE;
    req.mode = 0600;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 237, "/rf/", "/rf2");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 238, "/rf", "/rf2/");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 239, "/rf");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 240, "/rd1");
    req.mode = 0755;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 241, "/rd1/", "/rd2/");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_RMDIR, 242, "/rd2");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Finding 7: > MICROS_VFS_NAME_MAX component returns RANGE; multi-slash root returns exact error. */
    {
        char overlong[MICROS_VFS_NAME_MAX + 3];

        overlong[0] = '/';
        memset(overlong + 1, 'x', MICROS_VFS_NAME_MAX + 1);
        overlong[MICROS_VFS_NAME_MAX + 2] = 0;

        req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 243, overlong);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_RMDIR, 244, overlong);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_MKFIFO, 245, overlong);
        req.mode = 0600;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 246, overlong);
        req.mode = 0755;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 247, overlong, "/y");
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 248, "///");
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_IS_DIRECTORY);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_RMDIR, 249, "///");
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
        req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 250, "///", "/y");
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
    }

    /* ADR-0160: VFS_CONTROL_INTERRUPT_PROCESS cancels blocked pipe read & FIFO open with EINTR. */
    {
        struct micros_vfs_control_request ctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS,
            .source = context->state.pm_endpoint,
            .reply_token = 900,
            .child_endpoint = p1,
        };
        struct micros_vfs_control_result_action ctrl_act;
        uint32_t pr;
        uint32_t pw;

        /* No-op when process is not blocked in VFS. */
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.active && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK);

        /* Interrupt blocked pipe read. */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
        req.source = p1;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        pr = act.descriptor;
        pw = act.mode;
        req = transfer(context, p1, pr, 251, NULL, 8);
        CHECK(dispatch(context, &req, &act) && !act.active);
        context->fixture.async_reply_count = 0;
        ctrl.reply_token = 901;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.active && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 251
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pr, MICROS_VFS_RESULT_OK)
              && fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pw, MICROS_VFS_RESULT_OK));

        /* Interrupt blocked FIFO open and verify pipe + vnode are reclaimed cleanly. */
        req = path_request(context, p1, MICROS_VFS_MESSAGE_MKFIFO, 252, "/eintr_fifo");
        req.mode = 0600;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 253, "/eintr_fifo");
        req.open_flags = MICROS_VFS_OPEN_READ;
        CHECK(dispatch(context, &req, &act) && !act.active);
        context->fixture.async_reply_count = 0;
        ctrl.reply_token = 902;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.active && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 253
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 254, "/eintr_fifo");
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool console_interrupt_and_file_pending_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    struct micros_vfs_control_result_action ctrl_act;
    micros_endpoint_t p1;

    CHECK(vfs_core_test_initialize_full(context));
    p1 = context->application_endpoint;
    struct micros_vfs_control_request ctrl = {
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS,
        .source = context->state.pm_endpoint,
        .reply_token = 903,
        .child_endpoint = p1,
    };

    /* Finding 6: interrupt a pending TTY console read when TTY cleanly cancels -> EINTR;
     * when TTY already completed (TTY_RESULT_REQUEST) -> collect and deliver OK + bytes! */
    req = transfer(context, p1, 0, 255, NULL, 4);
    CHECK(dispatch(context, &req, &act) && !act.active);
    context->fixture.async_reply_count = 0;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &ctrl_act)
              == MICROS_VFS_CORE_OK
          && ctrl_act.active && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 255
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);

    req = transfer(context, p1, 0, 256, NULL, 4);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK | MICROS_VFS_READ_FLAG_DEADLINE;
    req.read_deadline = 300;
    req.read_interval = 2;
    CHECK(dispatch(context, &req, &act) && !act.active);
    CHECK(vfs_test_fixture_complete_read(&context->fixture, (const uint8_t *)"HI!", 3));
    context->fixture.read_completion_timestamp = 200;
    context->fixture.async_reply_count = 0;
    ctrl.reply_token = 904;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &ctrl_act)
              == MICROS_VFS_CORE_OK
          && ctrl_act.active && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 256
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[0].transferred_count == 3
          && context->fixture.async_replies[0].position == 200
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "HI!", 3)
              == 0);
    /* Drain the completion-notice debt cleanly. */
    CHECK(micros_vfs_handle_tty_notification(
              &context->state, MICROS_TTY_EVENT_COMPLETION, &context->fixture.io, &act
          ) == MICROS_VFS_CORE_OK && !act.active);

    /* Finding 1 (VFS): active MAP_FILE for target makes INTERRUPT_PROCESS return STATE. */
    context->fixture.io.file_pending = fake_file_pending_true;
    ctrl.reply_token = 905;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &ctrl_act)
              == MICROS_VFS_CORE_OK
          && ctrl_act.active && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_STATE);
    context->fixture.io.file_pending = NULL;

    /* ADR-0161: CHECK_TTY, SYNC_JOB_STATE, background console read SIGTTIN + POP_BG_TTIN,
     * and TTY signal notification forwarding to PM. */
    {
        uint32_t pr;
        uint32_t pw;
        struct micros_vfs_control_request jctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->state.pm_endpoint,
            .child_endpoint = p1,
        };

        /* CHECK_TTY: fd 0 (console) -> OK, fd 9 (closed) -> DESCRIPTOR, pipe -> STATE. */
        jctrl.command = MICROS_VFS_CONTROL_CHECK_TTY;
        jctrl.reply_token = 910;
        jctrl.request_size = 0;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK);
        jctrl.request_size = 9;
        jctrl.reply_token = 911;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_DESCRIPTOR);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
        req.source = p1;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        pr = act.descriptor;
        pw = act.mode;
        jctrl.request_size = pr;
        jctrl.reply_token = 912;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_STATE);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pr, MICROS_VFS_RESULT_OK)
              && fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pw, MICROS_VFS_RESULT_OK));

        /* TTY signal events forward non-blockingly to PM without disturbing pending I/O. */
        recorded_pm_notifications = 0;
        context->fixture.io.notify_pm = fake_notify_pm;
        CHECK(micros_vfs_handle_tty_notification(
                  &context->state,
                  MICROS_TTY_EVENT_SIGINT | MICROS_TTY_EVENT_SIGTSTP,
                  &context->fixture.io, &act
              ) == MICROS_VFS_CORE_OK
              && !act.active
              && recorded_pm_notifications
                  == (MICROS_VFS_PM_EVENT_SIGINT | MICROS_VFS_PM_EVENT_SIGTSTP));

        /* Move p1 into background pgid=7 while foreground is pgid=1 -> console read parks
         * and notifies PM; POP_BG_TTIN peeks p1 and replies IO/EINTR cleanly! */
        jctrl.command = MICROS_VFS_CONTROL_SYNC_JOB_STATE;
        jctrl.reply_token = 913;
        jctrl.lifecycle_token = 1; /* ctty_sid */
        jctrl.descriptor_token = 1; /* ctty_fg_pgid */
        jctrl.semantic_pid = 7; /* target pgid */
        jctrl.image_token = 1; /* target sid */
        jctrl.request_size = 1; /* has_ctty = true */
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK);

        recorded_pm_notifications = 0;
        req = transfer(context, p1, 0, 260, NULL, 4);
        CHECK(dispatch(context, &req, &act) && !act.active
              && recorded_pm_notifications == MICROS_VFS_PM_EVENT_BG_TTIN);

        jctrl.command = MICROS_VFS_CONTROL_POP_BG_TTIN;
        jctrl.reply_token = 914;
        jctrl.lifecycle_token = MICROS_VFS_BG_TTIN_PEEK;
        jctrl.child_endpoint = 0;
        jctrl.descriptor_token = 0;
        jctrl.semantic_pid = 0;
        jctrl.image_token = 0;
        jctrl.request_size = 0;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
              && ctrl_act.descriptor_token == p1);

        context->fixture.async_reply_count = 0;
        jctrl.reply_token = 915;
        jctrl.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_IO;
        jctrl.child_endpoint = p1;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 260
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_IO);

        /* If notify_pm fails (e.g., VFS->NOTIFY->PM unauthorized), background read returns IO
         * immediately without parking bg_ttin_pending. */
        fake_notify_pm_result = false;
        req = transfer(context, p1, 0, 261, NULL, 4);
        CHECK(dispatch(context, &req, &act) && act.active
              && act.result == MICROS_VFS_RESULT_IO);
        jctrl.lifecycle_token = MICROS_VFS_BG_TTIN_PEEK;
        jctrl.child_endpoint = 0;
        jctrl.reply_token = 916;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.descriptor_token == 0);
        fake_notify_pm_result = true;

        /* Move p1 back to foreground (pgid=1) and verify MICROS_VFS_INTERRUPT_CONSOLE_ONLY:
         * 1. Leaves pipe waiters intact; 2. Cancels pending console read cleanly! */
        jctrl.command = MICROS_VFS_CONTROL_SYNC_JOB_STATE;
        jctrl.reply_token = 917;
        jctrl.child_endpoint = p1;
        jctrl.lifecycle_token = 1;
        jctrl.descriptor_token = 1;
        jctrl.semantic_pid = 1;
        jctrl.image_token = 1;
        jctrl.request_size = 1;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK);

        /* Pipe waiter stays parked on CONSOLE_ONLY interrupt. */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_VFS_PROTOCOL_VERSION;
        req.type = MICROS_VFS_MESSAGE_PIPE;
        req.source = p1;
        req.reply_token = 262;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        pr = act.descriptor;
        pw = act.mode;
        req = transfer(context, p1, pr, 263, NULL, 4);
        CHECK(dispatch(context, &req, &act) && !act.active);
        context->fixture.async_reply_count = 0;
        memset(&jctrl, 0, sizeof(jctrl));
        jctrl.version = MICROS_VFS_PROTOCOL_VERSION;
        jctrl.command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS;
        jctrl.source = context->state.pm_endpoint;
        jctrl.reply_token = 918;
        jctrl.lifecycle_token = MICROS_VFS_INTERRUPT_CONSOLE_ONLY;
        jctrl.child_endpoint = p1;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
              && context->fixture.async_reply_count == 0);
        /* Full interrupt wakes the pipe waiter. */
        jctrl.lifecycle_token = MICROS_VFS_INTERRUPT_ALL;
        jctrl.reply_token = 919;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pr, MICROS_VFS_RESULT_OK)
              && fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pw, MICROS_VFS_RESULT_OK));

        /* Console read IS cancelled by CONSOLE_ONLY interrupt, freeing state->pending! */
        req = transfer(context, p1, 0, 264, NULL, 4);
        CHECK(dispatch(context, &req, &act) && !act.active
              && context->state.pending.state == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION);
        context->fixture.async_reply_count = 0;
        jctrl.lifecycle_token = MICROS_VFS_INTERRUPT_CONSOLE_ONLY;
        jctrl.reply_token = 920;
        CHECK(micros_vfs_handle_control(&context->state, &jctrl, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_OK
              && context->state.pending.state == MICROS_VFS_PENDING_NONE
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 264
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);
        context->fixture.io.notify_pm = NULL;
    }

    /* STATVFS and FSTATVFS: live backend stats on root/file, synthetic stats on console, ENOENT on missing. */
    {
        struct micros_vfs_statvfs sv = {0};
        struct micros_vfs_statvfs sv_dev = {0};
        uint8_t sv_buf[sizeof(struct micros_vfs_statvfs)] = {0};

        sv_buf[0] = '/';
        sv_buf[1] = '\0';
        memset(&req, 0, sizeof(req));
        req.version = MICROS_VFS_PROTOCOL_VERSION;
        req.type = MICROS_VFS_MESSAGE_STATVFS;
        req.source = p1;
        req.reply_token = 270;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
            sv_buf, sizeof(sv_buf)
        );
        req.path_length = 2;
        req.count = sizeof(struct micros_vfs_statvfs);
        CHECK(dispatch(context, &req, &act)
              && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == sizeof(struct micros_vfs_statvfs));
        memcpy(&sv, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(sv));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(sv.bsize == MICROS_RAMFS_BLOCK_SIZE && sv.frsize == MICROS_RAMFS_BLOCK_SIZE
              && sv.blocks == MICROS_RAMFS_BLOCK_CAPACITY && sv.bfree <= sv.blocks
              && sv.files == MICROS_RAMFS_NODE_CAPACITY && sv.ffree <= sv.files
              && sv.fsid == MICROS_RAMFS_SERVICE_ID && sv.namemax == MICROS_RAMFS_NAME_MAX);

        memset(sv_buf, 0, sizeof(sv_buf));
        memcpy(sv_buf, "/missing_sv", 12);
        req.reply_token = 271;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
            sv_buf, sizeof(sv_buf)
        );
        req.path_length = 12;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));

        /* FSTATVFS on console fd 0 returns synthetic VFS dev stats. */
        memset(sv_buf, 0, sizeof(sv_buf));
        memset(&req, 0, sizeof(req));
        req.version = MICROS_VFS_PROTOCOL_VERSION;
        req.type = MICROS_VFS_MESSAGE_FSTATVFS;
        req.source = p1;
        req.reply_token = 272;
        req.descriptor = 0;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, sv_buf, sizeof(sv_buf)
        );
        req.count = sizeof(struct micros_vfs_statvfs);
        CHECK(dispatch(context, &req, &act)
              && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == sizeof(struct micros_vfs_statvfs));
        memcpy(&sv_dev, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(sv_dev));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(sv_dev.bsize == MICROS_VFS_TRANSFER_MAX && sv_dev.blocks == 0
              && sv_dev.fsid == MICROS_VFS_SERVICE_ID);

        /* STATVFS on synthetic /dev paths returns synthetic VFS dev stats (not EACCES),
         * while nonexistent /dev/pts/9 returns NOT_FOUND. */
        static const char *const dev_paths[] = {"/dev/console", "/dev/tty", "/dev/ptmx"};
        for (size_t di = 0; di < sizeof(dev_paths) / sizeof(dev_paths[0]); ++di) {
            size_t plen = strlen(dev_paths[di]) + 1U;

            memset(sv_buf, 0, sizeof(sv_buf));
            memcpy(sv_buf, dev_paths[di], plen);
            memset(&req, 0, sizeof(req));
            req.version = MICROS_VFS_PROTOCOL_VERSION;
            req.type = MICROS_VFS_MESSAGE_STATVFS;
            req.source = p1;
            req.reply_token = 273 + di;
            req.grant = vfs_test_fixture_add_application_grant(
                &context->fixture, p1,
                MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
                sv_buf, sizeof(sv_buf)
            );
            req.path_length = (uint32_t)plen;
            req.count = sizeof(struct micros_vfs_statvfs);
            CHECK(dispatch(context, &req, &act)
                  && act.result == MICROS_VFS_RESULT_OK
                  && act.transferred_count == sizeof(struct micros_vfs_statvfs));
            memcpy(&sv_dev, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(sv_dev));
            CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
            CHECK(sv_dev.bsize == MICROS_VFS_TRANSFER_MAX && sv_dev.blocks == 0
                  && sv_dev.fsid == MICROS_VFS_SERVICE_ID);
        }
        memset(sv_buf, 0, sizeof(sv_buf));
        memcpy(sv_buf, "/dev/pts/9", 11);
        memset(&req, 0, sizeof(req));
        req.version = MICROS_VFS_PROTOCOL_VERSION;
        req.type = MICROS_VFS_MESSAGE_STATVFS;
        req.source = p1;
        req.reply_token = 276;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
            sv_buf, sizeof(sv_buf)
        );
        req.path_length = 11;
        req.count = sizeof(struct micros_vfs_statvfs);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    }

    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool sync_cred_ids(
    struct vfs_core_test_context *context,
    micros_endpoint_t ep,
    uint32_t ruid,
    uint32_t euid,
    uint32_t rgid,
    uint32_t egid
)
{
    struct micros_vfs_control_request ctrl = {
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_SYNC_CRED,
        .source = context->state.pm_endpoint,
        .reply_token = 950,
        .lifecycle_token = MICROS_VFS_SYNC_CRED_IDS | ((uint64_t)ep << 32),
        .semantic_pid = (uint64_t)ruid | ((uint64_t)euid << 32),
        .image_token = (uint64_t)rgid | ((uint64_t)egid << 32),
    };
    struct micros_vfs_control_result_action act;

    return micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &act)
        == MICROS_VFS_CORE_OK
        && act.result == MICROS_VFS_CONTROL_RESULT_OK;
}

static bool sync_cred_groups(
    struct vfs_core_test_context *context,
    micros_endpoint_t ep,
    uint8_t ngroups,
    uint32_t g0,
    uint32_t g1
)
{
    struct micros_vfs_control_request ctrl = {
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_SYNC_CRED,
        .source = context->state.pm_endpoint,
        .reply_token = 951,
        .lifecycle_token = MICROS_VFS_SYNC_CRED_GROUPS
            | ((uint64_t)ngroups << 8)
            | ((uint64_t)ep << 32),
        .semantic_pid = (uint64_t)g0 | ((uint64_t)g1 << 32),
    };
    struct micros_vfs_control_result_action act;

    return micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &act)
        == MICROS_VFS_CORE_OK
        && act.result == MICROS_VFS_CONTROL_RESULT_OK;
}

static bool credentials_and_permissions_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    micros_endpoint_t p1;
    uint32_t fd;

    CHECK(vfs_core_test_initialize_full(context));
    p1 = context->application_endpoint;

    /* 1. UMASK defaults to 0022; setting 0077 masks 0666->0600 and 0777->0700. */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_VFS_PROTOCOL_VERSION;
    req.type = MICROS_VFS_MESSAGE_UMASK;
    req.source = p1;
    req.reply_token = 601;
    req.mode = 0077;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == MICROS_VFS_DEFAULT_UMASK);

    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 602, "/masked");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0666;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_FSTAT, fd, MICROS_VFS_RESULT_OK));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 603, "/masked");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0600U)
          && act.uid == 0 && act.gid == 0);

    /* Reset umask to 0022. */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_VFS_PROTOCOL_VERSION;
    req.type = MICROS_VFS_MESSAGE_UMASK;
    req.source = p1;
    req.reply_token = 604;
    req.mode = 0022;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.mode == 0077);

    /* 2. Root CHMOD (04755) + CHOWN (1000:2000) clears ISUID/ISGID on regular file; STAT & FSTAT agree. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHMOD, 605, "/masked");
    req.mode = 04755;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 606, "/masked");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 04755U));

    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHOWN, 607, "/masked");
    req.command = 1000;
    req.argument = 2000;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 608, "/masked");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0755U)
          && act.uid == 1000 && act.gid == 2000);
    memset(&req, 0, sizeof(req));
    req.version = MICROS_VFS_PROTOCOL_VERSION;
    req.type = MICROS_VFS_MESSAGE_FSTAT;
    req.source = p1;
    req.reply_token = 609;
    req.descriptor = fd;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.uid == 1000 && act.gid == 2000
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0755U));

    /* FCHMOD to 0640 and FCHOWN group to 3000 while root. */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_VFS_PROTOCOL_VERSION;
    req.type = MICROS_VFS_MESSAGE_FCHMOD;
    req.source = p1;
    req.reply_token = 610;
    req.descriptor = fd;
    req.mode = 0640;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 3. Create /secret (0700 root), /secret/pub (0644 root), /sticky (01777 root),
     * /sgid (02775 root:3000) before dropping privileges! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 611, "/secret");
    req.mode = 0700;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 612, "/secret/pub");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 613, "/sticky");
    req.mode = 0777;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHMOD, 614, "/sticky");
    req.mode = 01777;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 615, "/sgid");
    req.mode = 0777;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHOWN, 616, "/sgid");
    req.command = MICROS_CRED_NO_CHANGE;
    req.argument = 3000;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHMOD, 617, "/sgid");
    req.mode = 02775;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Root ACCESS: X_OK on 0644 regular file fails, X_OK on 0700 dir succeeds. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 618, "/secret/pub");
    req.mode = MICROS_VFS_X_OK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 619, "/secret");
    req.mode = MICROS_VFS_X_OK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 4. Drop to ruid=1000, euid=0 (setuid-like): ACCESS uses real IDs (denied on /secret),
     * ACCESS with MICROS_VFS_ACCESS_EACCESS uses effective IDs (allowed!). */
    CHECK(sync_cred_ids(context, p1, 1000, 0, 1000, 0));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 620, "/secret/pub");
    req.mode = MICROS_VFS_R_OK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 621, "/secret/pub");
    req.mode = MICROS_VFS_R_OK | MICROS_VFS_ACCESS_EACCESS;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 5. Full non-root user 1000:1000 with supplementary group 3000: */
    memset(
        context->fixture.application_grants, 0,
        sizeof(context->fixture.application_grants)
    );
    CHECK(sync_cred_ids(context, p1, 1000, 1000, 1000, 1000)
          && sync_cred_groups(context, p1, 1, 3000, 0));

    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 622, "/secret/missing");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* Trailing slash on non-searchable directory requires X_OK (POSIX); bare dir stat succeeds! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 6220, "/secret");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 6221, "/secret/");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 6222, "/secret/");
    req.mode = MICROS_VFS_F_OK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 6223, "/secret/");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* The root-owned synthetic device exists but does not grant new non-root opens. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 6224, "/dev/console");
    req.mode = MICROS_VFS_F_OK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req.mode = MICROS_VFS_R_OK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    memset(&req, 0, sizeof(req));
    req.version = MICROS_VFS_PROTOCOL_VERSION;
    req.type = MICROS_VFS_MESSAGE_FCHMOD;
    req.source = p1;
    req.reply_token = 6225;
    req.descriptor = 0;
    req.mode = 0600;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);
    /* SYNC_CRED for unknown endpoint fails closed with STATE (never OK). */
    {
        struct micros_vfs_control_request bad_sync = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CRED,
            .source = context->state.pm_endpoint,
            .reply_token = 952,
            .lifecycle_token = MICROS_VFS_SYNC_CRED_IDS | (UINT64_C(0x107f) << 32),
        };
        struct micros_vfs_control_result_action ctrl_act;

        CHECK(micros_vfs_handle_control(&context->state, &bad_sync, &context->fixture.io, &ctrl_act)
              == MICROS_VFS_CORE_OK
              && ctrl_act.result == MICROS_VFS_CONTROL_RESULT_STATE);
    }
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHDIR, 623, "/secret");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHOWN, 624, "/masked");
    req.command = 1001;
    req.argument = MICROS_CRED_NO_CHANGE;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHOWN, 625, "/masked");
    req.command = MICROS_CRED_NO_CHANGE;
    req.argument = 4000;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHOWN, 626, "/masked");
    req.command = MICROS_CRED_NO_CHANGE;
    req.argument = 3000;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 627, "/sgid/child");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0666;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 628, "/sgid/child");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.uid == 1000 && act.gid == 3000
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0644U));

    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 629, "/sgid/sub");
    req.mode = 0775;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 630, "/sgid/sub");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.uid == 1000 && act.gid == 3000
          && act.mode == (MICROS_RAMFS_MODE_DIRECTORY | 02755U));

    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 631, "/sticky/u1000");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    /* 6. Switch to uid=1001, gid=2000 (supplementary group 3000):
     * - Can read /masked (gid=3000, 0640) via supplementary group, CANNOT write or truncate!
     * - CANNOT chmod /masked or unlink /sticky/u1000 (sticky bit!). */
    CHECK(sync_cred_ids(context, p1, 1001, 1001, 2000, 2000));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 632, "/masked");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 633, "/masked");
    req.open_flags = MICROS_VFS_OPEN_WRITE;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_TRUNCATE, 634, "/masked");
    req.seek_offset = 0;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHMOD, 635, "/masked");
    req.mode = 0666;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 636, "/sticky/u1000");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

    /* Sticky-bit lookup backend grant capacity failure must fail closed (NO_SPACE, file preserved)! */
    context->fixture.backend_capacity_on_create_call = context->fixture.backend_create_calls + 2;
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 6360, "/sticky/u1000");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NO_SPACE);
    context->fixture.backend_capacity_on_create_call = 0;

    /* Sticky-bit rename checks BOTH source and destination parents (cannot move or overwrite u1000). */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 6361, "/sticky/u1001");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 6362, "/sticky/u1000", "/sticky/moved");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 6363, "/sticky/u1001", "/sticky/u1000");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 6364, "/sticky/u1001");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Switch back to uid=1000: CAN unlink its own file in /sticky! */
    CHECK(sync_cred_ids(context, p1, 1000, 1000, 1000, 1000));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 637, "/sticky/u1000");
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool pty_open_pair(struct vfs_core_test_context *context, uint32_t *master, uint32_t *slave)
{
    struct micros_vfs_result_action action;
    const uint32_t flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_NOCTTY;

    CHECK(vfs_core_test_initialize_full(context));
    struct micros_vfs_request request = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/ptmx", flags, 0
    );
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    *master = action.descriptor;

    request = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/dev/pts/0", flags, 0);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_NOT_FOUND);
    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    request.descriptor = *master;
    request.command = MICROS_VFS_TTY_IOCTL_GRANTPT;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    struct micros_vfs_request locked = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/pts/0", flags, 0
    );
    CHECK(dispatch(context, &locked, &action) && action.result == MICROS_VFS_RESULT_ACCESS);
    request.command = MICROS_VFS_TTY_IOCTL_UNLOCKPT;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/dev/pts/0", flags, 0);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    *slave = action.descriptor;
    return vfs_test_fixture_revoke_application_grant(&context->fixture, request.grant);
}

static bool pty_pair_lifecycle(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    uint32_t master;
    uint32_t slave;
    micros_endpoint_t peer = UINT32_C(0x0001100b);

    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(share_end(context, slave, peer));
    struct micros_vfs_request request = transfer(context, peer, slave, 706, NULL, 8);
    CHECK(dispatch(context, &request, &action) && !action.active);
    micros_grant_t waiting = request.grant;
    request = transfer(context, context->application_endpoint, master, 707, (const uint8_t *)"p\r", 2);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 2 && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 706
          && context->fixture.async_replies[0].transferred_count == 2
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, waiting), "p\n", 2) == 0);
    request = transfer(context, context->application_endpoint, master, 708, NULL, 8);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 3
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, request.grant), "p\r\n", 3) == 0);
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    request = transfer(context, context->application_endpoint, slave, 709, NULL, 8);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 0);
    CHECK(exit_process(context, peer));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_overlong_line_delimiter(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_request request;
    uint32_t master;
    uint32_t slave;
    uint8_t long_line[MICROS_TTY_LDISC_INPUT_CAPACITY + 1];

    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(share_end(context, slave, first_writer));
    request = transfer(context, first_writer, slave, 710, NULL, sizeof(long_line));
    CHECK(dispatch(context, &request, &action) && !action.active);
    micros_grant_t read_grant = request.grant;

    memset(long_line, 'x', sizeof(long_line) - 1);
    long_line[sizeof(long_line) - 1] = '\n';
    request = transfer(context, context->application_endpoint, master, 711, long_line, sizeof(long_line));
    CHECK(dispatch(context, &request, &action) && action.active && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == sizeof(long_line) && context->fixture.async_reply_count == 1);
    const struct micros_vfs_result_action *reply = &context->fixture.async_replies[0];
    const uint8_t *bytes = vfs_test_fixture_application_bytes(&context->fixture, read_grant);

    CHECK(reply->reply_token == 710 && reply->result == MICROS_VFS_RESULT_OK
          && reply->transferred_count == MICROS_TTY_LDISC_INPUT_CAPACITY && bytes != NULL
          && memcmp(bytes, long_line, MICROS_TTY_LDISC_INPUT_CAPACITY - 1) == 0
          && bytes[MICROS_TTY_LDISC_INPUT_CAPACITY - 1] == '\n');
    CHECK(exit_process(context, first_writer));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_retained_read_lifetime(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action control_action;
    uint32_t master;
    uint32_t slave;

    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(share_end(context, slave, first_writer));
    struct micros_vfs_request request = transfer(context, first_writer, slave, 713, NULL, 8);
    CHECK(dispatch(context, &request, &action) && !action.active);
    struct micros_vfs_control_request interrupt = {
        .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS, .reply_token = 714,
        .lifecycle_token = MICROS_VFS_INTERRUPT_CONSOLE_ONLY, .child_endpoint = first_writer,
    };

    CHECK(micros_vfs_handle_control(&context->state, &interrupt, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.async_reply_count == 0);
    interrupt.lifecycle_token = MICROS_VFS_INTERRUPT_ALL;
    CHECK(micros_vfs_handle_control(&context->state, &interrupt, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.async_reply_count == 1 && context->fixture.async_replies[0].reply_token == 713
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);

    request = transfer(context, first_writer, slave, 715, NULL, 8);
    CHECK(dispatch(context, &request, &action) && !action.active);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, request.grant));
    request = transfer(context, context->application_endpoint, master, 716, (const uint8_t *)"r\n", 2);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 2 && context->fixture.async_reply_count == 2
          && context->fixture.async_replies[1].reply_token == 715
          && context->fixture.async_replies[1].result == MICROS_VFS_RESULT_GRANT);
    request = transfer(context, first_writer, slave, 717, NULL, 8);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 2
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, request.grant), "r\n", 2) == 0);

    /* Exit abandons the exact request without replying to the old endpoint. */
    request = transfer(context, first_writer, slave, 718, NULL, 8);
    CHECK(dispatch(context, &request, &action) && !action.active);
    CHECK(exit_process(context, first_writer));
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_CALLER);
    request = transfer(context, context->application_endpoint, master, 719, (const uint8_t *)"s\n", 2);
    CHECK(dispatch(context, &request, &action) && action.transferred_count == 2
          && context->fixture.async_reply_count == 2);
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_ordered_output(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    uint32_t master;
    uint32_t slave;
    uint8_t fill[MICROS_VFS_PTY_OUTPUT_CAPACITY - 1];

    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(share_end(context, slave, first_writer) && share_end(context, slave, second_writer));
    memset(fill, 'x', sizeof(fill));
    struct micros_vfs_request request = transfer(context, context->application_endpoint, slave, 720, fill, sizeof(fill));

    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == sizeof(fill));
    /* ONLCR's two bytes must commit together, even with a writer that could fit behind it. */
    request = transfer(context, first_writer, slave, 721, (const uint8_t *)"\n", 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    request = transfer(context, second_writer, slave, 722, (const uint8_t *)"y", 1);
    CHECK(dispatch(context, &request, &action) && !action.active);
    request = transfer(context, context->application_endpoint, master, 723, NULL, 1);
    CHECK(dispatch(context, &request, &action) && action.transferred_count == 1
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 721
          && context->fixture.async_replies[0].transferred_count == 1);
    request = transfer(context, context->application_endpoint, master, 724, NULL, MICROS_VFS_PTY_OUTPUT_CAPACITY);
    CHECK(dispatch(context, &request, &action) && action.transferred_count == MICROS_VFS_PTY_OUTPUT_CAPACITY
          && context->fixture.async_reply_count == 2
          && context->fixture.async_replies[1].reply_token == 722
          && context->fixture.async_replies[1].transferred_count == 1);
    const uint8_t *output = vfs_test_fixture_application_bytes(&context->fixture, request.grant);

    CHECK(output != NULL && memcmp(output, fill, sizeof(fill) - 1) == 0
          && memcmp(output + sizeof(fill) - 1, "\r\n", 2) == 0);
    request = transfer(context, context->application_endpoint, master, 725, NULL, 2);
    CHECK(dispatch(context, &request, &action) && action.transferred_count == 1
          && vfs_test_fixture_application_bytes(&context->fixture, request.grant)[0] == 'y');
    CHECK(exit_process(context, first_writer) && exit_process(context, second_writer));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_blocking_write_progress(struct vfs_core_test_context *context, bool interrupt)
{
    struct micros_vfs_result_action action;
    uint32_t master;
    uint32_t slave;
    uint8_t fill[MICROS_VFS_PTY_OUTPUT_CAPACITY - 1];

    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(share_end(context, slave, first_writer));
    memset(fill, 'x', sizeof(fill));
    struct micros_vfs_request request = transfer(context, context->application_endpoint, slave, 728, fill, sizeof(fill));

    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == sizeof(fill));
    request = transfer(context, first_writer, slave, 729, (const uint8_t *)"abc", 3);
    CHECK(dispatch(context, &request, &action) && !action.active && context->fixture.async_reply_count == 0);
    if (interrupt) {
        struct micros_vfs_control_result_action control_action;
        struct micros_vfs_control_request cancel = {
            .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS, .reply_token = 730,
            .lifecycle_token = MICROS_VFS_INTERRUPT_ALL, .child_endpoint = first_writer,
        };

        CHECK(micros_vfs_handle_control(&context->state, &cancel, &context->fixture.io, &control_action)
              == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    }
    request = transfer(context, context->application_endpoint, master, 731, NULL, MICROS_VFS_PTY_OUTPUT_CAPACITY);
    CHECK(dispatch(context, &request, &action) && action.transferred_count == MICROS_VFS_PTY_OUTPUT_CAPACITY);
    const uint8_t *bytes = vfs_test_fixture_application_bytes(&context->fixture, request.grant);

    CHECK(bytes != NULL && memcmp(bytes, fill, sizeof(fill)) == 0 && bytes[sizeof(fill)] == 'a');
    CHECK(context->fixture.async_reply_count == 1 && context->fixture.async_replies[0].reply_token == 729
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[0].transferred_count == (interrupt ? 1 : 3));
    request = transfer(context, context->application_endpoint, master, 732, NULL, 4);
    request.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &request, &action));
    if (interrupt) {
        CHECK(action.result == MICROS_VFS_RESULT_AGAIN);
    } else {
        CHECK(action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 2
              && memcmp(vfs_test_fixture_application_bytes(&context->fixture, request.grant), "bc", 2) == 0);
    }
    CHECK(exit_process(context, first_writer));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_close_order(
    struct vfs_core_test_context *context, const uint8_t order[3]
)
{
    const uint32_t flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE;
    struct micros_vfs_result_action action;
    uint32_t fd[3];
    uint32_t other_pairs[MICROS_VFS_PTY_CAPACITY - 1];

    CHECK(pty_open_pair(context, &fd[0], &fd[2]));
    struct micros_vfs_request request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
    request.descriptor = fd[0];
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    fd[1] = action.descriptor;
    struct micros_vfs_request clone = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/dev/ptmx", flags, 0);
    struct micros_vfs_request stat = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/dev/pts/0", 0, 0);

    for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY - 1; ++i) {
        CHECK(dispatch(context, &clone, &action) && action.result == MICROS_VFS_RESULT_OK);
        other_pairs[i] = action.descriptor;
    }
    CHECK(dispatch(context, &clone, &action) && action.result == MICROS_VFS_RESULT_AGAIN);
    unsigned int live_manager_fds = 2;
    for (unsigned int step = 0; step < 3; ++step) {
        CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, fd[order[step]], MICROS_VFS_RESULT_OK));
        live_manager_fds -= order[step] < 2;
        CHECK(dispatch(context, &stat, &action)
              && action.result == (live_manager_fds != 0 ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_NOT_FOUND));
        CHECK(dispatch(context, &clone, &action)
              && action.result == (step == 2 ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_AGAIN));
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    }
    uint32_t recycled = action.descriptor;
    CHECK(dispatch(context, &stat, &action) && action.result == MICROS_VFS_RESULT_NOT_FOUND);
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, recycled, MICROS_VFS_RESULT_OK));
    for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY - 1; ++i) {
        CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, other_pairs[i], MICROS_VFS_RESULT_OK));
    }
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_close_order_model(struct vfs_core_test_context *context)
{
    /* All orders for closing two shared manager descriptors and the subsidiary. */
    static const uint8_t orders[][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};

    for (size_t i = 0; i < sizeof(orders) / sizeof(orders[0]); ++i) {
        if (!pty_close_order(context, orders[i])) {
            fprintf(stderr, "PTY close order: %u %u %u\n", orders[i][0], orders[i][1], orders[i][2]);
            return false;
        }
    }
    return true;
}

static bool pty_permissions(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    uint32_t master;
    uint32_t slave;

    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(sync_cred_ids(context, context->application_endpoint, 1000, 0, 8, 7));
    struct micros_vfs_request request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    request.descriptor = master;
    request.command = MICROS_VFS_TTY_IOCTL_GRANTPT;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/dev/pts/0", 0, 0);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.uid == 1000 && action.gid == 7 && action.mode == (MICROS_VFS_MODE_CHAR | 0620));
    CHECK(share_end(context, slave, first_writer) && sync_cred_ids(context, first_writer, 2000, 2000, 7, 7));
    request = path_request(context, first_writer, MICROS_VFS_MESSAGE_OPEN, 726, "/dev/pts/0");
    request.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_ACCESS);
    request.open_flags = MICROS_VFS_OPEN_WRITE;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, first_writer, MICROS_VFS_MESSAGE_CLOSE, action.descriptor, MICROS_VFS_RESULT_OK));
    CHECK(sync_cred_ids(context, first_writer, 2000, 2000, 8, 8));
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_ACCESS);
    /* An inherited description keeps its access after a credential change. */
    request = transfer(context, first_writer, slave, 727, (const uint8_t *)"x", 1);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 1);

    CHECK(exit_process(context, first_writer));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, context->application_endpoint, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_manager_drain_and_flush(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_termios_wire settings;
    uint32_t master;
    uint32_t slave;

    CHECK(pty_open_pair(context, &master, &slave));
    const micros_endpoint_t endpoint = context->application_endpoint;
    micros_tty_termios_init_default(&settings);
    settings.c_iflag = settings.c_oflag = settings.c_lflag = 0;
    struct micros_vfs_request attributes = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    attributes.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    attributes.descriptor = slave;
    attributes.count = sizeof(settings);
    attributes.grant = vfs_test_fixture_add_application_grant(&context->fixture, endpoint,
        MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&settings, sizeof(settings));
    CHECK(dispatch(context, &attributes, &action) && action.result == MICROS_VFS_RESULT_OK);
    struct micros_vfs_request request = transfer(context, endpoint, master, 733, (const uint8_t *)"s", 1);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request = transfer(context, endpoint, slave, 734, (const uint8_t *)"m", 1);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);

    request = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    request.command = MICROS_VFS_TTY_IOCTL_TCDRAIN;
    request.descriptor = slave;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_TRY_DRAIN);
    request.descriptor = master;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request.command = MICROS_VFS_TTY_IOCTL_TCFLSH;
    request.grant_offset = MICROS_TERMIOS_TCOFLUSH;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    request = transfer(context, endpoint, slave, 737, NULL, 1);
    request.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 1 && vfs_test_fixture_application_bytes(&context->fixture, request.grant)[0] == 's');
    request = transfer(context, endpoint, master, 738, (const uint8_t *)"s", 1);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK);
    attributes.descriptor = master;
    attributes.command = MICROS_VFS_TTY_IOCTL_TCSETSW;
    CHECK(dispatch(context, &attributes, &action) && action.result == MICROS_VFS_RESULT_OK);
    attributes.command = MICROS_VFS_TTY_IOCTL_TCSETSF;
    CHECK(dispatch(context, &attributes, &action) && action.result == MICROS_VFS_RESULT_OK);

    request = transfer(context, endpoint, master, 735, NULL, 1);
    request.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_AGAIN);
    request = transfer(context, endpoint, slave, 736, NULL, 1);
    request.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 1 && vfs_test_fixture_application_bytes(&context->fixture, request.grant)[0] == 's');
    CHECK(fd_call(context, endpoint, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, endpoint, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_session_lifetime(struct vfs_core_test_context *context, bool close_manager)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action control_action;
    uint32_t master;
    uint32_t slave;
    const uint32_t rw = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE;

    CHECK(pty_open_pair(context, &master, &slave));
    const micros_endpoint_t owner = context->application_endpoint;
    struct micros_vfs_control_request control = {
        .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
        .child_endpoint = owner, .reply_token = 739, .command = MICROS_VFS_CONTROL_SYNC_JOB_STATE,
        .lifecycle_token = 1, .descriptor_token = 1, .semantic_pid = 42, .image_token = 42,
    };
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    struct micros_vfs_request alias = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/dev/tty", rw, 0);
    CHECK(dispatch(context, &alias, &action) && action.result == MICROS_VFS_RESULT_NO_DEVICE);

    control.command = MICROS_VFS_CONTROL_PTY_JOB;
    control.lifecycle_token = MICROS_VFS_PTY_ATTACH;
    control.descriptor_token = 0;
    control.request_size = master;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_STATE);
    struct micros_vfs_request writer = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/pts/0", MICROS_VFS_OPEN_WRITE, 0
    );
    CHECK(dispatch(context, &writer, &action) && action.result == MICROS_VFS_RESULT_OK);
    control.request_size = action.descriptor;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_ACCESS);
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, control.request_size, MICROS_VFS_RESULT_OK));
    control.request_size = slave;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_ACCESS);

    CHECK(sync_cred_ids(context, owner, 123, 123, 123, 123));
    CHECK(dispatch(context, &alias, &action) && action.result == MICROS_VFS_RESULT_OK);
    uint32_t alias_fd = action.descriptor;
    struct micros_vfs_request direct = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/dev/pts/0", rw, 0);
    CHECK(dispatch(context, &direct, &action) && action.result == MICROS_VFS_RESULT_ACCESS);
    control.lifecycle_token = MICROS_VFS_PTY_SET_FOREGROUND;
    control.request_size = alias_fd;
    control.image_token = 43;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    control.command = MICROS_VFS_CONTROL_CHECK_TTY;
    control.lifecycle_token = control.semantic_pid = control.image_token = 0;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK
          && control_action.descriptor_token == 42 && control_action.image_token == 43);

    recorded_pm_notifications = 0;
    context->fixture.io.notify_pm = fake_notify_pm;
    if (close_manager) {
        CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
        CHECK(dispatch(context, &alias, &action) && action.result == MICROS_VFS_RESULT_NO_DEVICE);
        CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, alias_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    } else {
        CHECK(share_end(context, master, first_writer));
        struct micros_vfs_control_request exit = vfs_core_test_exit_request(context, owner);

        exit.semantic_pid = 42;
        CHECK(micros_vfs_handle_control(&context->state, &exit, &context->fixture.io, &control_action)
              == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
        CHECK(exit_process(context, first_writer));
    }
    CHECK(recorded_pm_notifications == MICROS_VFS_PM_EVENT_PTY
          && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    struct micros_vfs_request clone = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/dev/ptmx", rw, 0);
    if (!close_manager) {
        enum micros_vfs_trusted_result trusted;

        CHECK(micros_vfs_attach_console(&context->state, owner, 0, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
    }
    uint32_t others[MICROS_VFS_PTY_CAPACITY - 1];
    for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY - 1; ++i) {
        CHECK(dispatch(context, &clone, &action) && action.result == MICROS_VFS_RESULT_OK);
        others[i] = action.descriptor;
    }
    CHECK(dispatch(context, &clone, &action) && action.result == MICROS_VFS_RESULT_AGAIN);
    control.command = MICROS_VFS_CONTROL_PTY_JOB;
    control.lifecycle_token = MICROS_VFS_PTY_POP_EVENT;
    control.child_endpoint = 0;
    control.request_size = 0;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.result == MICROS_VFS_CONTROL_RESULT_OK
          && control_action.descriptor_token == 42 && control_action.image_token == (close_manager ? 0 : 43));
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &control_action)
          == MICROS_VFS_CORE_OK && control_action.descriptor_token == 0 && control_action.image_token == 0);
    CHECK(dispatch(context, &clone, &action) && action.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, action.descriptor, MICROS_VFS_RESULT_OK));
    for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY - 1; ++i) {
        CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, others[i], MICROS_VFS_RESULT_OK));
    }
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_signal_target_and_flush(struct vfs_core_test_context *context, bool noflush)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action response;
    uint32_t master;
    uint32_t slave;

    CHECK(pty_open_pair(context, &master, &slave));
    const micros_endpoint_t owner = context->application_endpoint;
    struct micros_vfs_control_request control = {
        .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
        .child_endpoint = owner, .reply_token = 741, .command = MICROS_VFS_CONTROL_SYNC_JOB_STATE,
        .lifecycle_token = 1, .descriptor_token = 1, .semantic_pid = 42, .image_token = 42,
    };
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);
    control.command = MICROS_VFS_CONTROL_PTY_JOB;
    control.lifecycle_token = MICROS_VFS_PTY_ATTACH;
    control.descriptor_token = 0;
    control.request_size = slave;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);
    if (noflush) {
        struct micros_termios_wire settings;

        micros_tty_termios_init_default(&settings);
        settings.c_lflag |= MICROS_TERMIOS_NOFLSH;
        struct micros_vfs_request attributes = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);

        attributes.command = MICROS_VFS_TTY_IOCTL_TCSETS;
        attributes.descriptor = slave;
        attributes.count = sizeof(settings);
        attributes.grant = vfs_test_fixture_add_application_grant(&context->fixture, owner,
            MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&settings, sizeof(settings));
        CHECK(dispatch(context, &attributes, &action) && action.result == MICROS_VFS_RESULT_OK);
    }
    recorded_pm_notifications = 0;
    context->fixture.io.notify_pm = fake_notify_pm;
    uint8_t full_input[MICROS_TTY_LDISC_INPUT_CAPACITY];

    memset(full_input, 's', sizeof(full_input) - 1);
    full_input[sizeof(full_input) - 1] = '\n';
    struct micros_vfs_request request = transfer(context, owner, master, 742, full_input, sizeof(full_input));

    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == sizeof(full_input));
    if (noflush) {
        request = transfer(context, owner, master, 743, (const uint8_t *)"\003", 1);
        CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
              && action.transferred_count == 1);
    } else {
        /* Reclassify the byte at the head of a blocked write as VINTR. */
        CHECK(share_end(context, master, first_writer));
        request = transfer(context, first_writer, master, 743, (const uint8_t *)"!", 1);
        CHECK(dispatch(context, &request, &action) && !action.active);
        struct micros_termios_wire settings;

        micros_tty_termios_init_default(&settings);
        settings.c_cc[MICROS_TERMIOS_VINTR] = '!';
        struct micros_vfs_request attributes = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);

        attributes.command = MICROS_VFS_TTY_IOCTL_TCSETS;
        attributes.descriptor = slave;
        attributes.count = sizeof(settings);
        attributes.grant = vfs_test_fixture_add_application_grant(&context->fixture, owner,
            MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&settings, sizeof(settings));
        CHECK(dispatch(context, &attributes, &action) && action.result == MICROS_VFS_RESULT_OK
              && context->fixture.async_reply_count == 1 && context->fixture.async_replies[0].reply_token == 743
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
              && context->fixture.async_replies[0].transferred_count == 1);
        CHECK(exit_process(context, first_writer));
    }
    CHECK(recorded_pm_notifications == MICROS_VFS_PM_EVENT_PTY);
    request = transfer(context, owner, slave, 744, NULL, sizeof(full_input));
    request.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &request, &action) && action.result == (noflush ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_AGAIN));
    if (noflush) {
        CHECK(action.transferred_count == sizeof(full_input)
              && memcmp(vfs_test_fixture_application_bytes(&context->fixture, request.grant), full_input, sizeof(full_input)) == 0);
    }
    control.lifecycle_token = MICROS_VFS_PTY_SET_FOREGROUND;
    control.image_token = 43;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK
          && response.descriptor_token == 42 && response.image_token == 42
          && response.signal_events == MICROS_TTY_EVENT_SIGINT);
    request = transfer(context, owner, master, 745, NULL, MICROS_VFS_PTY_OUTPUT_CAPACITY);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == (noflush ? sizeof(full_input) + 5 : 3));
    const uint8_t *output = vfs_test_fixture_application_bytes(&context->fixture, request.grant);
    CHECK(output != NULL && (noflush ? memcmp(output + action.transferred_count - 4, "^C\r\n", 4) == 0
                                    : memcmp(output, "!\r\n", 3) == 0));
    request = transfer(context, owner, master, 746, (const uint8_t *)"\034\032", 2);
    CHECK(dispatch(context, &request, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 2);
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    control.lifecycle_token = MICROS_VFS_PTY_POP_EVENT;
    control.child_endpoint = 0;
    control.semantic_pid = control.image_token = 0;
    control.request_size = 0;
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.descriptor_token == 42 && response.image_token == 43
          && response.signal_events == (MICROS_TTY_EVENT_SIGQUIT | MICROS_TTY_EVENT_SIGTSTP));
    CHECK(micros_vfs_handle_control(&context->state, &control, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.descriptor_token == 42 && response.image_token == 0 && response.signal_events == 0);
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_and_console_job_control_flow_winch_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_control_result_action response;
    struct micros_vfs_request req;
    uint32_t master;
    uint32_t slave;

    CHECK(pty_open_pair(context, &master, &slave));
    const micros_endpoint_t owner = context->application_endpoint;

    /* Put owner in sid=50, pgid=50 and attach PTY as its controlling terminal. */
    struct micros_vfs_control_request ctrl = {
        .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
        .child_endpoint = owner, .reply_token = 810, .command = MICROS_VFS_CONTROL_SYNC_JOB_STATE,
        .lifecycle_token = 1, .descriptor_token = 1, .semantic_pid = 50, .image_token = 50,
    };
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);
    ctrl.command = MICROS_VFS_CONTROL_PTY_JOB;
    ctrl.lifecycle_token = MICROS_VFS_PTY_ATTACH;
    ctrl.descriptor_token = 0;
    ctrl.request_size = slave;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);

    /* 1. PTY TIOCSWINSZ emits SIGWINCH on change and stays silent when unchanged. */
    recorded_pm_notifications = 0;
    context->fixture.io.notify_pm = fake_notify_pm;
    struct micros_winsize_wire ws = {.ws_row = 30, .ws_col = 100, .ws_xpixel = 0, .ws_ypixel = 0};
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TIOCSWINSZ;
    req.descriptor = master;
    req.count = sizeof(ws);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&ws, sizeof(ws));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && recorded_pm_notifications == MICROS_VFS_PM_EVENT_PTY);
    struct micros_vfs_control_request pop_pty = {
        .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
        .reply_token = 811, .command = MICROS_VFS_CONTROL_PTY_JOB,
        .lifecycle_token = MICROS_VFS_PTY_POP_EVENT,
    };
    CHECK(micros_vfs_handle_control(&context->state, &pop_pty, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.descriptor_token == 50 && response.image_token == 50
          && response.signal_events == MICROS_TTY_EVENT_SIGWINCH);
    recorded_pm_notifications = 0;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && recorded_pm_notifications == 0);

    /* 2. PTY TCFLOW (TCOOFF/TCOON) and IXON (VSTOP/VSTART) gate master reads, and TCSBRK validates. */
    struct micros_termios_wire attrs;
    micros_tty_termios_init_default(&attrs);
    attrs.c_iflag |= MICROS_TERMIOS_IXON;
    attrs.c_lflag |= MICROS_TERMIOS_TOSTOP;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);

    req = transfer(context, owner, slave, 812, (const uint8_t *)"ok", 2);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 2);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCFLOW;
    req.descriptor = slave;
    req.grant_offset = MICROS_TERMIOS_TCOOFF;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    /* Nonblocking master read gets AGAIN while output is stopped. */
    req = transfer(context, owner, master, 813, NULL, 4);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_AGAIN);
    /* Master writing VSTART resumes output so master read succeeds. */
    req = transfer(context, owner, master, 814, (const uint8_t *)"\021", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 1);
    req = transfer(context, owner, master, 815, NULL, 4);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 2
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "ok", 2) == 0);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSBRK;
    req.descriptor = slave;
    req.grant_offset = 0;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    req.grant_offset = 2;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_MALFORMED);

    /* 3. Background PTY slave READ (SIGTTIN), TOSTOP WRITE (SIGTTOU), and mutating IOCTL (SIGTTOU). */
    ctrl.command = MICROS_VFS_CONTROL_PTY_JOB;
    ctrl.lifecycle_token = MICROS_VFS_PTY_SET_FOREGROUND;
    ctrl.child_endpoint = owner;
    ctrl.request_size = slave;
    ctrl.semantic_pid = 50;
    ctrl.image_token = 51; /* owner pgid=50 is now background! */
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);

    /* Read-only TCGETS still succeeds immediately in background. */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCGETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_WRITE, NULL, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);

    /* Background PTY slave READ parks as BG_TTIN (PTY flag set, TTOU clear); REPLY_ALLOW rejected. */
    recorded_pm_notifications = 0;
    req = transfer(context, owner, slave, 816, NULL, 4);
    CHECK(dispatch(context, &req, &action) && !action.active
          && recorded_pm_notifications == MICROS_VFS_PM_EVENT_BG_TTIN);
    struct micros_vfs_control_request bg = {
        .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
        .reply_token = 817, .command = MICROS_VFS_CONTROL_POP_BG_TTIN,
        .lifecycle_token = MICROS_VFS_BG_TTIN_PEEK,
    };
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.descriptor_token == owner
          && response.image_token == MICROS_VFS_BG_JOB_PTY);
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_ALLOW;
    bg.child_endpoint = owner;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_STATE);
    context->fixture.async_reply_count = 0;
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_EINTR;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 816
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);

    /* Background PTY slave WRITE with TOSTOP parks as BG_TTOU; REPLY_ALLOW executes and delivers bytes! */
    recorded_pm_notifications = 0;
    req = transfer(context, owner, slave, 818, (const uint8_t *)"bg", 2);
    CHECK(dispatch(context, &req, &action) && !action.active
          && recorded_pm_notifications == MICROS_VFS_PM_EVENT_BG_TTIN);
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_PEEK;
    bg.child_endpoint = 0;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.descriptor_token == owner
          && response.image_token == (MICROS_VFS_BG_JOB_PTY | MICROS_VFS_BG_JOB_TTOU));
    context->fixture.async_reply_count = 0;
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_ALLOW;
    bg.child_endpoint = owner;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 818
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[0].transferred_count == 2);
    req = transfer(context, owner, master, 819, NULL, 4);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 2
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "bg", 2) == 0);

    /* Background PTY slave mutating TCFLOW parks as BG_TTOU; if foreground returns before PEEK,
     * NOT_BG flag is set and REPLY_ALLOW executes it. */
    recorded_pm_notifications = 0;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.reply_token = 820;
    req.command = MICROS_VFS_TTY_IOCTL_TCFLOW;
    req.descriptor = slave;
    req.grant_offset = MICROS_TERMIOS_TCOOFF;
    CHECK(dispatch(context, &req, &action) && !action.active
          && recorded_pm_notifications == MICROS_VFS_PM_EVENT_BG_TTIN);
    ctrl.image_token = 50; /* owner is foreground again! */
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_PEEK;
    bg.child_endpoint = 0;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.descriptor_token == owner
          && response.image_token == (MICROS_VFS_BG_JOB_PTY | MICROS_VFS_BG_JOB_TTOU | MICROS_VFS_BG_JOB_NOT_BG));
    context->fixture.async_reply_count = 0;
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_ALLOW;
    bg.child_endpoint = owner;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 820
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);

    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    /* Drain PTY hangup event so state is spotless. */
    CHECK(micros_vfs_handle_control(&context->state, &pop_pty, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK);

    /* 4. Console TIOCSWINSZ emits MICROS_VFS_PM_EVENT_SIGWINCH only when changed, and console
     * TOSTOP + background WRITE/TCFLOW/TCSBRK park as console BG_TTOU and execute on REPLY_ALLOW. */
    ctrl.command = MICROS_VFS_CONTROL_SYNC_JOB_STATE;
    ctrl.lifecycle_token = 1; /* ctty_sid */
    ctrl.descriptor_token = 1; /* ctty_fg_pgid */
    ctrl.child_endpoint = owner;
    ctrl.semantic_pid = 1; /* foreground first */
    ctrl.image_token = 1;
    ctrl.request_size = 1; /* has_ctty */
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);

    recorded_pm_notifications = 0;
    ws = (struct micros_winsize_wire){.ws_row = 50, .ws_col = 132};
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TIOCSWINSZ;
    req.descriptor = 1;
    req.count = sizeof(ws);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&ws, sizeof(ws));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && recorded_pm_notifications == MICROS_VFS_PM_EVENT_SIGWINCH);
    recorded_pm_notifications = 0;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && recorded_pm_notifications == 0);

    /* Enable TOSTOP on console, move owner to background pgid=9, verify console WRITE & TCSBRK park. */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = 1;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && context->state.console_tostop);
    ctrl.semantic_pid = 9;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);

    recorded_pm_notifications = 0;
    req = transfer(context, owner, 1, 821, (const uint8_t *)"hi", 2);
    CHECK(dispatch(context, &req, &action) && !action.active
          && recorded_pm_notifications == MICROS_VFS_PM_EVENT_BG_TTIN);
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_PEEK;
    bg.child_endpoint = 0;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.descriptor_token == owner
          && response.image_token == MICROS_VFS_BG_JOB_TTOU);
    context->fixture.async_reply_count = 0;
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_ALLOW;
    bg.child_endpoint = owner;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->state.pending.state == MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION);
    CHECK(micros_vfs_handle_tty_notification(&context->state, MICROS_TTY_EVENT_COMPLETION, &context->fixture.io, &action)
          == MICROS_VFS_CORE_OK && action.active && action.reply_token == 821
          && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 2);

    recorded_pm_notifications = 0;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.reply_token = 822;
    req.command = MICROS_VFS_TTY_IOCTL_TCSBRK;
    req.descriptor = 1;
    CHECK(dispatch(context, &req, &action) && !action.active
          && recorded_pm_notifications == MICROS_VFS_PM_EVENT_BG_TTIN);
    context->fixture.async_reply_count = 0;
    context->fixture.tty_drain_calls = 0;
    context->fixture.tty_output_busy = false;
    bg.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_ALLOW;
    bg.child_endpoint = owner;
    CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
          == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK
          && context->fixture.tty_drain_calls == 1
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 822
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);

    /* 5. Review regressions:
     * (a) GRANTPT/UNLOCKPT/PTSNAME on a non-terminal (pipe) return MALFORMED (EINVAL), not NOT_TTY.
     * (b) Background TCSETS with a write-only grant fails immediately with GRANT without parking.
     * (c) Background mutating TTY_IOCTL while same endpoint holds state->pending returns BUSY cleanly.
     * (d) micros_vfs_state_validate rejects a bg_job pointing at an invalid or mismatched descriptor. */
    {
        uint32_t pr;
        uint32_t pw;
        uint32_t bad_grant;

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
        CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
        pr = action.descriptor;
        pw = action.mode;
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
        req.descriptor = pr;
        req.command = MICROS_VFS_TTY_IOCTL_GRANTPT;
        CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_MALFORMED);
        req.command = MICROS_VFS_TTY_IOCTL_UNLOCKPT;
        CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_MALFORMED);
        req.command = MICROS_VFS_TTY_IOCTL_PTSNAME;
        req.count = 16;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, owner, MICROS_GRANT_PERMISSION_WRITE, NULL, 16);
        CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_MALFORMED);
        CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, pr, MICROS_VFS_RESULT_OK)
              && fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, pw, MICROS_VFS_RESULT_OK));

        /* (b) Background TCSETS with write-only grant -> immediate GRANT, no PM notification. */
        recorded_pm_notifications = 0;
        bad_grant = vfs_test_fixture_add_application_grant(
            &context->fixture, owner, MICROS_GRANT_PERMISSION_WRITE, NULL, sizeof(attrs));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
        req.descriptor = 1;
        req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
        req.count = sizeof(attrs);
        req.grant = bad_grant;
        CHECK(dispatch(context, &req, &action) && action.active
              && action.result == MICROS_VFS_RESULT_GRANT && recorded_pm_notifications == 0);

        /* (c) Endpoint holds pending console read (started while foreground), then becomes background
         * and issues mutating TCFLOW -> returns BUSY instead of invariant failure! */
        ctrl.semantic_pid = 1;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
              == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);
        req = transfer(context, owner, 0, 823, NULL, 4);
        CHECK(dispatch(context, &req, &action) && !action.active
              && context->state.pending.state == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION);
        ctrl.semantic_pid = 9;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &response)
              == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
        req.descriptor = 1;
        req.command = MICROS_VFS_TTY_IOCTL_TCFLOW;
        req.grant_offset = MICROS_TERMIOS_TCOOFF;
        CHECK(dispatch(context, &req, &action) && action.active && action.result == MICROS_VFS_RESULT_BUSY);
        /* Clean up pending console read via INTERRUPT_PROCESS. */
        struct micros_vfs_control_request intr = {
            .source = context->fixture.pm_endpoint, .version = MICROS_VFS_PROTOCOL_VERSION,
            .reply_token = 824, .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS,
            .lifecycle_token = MICROS_VFS_INTERRUPT_CONSOLE_ONLY, .child_endpoint = owner,
        };
        context->fixture.async_reply_count = 0;
        CHECK(micros_vfs_handle_control(&context->state, &intr, &context->fixture.io, &response)
              == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK
              && context->state.pending.state == MICROS_VFS_PENDING_NONE);

        /* (d) Park console WRITE, mutate descriptor to closed slot -> validate_state must reject. */
        req = transfer(context, owner, 1, 825, (const uint8_t *)"ok", 2);
        CHECK(dispatch(context, &req, &action) && !action.active);
        size_t owner_slot = 0;
        while (owner_slot < MICROS_VFS_PROCESS_CAPACITY
               && context->state.processes[owner_slot].endpoint != owner) {
            ++owner_slot;
        }
        CHECK(owner_slot < MICROS_VFS_PROCESS_CAPACITY);
        uint16_t saved_desc = context->state.waiters[owner_slot].bg_job.descriptor;
        context->state.waiters[owner_slot].bg_job.descriptor = 15;
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_ERROR_INVARIANT);
        context->state.waiters[owner_slot].bg_job.descriptor = 0; /* read-only console fd for WRITE job */
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_ERROR_INVARIANT);
        context->state.waiters[owner_slot].bg_job.descriptor = saved_desc;
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
        bg.lifecycle_token = MICROS_VFS_BG_TTIN_REPLY_IO;
        bg.child_endpoint = owner;
        CHECK(micros_vfs_handle_control(&context->state, &bg, &context->fixture.io, &response)
              == MICROS_VFS_CORE_OK && response.result == MICROS_VFS_CONTROL_RESULT_OK);
    }

    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool pty_timed_reads_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_result_action action;
    struct micros_vfs_request req;
    struct micros_termios_wire attrs;
    uint32_t master;
    uint32_t slave;
    const micros_endpoint_t owner = context->application_endpoint;

    CHECK(pty_open_pair(context, &master, &slave));

    /* 1. VMIN=0, VTIME=1: empty read returns TIMED_WAIT; poll before deadline -> AGAIN;
     * arrival before deadline returns byte + timestamp; late byte >= deadline is left buffered! */
    micros_tty_termios_init_default(&attrs);
    attrs.c_lflag &= ~(MICROS_TERMIOS_ICANON | MICROS_TERMIOS_ECHO | MICROS_TERMIOS_ISIG);
    attrs.c_cc[MICROS_TERMIOS_VMIN] = 0;
    attrs.c_cc[MICROS_TERMIOS_VTIME] = 1;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);

    context->fixture.tty_ticks = 500;
    req = transfer(context, owner, slave, 901, NULL, 4);
    CHECK(dispatch(context, &req, &action) && action.active
          && action.result == MICROS_VFS_RESULT_TIMED_WAIT
          && action.mode == 1
          && action.position == 500 + MICROS_TTY_TICKS_PER_DECISECOND);
    uint64_t deadline = action.position;

    /* Poll before deadline with empty buffer -> AGAIN. */
    context->fixture.tty_ticks = deadline - 10;
    req = transfer(context, owner, slave, 902, NULL, 4);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK | MICROS_VFS_READ_FLAG_DEADLINE;
    req.read_deadline = deadline;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_AGAIN);

    /* Byte arrives past deadline: timed poll returns 0 and leaves the late byte buffered! */
    context->fixture.tty_ticks = deadline + 5;
    req = transfer(context, owner, master, 903, (const uint8_t *)"L", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 1);
    req = transfer(context, owner, slave, 904, NULL, 4);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK | MICROS_VFS_READ_FLAG_DEADLINE;
    req.read_deadline = deadline;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 0);
    /* Ordinary VMIN=0, VTIME=1 read immediately collects the buffered 'L'. */
    req = transfer(context, owner, slave, 905, NULL, 4);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 1 && action.mode == 0
          && vfs_test_fixture_application_bytes(&context->fixture, req.grant)[0] == 'L');

    /* 2. VMIN=3, VTIME=1: blocking read waits for byte 1, then returns interbyte timing;
     * byte 2 arrives before deadline, byte 3 arrives after deadline and stays buffered. */
    attrs.c_cc[MICROS_TERMIOS_VMIN] = 3;
    attrs.c_cc[MICROS_TERMIOS_VTIME] = 1;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);

    CHECK(share_end(context, slave, first_writer));
    context->fixture.tty_ticks = 2000;
    req = transfer(context, first_writer, slave, 906, NULL, 8);
    CHECK(dispatch(context, &req, &action) && !action.active);
    context->fixture.async_reply_count = 0;
    context->fixture.tty_ticks = 2500;
    req = transfer(context, owner, master, 907, (const uint8_t *)"a", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 906
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[0].transferred_count == 1
          && context->fixture.async_replies[0].mode == (uint32_t)micros_termios_read_timing(3, 1)
          && context->fixture.async_replies[0].position == 2500 + MICROS_TTY_TICKS_PER_DECISECOND);
    deadline = context->fixture.async_replies[0].position;

    /* Second byte arrives before deadline -> timed poll returns 'b' with its arrival timestamp. */
    context->fixture.tty_ticks = deadline - 1;
    req = transfer(context, owner, master, 908, (const uint8_t *)"b", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    context->fixture.tty_ticks = deadline + 50;
    req = transfer(context, first_writer, slave, 909, NULL, 7);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK | MICROS_VFS_READ_FLAG_DEADLINE;
    req.read_deadline = deadline;
    req.read_interval = 1;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 1 && action.position == deadline - 1
          && vfs_test_fixture_application_bytes(&context->fixture, req.grant)[0] == 'b');

    /* Third byte arrives past next interbyte deadline -> poll returns 0, leaving 'c' buffered. */
    deadline = action.position + MICROS_TTY_TICKS_PER_DECISECOND;
    context->fixture.tty_ticks = deadline + 1;
    req = transfer(context, owner, master, 910, (const uint8_t *)"c", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    req = transfer(context, first_writer, slave, 911, NULL, 6);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK | MICROS_VFS_READ_FLAG_DEADLINE;
    req.read_deadline = deadline;
    req.read_interval = 1;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 0);

    /* 3. Gaps between already-buffered bytes (even across > UINT32_MAX tick_base slide!)
     * do not shorten a new VMIN=3, VTIME=1 read. */
    context->fixture.tty_ticks += UINT64_C(0x100000010);
    req = transfer(context, owner, master, 912, (const uint8_t *)"d", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    context->fixture.tty_ticks += 2 * MICROS_TTY_TICKS_PER_DECISECOND;
    req = transfer(context, owner, master, 913, (const uint8_t *)"e", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    req = transfer(context, first_writer, slave, 914, NULL, 8);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && action.transferred_count == 3 && action.mode == 0
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "cde", 3) == 0);

    /* 4. TCSETS switching a parked canonical reader to VMIN=0, VTIME=2 wakes it with TIMED_WAIT. */
    micros_tty_termios_init_default(&attrs);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    req = transfer(context, first_writer, slave, 915, NULL, 8);
    CHECK(dispatch(context, &req, &action) && !action.active);
    attrs.c_lflag &= ~MICROS_TERMIOS_ICANON;
    attrs.c_cc[MICROS_TERMIOS_VMIN] = 0;
    attrs.c_cc[MICROS_TERMIOS_VTIME] = 2;
    context->fixture.async_reply_count = 0;
    context->fixture.tty_ticks = 9000;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 915
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_TIMED_WAIT
          && context->fixture.async_replies[0].mode == 2
          && context->fixture.async_replies[0].position == 9000 + 2 * MICROS_TTY_TICKS_PER_DECISECOND);

    /* 4b. Review regression: VTIME>0 writes -> TCSETS(VMIN=5, VTIME=0) clears stale ticks ->
     * parked reader woken by TCSETS(VMIN=5, VTIME=1) receives all buffered bytes + fresh deadline! */
    attrs.c_lflag &= ~MICROS_TERMIOS_ICANON;
    attrs.c_cc[MICROS_TERMIOS_VMIN] = 3;
    attrs.c_cc[MICROS_TERMIOS_VTIME] = 1;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    context->fixture.tty_ticks = 1000;
    req = transfer(context, owner, master, 917, (const uint8_t *)"x", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    context->fixture.tty_ticks = 3000000;
    req = transfer(context, owner, master, 918, (const uint8_t *)"y", 1);
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    attrs.c_cc[MICROS_TERMIOS_VMIN] = 5;
    attrs.c_cc[MICROS_TERMIOS_VTIME] = 0;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK);
    context->fixture.tty_ticks = 5000000;
    req = transfer(context, first_writer, slave, 919, NULL, 8);
    CHECK(dispatch(context, &req, &action) && !action.active);
    micros_grant_t wake_grant = req.grant;
    attrs.c_cc[MICROS_TERMIOS_VTIME] = 1;
    context->fixture.async_reply_count = 0;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
    req.command = MICROS_VFS_TTY_IOCTL_TCSETS;
    req.descriptor = slave;
    req.count = sizeof(attrs);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, owner, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&attrs, sizeof(attrs));
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 919
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[0].transferred_count == 2
          && context->fixture.async_replies[0].mode == (uint32_t)micros_termios_read_timing(5, 1)
          && context->fixture.async_replies[0].position == 5000000 + MICROS_TTY_TICKS_PER_DECISECOND
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, wake_grant), "xy", 2) == 0);

    /* 5. Master close turns a timed poll into EOF (OK, 0) instead of AGAIN. */
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    req = transfer(context, first_writer, slave, 916, NULL, 4);
    req.flags = MICROS_VFS_READ_FLAG_NONBLOCK | MICROS_VFS_READ_FLAG_DEADLINE;
    req.read_deadline = 9000 + 2 * MICROS_TTY_TICKS_PER_DECISECOND;
    CHECK(dispatch(context, &req, &action) && action.result == MICROS_VFS_RESULT_OK && action.transferred_count == 0);

    CHECK(exit_process(context, first_writer));
    CHECK(fd_call(context, owner, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static struct micros_vfs_request readlink_request(
    struct vfs_core_test_context *context,
    micros_endpoint_t ep,
    uint64_t token,
    const char *path,
    uint32_t out_cap
)
{
    size_t len = strlen(path) + 1;
    size_t grant_size = len > out_cap ? len : out_cap;
    uint8_t buf[MICROS_VFS_PATH_MAX + 32];
    struct micros_vfs_request req = {0};

    memset(buf, 0, sizeof(buf));
    memcpy(buf, path, len);
    req.version = MICROS_VFS_PROTOCOL_VERSION;
    req.type = MICROS_VFS_MESSAGE_READLINK;
    req.source = ep;
    req.reply_token = token;
    req.path_length = (uint32_t)len;
    req.count = out_cap;
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, ep,
        MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
        buf, grant_size
    );
    return req;
}

static bool dispatch_and_revoke(
    struct vfs_core_test_context *context, const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    bool ok = dispatch(context, request, action);

    if (request->grant != MICROS_GRANT_NONE && request->grant != 0) {
        ok = vfs_test_fixture_revoke_application_grant(&context->fixture, request->grant) && ok;
    }
    return ok;
}

static bool symlinks_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    const micros_endpoint_t p1 = context->application_endpoint;
    uint32_t fd;

    CHECK(vfs_core_test_initialize_full(context));

    /* 1. Create file, symlink to it, readlink (full & truncated), lstat vs stat, open follow vs NOFOLLOW. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 950, "/real");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = transfer(context, p1, fd, 951, (const uint8_t *)"hello", 5);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 952, "/real", "/sym");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    /* Duplicate symlink returns EXISTS. */
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 953, "/other", "/sym");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_EXISTS);

    /* READLINK full, truncated, non-symlink, and /dev/console. */
    req = readlink_request(context, p1, 954, "/sym", 32);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 5
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "/real", 5) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    req = readlink_request(context, p1, 955, "/sym", 3);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 3
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "/re", 3) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    req = readlink_request(context, p1, 956, "/real", 32);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
    req = readlink_request(context, p1, 957, "/dev/console", 32);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);

    /* lstat vs stat (including trailing-slash resolution on symlinks). */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 958, "/sym");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_VFS_MODE_SYMLINK | 0777) && act.transferred_count == 5);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 9580, "/sym/");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 959, "/sym");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0644) && act.transferred_count == 5);

    /* open follows symlink; O_NOFOLLOW returns LOOP; O_CREAT|O_EXCL returns EXISTS. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 960, "/sym");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = transfer(context, p1, fd, 961, NULL, 5);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "hello", 5) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 962, "/sym");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_LOOP);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 963, "/sym");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_EXISTS);

    /* 2. Dangling symlink: stat -> NOT_FOUND, lstat -> OK, O_CREAT|O_EXCL -> EXISTS, O_CREAT creates target! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 964, "/sub");
    req.mode = 0755;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 965, "created.txt", "/sub/dangle");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 966, "/sub/dangle");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 967, "/sub/dangle");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_VFS_MODE_SYMLINK | 0777));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 968, "/sub/dangle");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE;
    req.mode = 0600;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_EXISTS);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 969, "/sub/dangle");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0600;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 970, "/sub/created.txt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0600));

    /* 3. Directory symlink: mkdir through symlink, chdir through symlink, rename/unlink symlink itself. */
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 971, "/sub", "/dlink");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 972, "/dlink/nested");
    req.mode = 0755;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 973, "/sub/nested");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_DIRECTORY | 0755));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHDIR, 974, "/dlink");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 975, "created.txt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHDIR, 976, "/");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_RMDIR, 977, "/dlink");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    /* lstat("/dlink/") follows dir-symlink; rename("/dlink/", ...) rejects non-directory source! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 9770, "/dlink/");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_DIRECTORY | 0755));
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 9771, "/dlink/", "/dlink_bad");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 978, "/dlink", "/dlink2");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 979, "/dlink2");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 980, "/sub");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 4. chmod/truncate/access follow symlink; symlink target="/dev/console" and 256-byte target work! */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_CHMOD, 981, "/sym");
    req.mode = 0600;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_TRUNCATE, 982, "/sym");
    req.seek_offset = 2;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 983, "/real");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0600) && act.transferred_count == 2);
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 984, "/dev/console", "/conlink");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = readlink_request(context, p1, 985, "/conlink", 32);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 12
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "/dev/console", 12) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 9850, "/conlink");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    {
        char max_target[MICROS_VFS_SYMLINK_MAX + 1];

        memset(max_target, 'a', MICROS_VFS_SYMLINK_MAX);
        max_target[MICROS_VFS_SYMLINK_MAX] = '\0';
        req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 986, max_target, "/maxlink");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = readlink_request(context, p1, 987, "/maxlink", MICROS_VFS_SYMLINK_MAX);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == MICROS_VFS_SYMLINK_MAX
              && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant),
                        max_target, MICROS_VFS_SYMLINK_MAX) == 0
              && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 988, "/maxlink");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    /* 5. Symlink loop detection (self-loop, 8-hop ok, 9-hop -> LOOP). */
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 989, "/loop", "/loop");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 990, "/loop");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_LOOP);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 991, "/loop");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 992, "/loop");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    {
        char prev[16] = "/real";
        char cur[16];

        for (unsigned int hop = 1; hop <= MICROS_VFS_SYMLOOP_MAX + 1; ++hop) {
            snprintf(cur, sizeof(cur), "/h%u", hop);
            req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 1000 + hop, prev, cur);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            strcpy(prev, cur);
        }
        req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 1020, "/h8");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 1021, "/h9");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_LOOP);
        for (unsigned int hop = 1; hop <= MICROS_VFS_SYMLOOP_MAX + 1; ++hop) {
            snprintf(cur, sizeof(cur), "/h%u", hop);
            req = path_request(context, p1, MICROS_VFS_MESSAGE_UNLINK, 1030 + hop, cur);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        }
    }

    /* 6. Non-root symlink traversal checks target directory execute permissions. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_MKDIR, 993, "/priv");
    req.mode = 0700;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 994, "/priv/secret");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 995, "/priv/secret", "/tosecret");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(sync_cred_ids(context, p1, 1000, 1000, 1000, 1000));
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 996, "/tosecret");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* Non-root lstat("/priv/") enforces trailing-slash X_OK while lstat("/priv") succeeds. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 9960, "/priv");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 9961, "/priv/");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* Long path (> 3840 bytes) through lookup_path_walk does not overflow backend_page. */
    {
        char long_path[MICROS_VFS_PATH_MAX];

        memset(long_path, '/', 4000);
        memcpy(long_path + 4000, "sym", 4);
        req = path_request(context, p1, MICROS_VFS_MESSAGE_STAT, 9962, long_path);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0600));
    }
    CHECK(sync_cred_ids(context, p1, 0, 0, 0, 0));

    /* 7. Opening "/" bumps batched root backend_reference_count; returning to single-process idle
     * on EXIT_PROCESS flushes excess backend refs back to 1. */
    {
        enum micros_vfs_trusted_result attached;
        uint32_t before = context->state.vnodes[0].backend_reference_count;

        CHECK(micros_vfs_attach_console(&context->state, first_writer, 0, &attached) == MICROS_VFS_CORE_OK
              && attached == MICROS_VFS_TRUSTED_OK);
        req = path_request(context, first_writer, MICROS_VFS_MESSAGE_OPEN, 997, "/");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && context->state.vnodes[0].backend_reference_count == before + 1);
        CHECK(fd_call(context, first_writer, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
        CHECK(exit_process(context, first_writer));
        CHECK(context->state.vnodes[0].backend_reference_count == 1
              && context->fixture.nodes[0].backend_references == 1);
    }

    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static struct micros_vfs_request flock_request(
    micros_endpoint_t ep, uint64_t token, uint32_t fd,
    enum micros_vfs_flock_command cmd, enum micros_vfs_lock_type type,
    enum micros_vfs_seek_whence whence, int64_t start, int64_t len
)
{
    return (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_FLOCK,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = ep,
        .reply_token = token,
        .descriptor = fd,
        .command = (uint32_t)cmd,
        .argument = ((uint32_t)whence << 16) | (uint32_t)type,
        .seek_offset = start,
        .lock_length = len,
    };
}

static bool fork_test_process(
    struct vfs_core_test_context *context, micros_endpoint_t parent, micros_endpoint_t child,
    uint64_t pid, uint64_t token
)
{
    struct micros_vfs_control_request ctrl = {
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_FORK_PROCESS,
        .source = context->state.pm_endpoint,
        .reply_token = token,
        .lifecycle_token = token,
        .parent_endpoint = parent,
        .child_endpoint = child,
        .semantic_pid = pid,
    };
    struct micros_vfs_control_result_action act;

    return micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &act)
        == MICROS_VFS_CORE_OK
        && act.result == MICROS_VFS_CONTROL_RESULT_OK;
}

static bool advisory_record_locks_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    const micros_endpoint_t p1 = context->application_endpoint;
    const micros_endpoint_t p2 = UINT32_C(0x0001100b);
    const micros_endpoint_t p3 = UINT32_C(0x0001100c);
    uint32_t fd_rw;
    uint32_t fd_ro;
    uint32_t fd_wo;
    uint32_t fd_dir;

    CHECK(vfs_core_test_initialize_full(context));
    context->state.processes[
        p1 & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)
    ].semantic_pid = UINT64_C(0x100000001);

    /* 1. Open mode checks, non-regular rejections, and range normalization (SEEK_CUR/END, negative l_len, overflow). */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 1100, "/lk");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_rw = act.descriptor;
    {
        uint8_t zeros[100] = {0};

        req = transfer(context, p1, fd_rw, 1101, zeros, sizeof(zeros));
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 1102, "/lk");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_ro = act.descriptor;
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 1103, "/lk");
    req.open_flags = MICROS_VFS_OPEN_WRITE;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_wo = act.descriptor;
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 1104, "/etc");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_dir = act.descriptor;

    /* Non-regular (console fd 0, directory fd_dir) -> MALFORMED; wrong access -> DESCRIPTOR. */
    req = flock_request(p1, 1105, 0, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
    req = flock_request(p1, 1106, fd_dir, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_dir, MICROS_VFS_RESULT_OK));
    req = flock_request(p1, 1107, fd_ro, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR);
    req = flock_request(p1, 1108, fd_wo, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR);
    /* F_GETLK with F_WRLCK succeeds even on O_RDONLY fd! */
    req = flock_request(p1, 1109, fd_ro, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_LOCK_UN);
    /* Invalid ranges & overflow. */
    req = flock_request(p1, 1110, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, -1, 5);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
    req = flock_request(p1, 1111, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 5, INT64_MIN);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
    req = flock_request(p1, 1112, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_END, INT64_MAX, 1);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OVERFLOW);
    req = flock_request(p1, 1113, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, INT64_MAX, 2);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OVERFLOW);

    /* 2. Negative l_len, SEEK_CUR, SEEK_END, split/coalesce, and fork non-inheritance + 64-bit PID F_GETLK. */
    /* fd_rw position is 100 and file size is 100; SEEK_END -10, len -10 -> [80, 89]. */
    req = flock_request(p1, 1114, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_END, -10, -10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    /* Lock [0, 99], unlock [20, 39] (splits into [0, 19] and [40, 99]), downgrade [50, 59] to RDLCK. */
    req = flock_request(p1, 1115, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 100);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p1, 1116, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 20, 20);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p1, 1117, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 50, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    /* Fork p2 and p3: children do NOT inherit p1's locks! */
    CHECK(fork_test_process(context, p1, p2, 20, 1120));
    CHECK(fork_test_process(context, p1, p3, 30, 1121));

    /* p2 F_GETLK sees p1's [0, 19] WRLCK with full 64-bit semantic_pid, sees [20, 39] UNLCK, sees [50, 59] RDLCK! */
    req = flock_request(p2, 1122, fd_rw, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 30);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_LOCK_WR && act.position == 0 && act.transferred_count == 20
          && ((uint64_t)act.uid | ((uint64_t)act.gid << 32)) == UINT64_C(0x100000001));
    req = flock_request(p2, 1123, fd_rw, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 20, 20);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_LOCK_UN);
    req = flock_request(p2, 1124, fd_rw, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 50, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_LOCK_RD && act.position == 50 && act.transferred_count == 10);
    /* p2 can share RDLCK on [50, 59], but WRLCK on [50, 59] fails with AGAIN. */
    req = flock_request(p2, 1125, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 50, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p2, 1126, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 50, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_AGAIN);

    /* 3. Close-any-fd release: p1 closes fd_ro -> releases ALL p1 locks on /lk even though fd_rw & fd_wo remain open! */
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_ro, MICROS_VFS_RESULT_OK));
    req = flock_request(p2, 1127, fd_rw, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_LOCK_UN);
    req = flock_request(p2, 1128, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 0, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 4. F_SETLKW blocking, 2-process & 3-process EDEADLK, EINTR, and cascading downgrade wakeup! */
    /* p1 locks [0, 9] WR; p2 locks [10, 19] WR; p3 locks [20, 29] WR. */
    req = flock_request(p1, 1130, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p2, 1131, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 10, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p3, 1132, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 20, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* p2 parks waiting for [0, 9] (held by p1); p3 parks waiting for [10, 19] (held by p2). */
    req = flock_request(p2, 1133, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && !act.active);
    /* Direct 2-process deadlock: p1 waiting for [10, 19] -> DEADLK! */
    req = flock_request(p1, 1134, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 10, 10);
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_DEADLK);
    /* 3-process cycle: p3 waits for [10, 19], then p1 waits for [20, 29] -> p1->p3->p2->p1 -> DEADLK! */
    req = flock_request(p3, 1135, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 10, 10);
    CHECK(dispatch(context, &req, &act) && !act.active);
    req = flock_request(p1, 1136, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 20, 10);
    CHECK(dispatch(context, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_DEADLK);

    /* CONSOLE_ONLY interrupt leaves p3 parked; INTERRUPT_ALL cancels p3 with INTERRUPTED! */
    {
        struct micros_vfs_control_request intr = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS,
            .source = context->state.pm_endpoint,
            .reply_token = 1137,
            .lifecycle_token = MICROS_VFS_INTERRUPT_CONSOLE_ONLY,
            .child_endpoint = p3,
        };
        struct micros_vfs_control_result_action ctrl_act;

        context->fixture.async_reply_count = 0;
        CHECK(micros_vfs_handle_control(&context->state, &intr, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && context->fixture.async_reply_count == 0);
        intr.reply_token = 1138;
        intr.lifecycle_token = MICROS_VFS_INTERRUPT_ALL;
        CHECK(micros_vfs_handle_control(&context->state, &intr, &context->fixture.io, &ctrl_act)
                  == MICROS_VFS_CORE_OK
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 1135
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);
    }

    /* Unlocking p1's [0, 9] wakes p2! */
    context->fixture.async_reply_count = 0;
    req = flock_request(p1, 1139, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 1133
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);

    /* Cascading downgrade wakeup: p1 locks [0, 9] after p2 unlocks [0, 9], p2 holds [10, 19] WR,
     * p3 waits for RD [10, 19], p2 waits for RD [0, 19]; p1 unlocks [0, 9] -> wakes p2 (downgrades [10, 19])
     * -> immediately wakes p3 on next pass! */
    req = flock_request(p2, 1140, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p1, 1141, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p3, 1142, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 10, 10);
    CHECK(dispatch(context, &req, &act) && !act.active);
    req = flock_request(p2, 1143, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 20);
    CHECK(dispatch(context, &req, &act) && !act.active);
    context->fixture.async_reply_count = 0;
    req = flock_request(p1, 1144, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 0, 10);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && context->fixture.async_reply_count == 2
          && context->fixture.async_replies[0].reply_token == 1143
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && context->fixture.async_replies[1].reply_token == 1142
          && context->fixture.async_replies[1].result == MICROS_VFS_RESULT_OK);

    /* 5. ENOLCK atomicity: fill all 128 lock slots (disjoint 1-byte segments), verify split fails atomically! */
    CHECK(exit_process(context, p2));
    CHECK(exit_process(context, p3));
    for (int64_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        req = flock_request(
            p1, 1200 + (uint64_t)i, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR,
            MICROS_VFS_SEEK_SET, i * 4, 3
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    /* Splitting [0, 2] by unlocking [1, 1] needs 1 extra slot -> NO_LOCKS, leaving [0, 2] untouched! */
    req = flock_request(p1, 1400, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 1, 1);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NO_LOCKS);
    /* Adding a 129th disjoint segment returns NO_LOCKS; prefix/suffix re-locks and bridging succeed! */
    req = flock_request(p1, 1401, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 1000, 1);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NO_LOCKS);
    req = flock_request(p1, 14010, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 2);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p1, 14011, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 1, 2);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    /* Bridging [0, 2] and [4, 6] via adjacent [3, 3] merges into [0, 6] and frees 1 slot! */
    req = flock_request(p1, 14012, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 3, 1);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p1, 1402, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 0, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 6. Unlocking INT64_MAX on a to-EOF lock trims cleanly to [0, INT64_MAX - 1];
     * coalesced [0, INT64_MAX] reports l_len = 0 cleanly in F_GETLK! */
    CHECK(fork_test_process(context, p1, p2, 21, 1403));
    req = flock_request(p1, 14030, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p1, 14031, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, INT64_MAX, 1);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    req = flock_request(p2, 14032, fd_rw, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_LOCK_WR && act.position == 0 && act.transferred_count == (uint64_t)INT64_MAX);
    req = flock_request(p1, 14033, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_UN, MICROS_VFS_SEEK_SET, 0, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = flock_request(p1, 1404, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 1);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p1, 1405, fd_rw, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 1, INT64_MAX);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = flock_request(p2, 1406, fd_rw, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 1);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_LOCK_WR && act.position == 0 && act.transferred_count == 0);

    /* 7. dup2(fd, fd) preserves lock, while dup2(fd1, fd2) on same open file description releases locks
     * and wakes parked F_SETLKW waiter; EXIT_PROCESS of holder also wakes parked waiter! */
    {
        struct micros_vfs_request dreq = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
        uint32_t fd_dup;

        dreq.source = p1;
        dreq.reply_token = 1410;
        dreq.descriptor = fd_rw;
        CHECK(dispatch(context, &dreq, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd_dup = act.descriptor;

        /* dup2(fd_rw, fd_rw) is a no-op and preserves p1's lock! */
        dreq = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
        dreq.source = p1;
        dreq.reply_token = 1411;
        dreq.descriptor = fd_rw;
        dreq.target_descriptor = fd_rw;
        CHECK(dispatch(context, &dreq, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = flock_request(p2, 1412, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 5);
        CHECK(dispatch(context, &req, &act) && !act.active);

        /* dup2(fd_rw, fd_dup) closes fd_dup (same open file!) -> releases p1's lock and wakes p2! */
        context->fixture.async_reply_count = 0;
        dreq.reply_token = 1413;
        dreq.descriptor = fd_rw;
        dreq.target_descriptor = fd_dup;
        CHECK(dispatch(context, &dreq, &act) && act.result == MICROS_VFS_RESULT_OK
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 1412
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_dup, MICROS_VFS_RESULT_OK));

        /* p2 now holds [0, 4]; p1 parks in F_SETLKW; EXIT_PROCESS of p2 wakes p1! */
        req = flock_request(p1, 1414, fd_rw, MICROS_VFS_FLOCK_SETLKW, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 5);
        CHECK(dispatch(context, &req, &act) && !act.active);
        /* Negative validator checks while lock and waiter are live. */
        context->state.locks[0].reserved[0] = 1;
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_ERROR_INVARIANT);
        context->state.locks[0].reserved[0] = 0;
        context->state.locks[0].start = context->state.locks[0].end + 1;
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_ERROR_INVARIANT);
        context->state.locks[0].start = 0;
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

        context->fixture.async_reply_count = 0;
        CHECK(exit_process(context, p2)
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 1414
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);
    }
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_rw, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_wo, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool advisory_record_locks_randomized_model(struct vfs_core_test_context *context)
{
    /* Bytes 0..31 represent offsets 0..31; byte 32 represents the [32..EOF] tail! */
    enum { MODEL_PROCS = 4, MODEL_BYTES = 32, MODEL_SLOTS = 33, MODEL_STEPS = 1200 };
    const micros_endpoint_t eps[MODEL_PROCS] = {
        context->application_endpoint,
        UINT32_C(0x0001100b),
        UINT32_C(0x0001100c),
        UINT32_C(0x0001100d),
    };
    uint8_t ground[MODEL_PROCS][MODEL_SLOTS] = {{0}}; /* 0=UN, 1=RD, 2=WR */
    uint64_t rng = UINT64_C(0x464c4f434b31);
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    uint32_t fd;

    CHECK(vfs_core_test_initialize_full(context));
    context->state.processes[
        eps[0] & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)
    ].semantic_pid = 1;
    req = path_request(context, eps[0], MICROS_VFS_MESSAGE_OPEN, 1500, "/rmod");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    for (size_t p = 1; p < MODEL_PROCS; ++p) {
        CHECK(fork_test_process(context, eps[0], eps[p], p + 1, 1500 + p));
    }
    for (size_t step = 0; step < MODEL_STEPS; ++step) {
        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        size_t proc = (size_t)((rng >> 32) % MODEL_PROCS);
        uint32_t op_sel = (uint32_t)((rng >> 40) % 4);
        enum micros_vfs_lock_type ltype = op_sel == 0 ? MICROS_VFS_LOCK_UN
            : (op_sel == 1 ? MICROS_VFS_LOCK_RD : MICROS_VFS_LOCK_WR);
        bool is_get = (op_sel == 3);
        if (is_get) {
            ltype = ((rng >> 48) & 1) ? MICROS_VFS_LOCK_WR : MICROS_VFS_LOCK_RD;
        }
        int64_t start = (int64_t)((rng >> 16) % MODEL_BYTES);
        int64_t len = (int64_t)((rng >> 24) % 8); /* 0..7, where 0 means to-EOF! */
        if (len > 0 && start + len > MODEL_BYTES) {
            len = MODEL_BYTES - start;
        }
        size_t end_byte = len == 0 ? (MODEL_SLOTS - 1) : (size_t)(start + len - 1);

        bool expect_conflict = false;
        if (ltype != MICROS_VFS_LOCK_UN) {
            for (size_t other = 0; other < MODEL_PROCS && !expect_conflict; ++other) {
                if (other == proc) {
                    continue;
                }
                for (size_t b = (size_t)start; b <= end_byte; ++b) {
                    if (ground[other][b] == MICROS_VFS_LOCK_WR
                        || (ltype == MICROS_VFS_LOCK_WR && ground[other][b] != 0)) {
                        expect_conflict = true;
                        break;
                    }
                }
            }
        }
        req = flock_request(
            eps[proc], 2000 + step, fd,
            is_get ? MICROS_VFS_FLOCK_GETLK : MICROS_VFS_FLOCK_SETLK,
            ltype, MICROS_VFS_SEEK_SET, start, len
        );
        CHECK(dispatch(context, &req, &act) && act.active);
        if (is_get) {
            if (act.result != MICROS_VFS_RESULT_OK
                || (expect_conflict ? (act.descriptor == MICROS_VFS_LOCK_UN)
                                    : (act.descriptor != MICROS_VFS_LOCK_UN))) {
                fprintf(stderr, "flock model GETLK mismatch seed=0x464c4f434b31 step=%zu\n", step);
                return false;
            }
        } else if (expect_conflict) {
            if (act.result != MICROS_VFS_RESULT_AGAIN) {
                fprintf(stderr, "flock model conflict mismatch seed=0x464c4f434b31 step=%zu\n", step);
                return false;
            }
        } else {
            if (act.result != MICROS_VFS_RESULT_OK) {
                fprintf(stderr, "flock model apply mismatch seed=0x464c4f434b31 step=%zu res=%d\n",
                        step, (int)act.result);
                return false;
            }
            for (size_t b = (size_t)start; b <= end_byte; ++b) {
                ground[proc][b] = ltype == MICROS_VFS_LOCK_UN ? 0 : (uint8_t)ltype;
            }
        }
        /* Cross-check ground-truth byte array against VFS lock table every 16 steps + final step. */
        if ((step & 15U) == 15U || step + 1 == MODEL_STEPS) {
            uint8_t actual[MODEL_PROCS][MODEL_SLOTS] = {{0}};

            for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
                const struct micros_vfs_flock_entry *e = &context->state.locks[i];

                if (e->vnode == 0) {
                    continue;
                }
                size_t p_idx = 0;
                while (p_idx < MODEL_PROCS
                       && context->state.processes[e->owner_slot - 1].endpoint != eps[p_idx]) {
                    ++p_idx;
                }
                CHECK(p_idx < MODEL_PROCS);
                size_t lo = e->start >= MODEL_BYTES ? MODEL_BYTES : (size_t)e->start;
                size_t hi = e->end == (uint64_t)INT64_MAX ? MODEL_BYTES
                    : (e->end >= MODEL_BYTES ? MODEL_BYTES : (size_t)e->end);
                for (size_t b = lo; b <= hi; ++b) {
                    CHECK(actual[p_idx][b] == 0);
                    actual[p_idx][b] = e->lock_type;
                }
            }
            if (memcmp(ground, actual, sizeof(ground)) != 0
                || micros_vfs_state_validate(&context->state) != MICROS_VFS_CORE_OK) {
                fprintf(stderr, "flock model state mismatch seed=0x464c4f434b31 step=%zu\n", step);
                return false;
            }
        }
    }
    for (size_t p = 1; p < MODEL_PROCS; ++p) {
        CHECK(exit_process(context, eps[p]));
    }
    CHECK(fd_call(context, eps[0], MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static struct micros_vfs_request poll_request(
    micros_endpoint_t ep, uint64_t token, uint32_t want_in, uint32_t want_out,
    uint32_t check_valid, uint32_t flags
)
{
    return (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_POLL,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .flags = flags,
        .source = ep,
        .reply_token = token,
        .command = want_in,
        .argument = want_out,
        .count = check_valid,
    };
}

static bool clofork_and_poll_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    const micros_endpoint_t p1 = context->application_endpoint;
    const micros_endpoint_t p2 = UINT32_C(0x0001100b);
    uint32_t fd_cf;
    uint32_t fd_keep;
    uint32_t fd_dup_cf;
    uint32_t pr;
    uint32_t pw;

    CHECK(vfs_core_test_initialize_full(context));

    /* 1. O_CLOFORK, F_GETFD/F_SETFD(FD_CLOFORK), F_DUPFD_CLOFORK, and FORK_PROCESS exclusion. */
    req = path_request(context, p1, MICROS_VFS_MESSAGE_OPEN, 3000, "/cf");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
        | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_CLOFORK;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_cf = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
    req.descriptor = fd_cf;
    req.command = MICROS_VFS_FCNTL_GETFD;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.descriptor == MICROS_VFS_FD_CLOFORK);

    /* Plain DUP clears FD_CLOFORK; DUP with MICROS_VFS_FD_CLOFORK sets FD_CLOFORK. */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
    req.descriptor = fd_cf;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_keep = act.descriptor;
    req.argument = MICROS_VFS_FD_CLOFORK;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_dup_cf = act.descriptor;

    CHECK(fork_test_process(context, p1, p2, 25, 3001));
    /* In child p2: fd_cf and fd_dup_cf must be closed (DESCRIPTOR), while fd_keep is inherited! */
    CHECK(fd_call(context, p2, MICROS_VFS_MESSAGE_FSTAT, fd_cf, MICROS_VFS_RESULT_DESCRIPTOR));
    CHECK(fd_call(context, p2, MICROS_VFS_MESSAGE_FSTAT, fd_dup_cf, MICROS_VFS_RESULT_DESCRIPTOR));
    CHECK(fd_call(context, p2, MICROS_VFS_MESSAGE_FSTAT, fd_keep, MICROS_VFS_RESULT_OK));
    CHECK(exit_process(context, p2));
    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    /* 2. Nonblocking poll: regular file ready, closed high fd (24) -> POLLNVAL, pipe IN/OUT/HUP/ERR. */
    uint32_t b_keep = UINT32_C(1) << fd_keep;
    uint32_t b_closed = UINT32_C(1) << 24;
    req = poll_request(p1, 3010, b_keep | b_closed, b_keep, b_keep | b_closed, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (uint32_t)act.position == b_keep
          && (uint32_t)(act.position >> 32) == b_keep
          && act.transferred_count == 0
          && act.mode == b_closed);

    /* Console POLLIN queries TTY (false -> 0 / AGAIN on BLOCK; true -> POLLIN). */
    context->fixture.tty_poll_ready = false;
    req = poll_request(p1, 3011, 1U, 0, 1U, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.position == 0 && act.transferred_count == 0 && act.mode == 0);
    req = poll_request(p1, 3012, 1U, 0, 1U, MICROS_VFS_POLL_BLOCK);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_AGAIN);
    context->fixture.tty_poll_ready = true;
    req = poll_request(p1, 3013, 1U, 0, 1U, MICROS_VFS_POLL_BLOCK);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (uint32_t)act.position == 1U);
    context->fixture.tty_poll_ready = false;

    /* Pipe readiness + blocking poll wake + HUP + ERR + EINTR + EXIT cleanup! */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    req.source = p1;
    req.reply_token = 3014;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    pr = act.descriptor;
    pw = act.mode;
    uint32_t b_pr = UINT32_C(1) << pr;
    uint32_t b_pw = UINT32_C(1) << pw;
    req = poll_request(p1, 30140, b_pr, b_pw, b_pr | b_pw, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (uint32_t)act.position == 0 && (uint32_t)(act.position >> 32) == b_pw);
    CHECK(share_end(context, pw, p2));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pw, MICROS_VFS_RESULT_OK));
    uint32_t p2_pw = 0;
    {
        size_t s2 = 0;

        while (s2 < MICROS_VFS_PROCESS_CAPACITY
               && context->state.processes[s2].endpoint != p2) {
            ++s2;
        }
        CHECK(s2 < MICROS_VFS_PROCESS_CAPACITY);
        for (uint32_t d = 0; d < MICROS_VFS_DESCRIPTOR_CAPACITY; ++d) {
            uint16_t r = context->state.processes[s2].descriptors[d];
            if (r != 0 && context->state.open_files[r - 1].kind == MICROS_VFS_OBJECT_PIPE) {
                p2_pw = d;
                break;
            }
        }
        CHECK(p2_pw != 0);
    }

    /* p1 blocks in POLL on empty pipe read end -> p2 writes -> wakes p1 with POLLIN! */
    req = poll_request(p1, 3015, b_pr, 0, b_pr, MICROS_VFS_POLL_BLOCK);
    CHECK(dispatch(context, &req, &act) && !act.active && context->state.poll_waiter_count == 1);
    context->fixture.async_reply_count = 0;
    req = transfer(context, p2, p2_pw, 3016, (const uint8_t *)"hi", 2);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && context->state.poll_waiter_count == 0
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 3015
          && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && (uint32_t)context->fixture.async_replies[0].position == b_pr);
    /* Drain bytes, park again, interrupt with CONSOLE_ONLY (stays parked) then INTERRUPT_ALL (EINTR)! */
    req = transfer(context, p1, pr, 3017, NULL, 2);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = poll_request(p1, 3018, b_pr, 0, b_pr, MICROS_VFS_POLL_BLOCK);
    CHECK(dispatch(context, &req, &act) && !act.active && context->state.poll_waiter_count == 1);
    {
        struct micros_vfs_control_request intr = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS,
            .source = context->state.pm_endpoint,
            .reply_token = 3019,
            .lifecycle_token = MICROS_VFS_INTERRUPT_CONSOLE_ONLY,
            .child_endpoint = p1,
        };
        struct micros_vfs_control_result_action cact;

        context->fixture.async_reply_count = 0;
        CHECK(micros_vfs_handle_control(&context->state, &intr, &context->fixture.io, &cact)
                  == MICROS_VFS_CORE_OK
              && context->state.poll_waiter_count == 1 && context->fixture.async_reply_count == 0);
        intr.reply_token = 3020;
        intr.lifecycle_token = MICROS_VFS_INTERRUPT_ALL;
        CHECK(micros_vfs_handle_control(&context->state, &intr, &context->fixture.io, &cact)
                  == MICROS_VFS_CORE_OK
              && context->state.poll_waiter_count == 0
              && context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 3018
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);
    }

    /* p1 closes pr -> p2 polling p2_pw sees POLLERR (bit in transferred_count >> 32) and NOT POLLOUT! */
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pr, MICROS_VFS_RESULT_OK));
    uint32_t b_p2_pw = UINT32_C(1) << p2_pw;
    req = poll_request(p2, 3021, 0, b_p2_pw, b_p2_pw, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (uint32_t)(act.position >> 32) == 0
          && (uint32_t)(act.transferred_count >> 32) == b_p2_pw);
    CHECK(exit_process(context, p2));

    /* 3. PTY master/slave poll wakeup + HUP + EXIT cleanup of parked poll waiter! */
    uint32_t master;
    uint32_t slave;
    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(share_end(context, slave, p2));
    uint32_t p2_slave = slave;
    uint32_t b_master = UINT32_C(1) << master;
    uint32_t b_p2_slave = UINT32_C(1) << p2_slave;
    /* Master parks on POLLIN -> p2 writes to slave -> wakes master with POLLIN! */
    req = poll_request(p1, 3030, b_master, 0, b_master, MICROS_VFS_POLL_BLOCK);
    CHECK(dispatch(context, &req, &act) && !act.active && context->state.poll_waiter_count == 1);
    context->fixture.async_reply_count = 0;
    req = transfer(context, p2, p2_slave, 3031, (const uint8_t *)"ok", 2);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && context->state.poll_waiter_count == 0
          && context->fixture.async_reply_count == 1
          && context->fixture.async_replies[0].reply_token == 3030
          && (uint32_t)context->fixture.async_replies[0].position == b_master);
    /* Master writes a line to slave, then closes master -> hung-up slave has BOTH POLLIN and POLLHUP
     * (and NOT POLLOUT)! */
    req = transfer(context, p1, master, 30310, (const uint8_t *)"ln\n", 3);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    req = poll_request(p2, 3032, b_p2_slave, b_p2_slave, b_p2_slave, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (uint32_t)act.position == b_p2_slave
          && (uint32_t)(act.position >> 32) == 0
          && (uint32_t)act.transferred_count == b_p2_slave);
    CHECK(exit_process(context, p2));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));

    /* PTY master after slave close reports POLLHUP WITHOUT POLLOUT (mutually exclusive!);
     * exiting while actively parked in MICROS_VFS_WAITER_POLL cleans up poll_waiter_count! */
    CHECK(pty_open_pair(context, &master, &slave));
    b_master = UINT32_C(1) << master;
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));
    req = poll_request(p1, 3033, b_master, b_master, b_master, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (uint32_t)(act.position >> 32) == 0
          && (uint32_t)act.transferred_count == b_master);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));

    CHECK(pty_open_pair(context, &master, &slave));
    CHECK(share_end(context, slave, p2));
    p2_slave = slave;
    b_p2_slave = UINT32_C(1) << p2_slave;
    req = poll_request(p2, 3034, b_p2_slave, 0, b_p2_slave, MICROS_VFS_POLL_BLOCK);
    CHECK(dispatch(context, &req, &act) && !act.active && context->state.poll_waiter_count == 1);
    CHECK(exit_process(context, p2) && context->state.poll_waiter_count == 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, master, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, slave, MICROS_VFS_RESULT_OK));

    /* 4. Live bit-31 descriptor (fd == 31) poll: POLLOUT, blocking POLLIN wake, POLLHUP, POLLERR, POLLNVAL. */
    {
        uint32_t hi_pr;
        uint32_t hi_pw;
        const uint32_t bit31 = UINT32_C(1) << 31;

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
        req.source = p1;
        req.reply_token = 3040;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        hi_pr = act.descriptor;
        hi_pw = act.mode;

        /* Move read end onto fd 31 (bit 31) via DUP2, close original read end. */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
        req.source = p1;
        req.reply_token = 3041;
        req.descriptor = hi_pr;
        req.target_descriptor = 31;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.descriptor == 31);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, hi_pr, MICROS_VFS_RESULT_OK));

        /* Share write end with p2 and close p1's write end so p2 drives wakeups + HUP. */
        CHECK(share_end(context, hi_pw, p2));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, hi_pw, MICROS_VFS_RESULT_OK));
        uint32_t p2_hi_pw = 0;
        {
            size_t s2 = 0;

            while (s2 < MICROS_VFS_PROCESS_CAPACITY && context->state.processes[s2].endpoint != p2) {
                ++s2;
            }
            CHECK(s2 < MICROS_VFS_PROCESS_CAPACITY);
            for (uint32_t d = 0; d < MICROS_VFS_DESCRIPTOR_CAPACITY; ++d) {
                uint16_t r = context->state.processes[s2].descriptors[d];
                if (r != 0 && context->state.open_files[r - 1].kind == MICROS_VFS_OBJECT_PIPE) {
                    p2_hi_pw = d;
                    break;
                }
            }
            CHECK(p2_hi_pw != 0);
        }
        /* Move p2's write end onto fd 31 too! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
        req.source = p2;
        req.reply_token = 3042;
        req.descriptor = p2_hi_pw;
        req.target_descriptor = 31;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.descriptor == 31);
        CHECK(fd_call(context, p2, MICROS_VFS_MESSAGE_CLOSE, p2_hi_pw, MICROS_VFS_RESULT_OK));

        /* POLLOUT on p2's fd 31 */
        req = poll_request(p2, 3043, 0, bit31, bit31, 0);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && (uint32_t)(act.position >> 32) == bit31 && act.transferred_count == 0 && act.mode == 0);

        /* Blocking POLLIN on p1's fd 31 woken by p2 write on fd 31 */
        req = poll_request(p1, 3044, bit31, 0, bit31, MICROS_VFS_POLL_BLOCK);
        CHECK(dispatch(context, &req, &act) && !act.active && context->state.poll_waiter_count == 1);
        context->fixture.async_reply_count = 0;
        req = transfer(context, p2, 31, 3045, (const uint8_t *)"Z", 1);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && context->state.poll_waiter_count == 0
              && context->fixture.async_reply_count == 1
              && (uint32_t)context->fixture.async_replies[0].position == bit31);

        /* Close p2's fd 31 -> POLLHUP on p1's fd 31 (bit 31 of transferred_count) */
        CHECK(fd_call(context, p2, MICROS_VFS_MESSAGE_CLOSE, 31, MICROS_VFS_RESULT_OK));
        req = poll_request(p1, 3046, bit31, 0, bit31, 0);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && (uint32_t)act.position == bit31
              && (uint32_t)act.transferred_count == bit31);

        /* Close p1's fd 31 -> POLLNVAL on fd 31 (bit 31 of mode) */
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, 31, MICROS_VFS_RESULT_OK));
        req = poll_request(p1, 3047, bit31, 0, bit31, 0);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.position == 0 && act.transferred_count == 0 && act.mode == bit31);

        /* Separate pipe for POLLERR on bit 31 */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
        req.source = p1;
        req.reply_token = 3048;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        hi_pr = act.descriptor;
        hi_pw = act.mode;
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
        req.source = p1;
        req.reply_token = 3049;
        req.descriptor = hi_pw;
        req.target_descriptor = 31;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, hi_pw, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, hi_pr, MICROS_VFS_RESULT_OK));
        req = poll_request(p1, 3050, 0, bit31, bit31, 0);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && (uint32_t)(act.transferred_count >> 32) == bit31);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, 31, MICROS_VFS_RESULT_OK));
        CHECK(exit_process(context, p2));
    }
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool map_io_pins_and_pread_pwrite_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    struct micros_vfs_control_request ctrl;
    struct micros_vfs_control_result_action cact;
    micros_endpoint_t p1;
    micros_endpoint_t p2;
    uint32_t rw_fd;
    uint32_t ro_fd;
    uint32_t pin_rw;
    uint32_t pin_ro;
    uint64_t ino;
    micros_grant_t g;

    CHECK(vfs_core_test_initialize_full(context));
    p1 = context->application_endpoint;
    p2 = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 22U;

    /* Create /mapf with 8 bytes "ABCDEFGH". */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/mapf",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    rw_fd = act.descriptor;
    req = transfer(context, p1, rw_fd, 4001, (const uint8_t *)"ABCDEFGH", 8);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* User-fd PREAD / PWRITE do NOT advance open_file->position (still 8)! */
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, NULL, 4
    );
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4002, .command = MICROS_VFS_MAP_IO_PREAD,
        .descriptor = rw_fd, .argument = MICROS_VFS_MAP_IO_USER_FD,
        .grant = g, .seek_offset = 2, .count = 4,
    };
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 4
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, g), "CDEF", 4) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, g));

    g = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"xy", 2
    );
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4003, .command = MICROS_VFS_MAP_IO_PWRITE,
        .descriptor = rw_fd, .argument = MICROS_VFS_MAP_IO_USER_FD,
        .grant = g, .seek_offset = 1, .count = 2,
    };
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 2);

    /* Confirm lseek(SEEK_CUR) is still 8! */
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_LSEEK, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4004, .descriptor = rw_fd,
        .command = MICROS_VFS_SEEK_CUR, .seek_offset = 0,
    };
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 8);

    /* Open O_RDONLY -> AUTH_PIN with AUTH_SHARED | AUTH_WRITE rejected with ACCESS;
     * AUTH_PIN with AUTH_SHARED (read-only) calls vm_authorize_shared without WRITE! */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/mapf", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    ro_fd = act.descriptor;

    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4005, .command = MICROS_VFS_MAP_IO_AUTH_PIN,
        .descriptor = ro_fd,
        .argument = MICROS_VFS_MAP_IO_AUTH_SHARED | MICROS_VFS_MAP_IO_AUTH_WRITE,
    };
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS
          && context->fixture.vm_authorize_calls == 0);

    req.reply_token = 4006;
    req.argument = MICROS_VFS_MAP_IO_AUTH_SHARED;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && context->fixture.vm_authorize_calls == 1
          && (context->fixture.last_vm_auth_max_prot & 2U) == 0);
    pin_ro = act.descriptor;
    ino = act.position;

    /* AUTH_PIN on rw_fd -> close(rw_fd) -> PWRITE with CLAMP_EOF still writes back
     * without extending past EOF! */
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4007, .command = MICROS_VFS_MAP_IO_AUTH_PIN,
        .descriptor = rw_fd,
        .argument = MICROS_VFS_MAP_IO_AUTH_SHARED | MICROS_VFS_MAP_IO_AUTH_WRITE,
    };
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.position == ino && act.transferred_count == 8
          && context->fixture.vm_authorize_calls == 2
          && (context->fixture.last_vm_auth_max_prot & 2U) != 0);
    pin_rw = act.descriptor;

    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, rw_fd, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, ro_fd, MICROS_VFS_RESULT_OK));

    /* Writing through read-only pin rejected with ACCESS. */
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"ZZZZ", 4
    );
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4008, .command = MICROS_VFS_MAP_IO_PWRITE,
        .descriptor = pin_ro, .argument = MICROS_VFS_MAP_IO_CLAMP_EOF,
        .grant = g, .seek_offset = 6, .count = 4,
    };
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

    /* Writing 4 bytes at offset 6 with CLAMP_EOF on 8-byte file writes ONLY 2 bytes! */
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"9876", 4
    );
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4009, .command = MICROS_VFS_MAP_IO_PWRITE,
        .descriptor = pin_rw, .argument = MICROS_VFS_MAP_IO_CLAMP_EOF | MICROS_VFS_MAP_IO_FSYNC,
        .grant = g, .seek_offset = 6, .count = 4,
    };
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 2);

    /* FORK inherits pins (increments vnode refcount), EXIT releases child's pins cleanly! */
    ctrl = (struct micros_vfs_control_request){
        .version = MICROS_VFS_PROTOCOL_VERSION, .command = MICROS_VFS_CONTROL_FORK_PROCESS,
        .source = context->fixture.pm_endpoint, .reply_token = 4010, .lifecycle_token = 4010,
        .semantic_pid = 22, .parent_endpoint = p1, .child_endpoint = p2,
    };
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK
          && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    /* Child reads back "AxyDEF98" through inherited pin_ro! */
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, p2, MICROS_GRANT_PERMISSION_WRITE, NULL, 8
    );
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p2, .reply_token = 4011, .command = MICROS_VFS_MAP_IO_PREAD,
        .descriptor = pin_ro, .grant = g, .seek_offset = 0, .count = 8,
    };
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 8
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, g), "AxyDEF98", 8) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, g));

    /* MAP_IO_POPULATE reads authentic file bytes via VFS and pushes them to VM with exact key & index! */
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 40110, .command = MICROS_VFS_MAP_IO_POPULATE,
        .descriptor = pin_ro, .argument = MICROS_VFS_MAP_IO_POPULATE_OVERWRITE,
        .seek_offset = 0, .grant_offset = UINT64_C(0x40200000),
    };
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && context->fixture.vm_populate_calls == 1
          && context->fixture.last_vm_pop_va == UINT64_C(0x40200000)
          && context->fixture.last_vm_pop_key == ino
          && context->fixture.last_vm_pop_page_idx == 0
          && memcmp(context->fixture.last_vm_pop_bytes, "AxyDEF98", 8) == 0);

    /* Exit p2 releases its 2 pins; UNPIN releases p1's 2 pins! */
    CHECK(exit_process(context, p2));
    req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_MAP_IO, .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = p1, .reply_token = 4012, .command = MICROS_VFS_MAP_IO_UNPIN, .descriptor = pin_ro,
    };
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req.reply_token = 4013;
    req.descriptor = pin_rw;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool write_core_control_test(struct vfs_core_test_context *context)
{
    micros_endpoint_t p1;
    micros_endpoint_t pm;
    struct micros_vfs_control_request ctrl = {0};
    struct micros_vfs_control_result_action cact = {0};
    struct micros_vfs_request req = {0};
    struct micros_vfs_result_action act = {0};
    const uint8_t core_v1[16] = {
        0x7f, 'E', 'L', 'F', '_', 'C', 'O', 'R', 'E', '_', 'V', '1', '_', '1', '2', '3'
    };
    const uint8_t core_v2[8] = {0x7f, 'E', 'L', 'F', '_', 'V', '2', '!'};
    uint8_t readback[32] = {0};
    micros_grant_t g;
    uint32_t fd = 0;

    CHECK(vfs_core_test_initialize_full(context));
    p1 = context->application_endpoint;
    pm = context->fixture.pm_endpoint;

    /* Create /coredir and chdir into it */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/coredir", 0, 0755);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHDIR, "/coredir", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 1. WRITE_CORE creates ./core (0600 & ~umask) and writes exact bytes */
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, pm, MICROS_GRANT_PERMISSION_READ, core_v1, sizeof(core_v1)
    );
    ctrl = (struct micros_vfs_control_request){
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_WRITE_CORE,
        .source = pm,
        .reply_token = 5001,
        .lifecycle_token = p1,
        .child_endpoint = p1,
        .request_grant = g,
        .request_size = sizeof(core_v1),
    };
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/coredir/core", MICROS_VFS_OPEN_READ, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
    req.descriptor = fd;
    req.count = sizeof(readback);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, readback, sizeof(readback)
    );
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == sizeof(core_v1)
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant),
                    core_v1, sizeof(core_v1)) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 2. Overwriting existing regular ./core truncates cleanly to smaller size */
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, pm, MICROS_GRANT_PERMISSION_READ, core_v2, sizeof(core_v2)
    );
    ctrl.reply_token = 5002;
    ctrl.request_grant = g;
    ctrl.request_size = sizeof(core_v2);
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

    memset(readback, 0, sizeof(readback));
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/coredir/core", MICROS_VFS_OPEN_READ, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
    req.descriptor = fd;
    req.count = sizeof(readback);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, readback, sizeof(readback)
    );
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == sizeof(core_v2)
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant),
                    core_v2, sizeof(core_v2)) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 3. Replace ./core with symlink -> WRITE_CORE MUST refuse with ACCESS (O_NOFOLLOW)! */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_UNLINK, "/coredir/core", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/coredir/victim",
        MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_READ, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    req.descriptor = fd;
    req.count = 4;
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"SAFE", 4
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 5003, "/coredir/victim", "/coredir/core");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    g = vfs_test_fixture_add_application_grant(
        &context->fixture, pm, MICROS_GRANT_PERMISSION_READ, core_v1, sizeof(core_v1)
    );
    ctrl.reply_token = 5004;
    ctrl.request_grant = g;
    ctrl.request_size = sizeof(core_v1);
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_ACCESS);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

    /* Victim file remains untouched! */
    memset(readback, 0, sizeof(readback));
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/coredir/victim", MICROS_VFS_OPEN_READ, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
    req.descriptor = fd;
    req.count = sizeof(readback);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, readback, sizeof(readback)
    );
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 4
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant),
                    "SAFE", 4) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 4. Directory at ./core -> WRITE_CORE refuses with ACCESS! */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_UNLINK, "/coredir/core", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/coredir/core", 0, 0755);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, pm, MICROS_GRANT_PERMISSION_READ, core_v1, sizeof(core_v1)
    );
    ctrl.reply_token = 5005;
    ctrl.request_grant = g;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_ACCESS);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

    /* 5. Foreign regular file owned by uid 1000 -> root (euid 0) WRITE_CORE MUST refuse with ACCESS! */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_RMDIR, "/coredir/core", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/coredir/core",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = transfer(context, p1, fd, 5006, (const uint8_t *)"USER", 4);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHOWN, "/coredir/core", 0, 0);
    req.command = 1000;
    req.argument = 1000;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, pm, MICROS_GRANT_PERMISSION_READ, core_v1, sizeof(core_v1)
    );
    ctrl.reply_token = 5007;
    ctrl.request_grant = g;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_ACCESS);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
    /* Verify foreign ./core content was NOT overwritten */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/coredir/core", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
    req.descriptor = fd;
    req.count = 4;
    req.reply_token = 5008;
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, readback, sizeof(readback)
    );
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 4
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant),
                    "USER", 4) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 6. Own permissive 0644 ./core -> unlinked & replaced with fresh 0600 inode;
     * open descriptor on old inode still reads original "USER" bytes! */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHOWN, "/coredir/core", 0, 0);
    req.command = 0;
    req.argument = 0;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/coredir/core", 0, 0644);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/coredir/core", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    g = vfs_test_fixture_add_application_grant(
        &context->fixture, pm, MICROS_GRANT_PERMISSION_READ, core_v1, sizeof(core_v1)
    );
    ctrl.reply_token = 5010;
    ctrl.request_grant = g;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
    /* Fresh ./core must be 0600, NOT 0644 */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/coredir/core", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (act.mode & 0777U) == 0600U && act.transferred_count == sizeof(core_v1));
    /* Pre-opened FD on old ./core inode must still hold original "USER" bytes! */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
    req.descriptor = fd;
    req.count = 4;
    req.reply_token = 5011;
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, readback, sizeof(readback)
    );
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 4
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant),
                    "USER", 4) == 0
          && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 7. SYNC succeeds cleanly, and QUIESCE drains TTY (nonzero request_id + AGAIN polling)
     *    and marks VFS read-only rejecting ALL mutating paths (MKDIR, OPEN-W, regular WRITE,
     *    MAP_IO_PWRITE, AF_UNIX bind, and VFS_CONTROL_WRITE_CORE)! */
    {
        struct micros_vfs_request open_rw = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/coredir/core",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
        );
        CHECK(dispatch_and_revoke(context, &open_rw, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
    }
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SYNC);
    req.reply_token = 5012;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    {
        struct micros_vfs_control_request qctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_QUIESCE,
            .source = pm,
            .reply_token = 5013,
        };

        CHECK(micros_vfs_handle_control(&context->state, &qctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
        qctrl.reply_token = 5014;
        CHECK(micros_vfs_handle_control(&context->state, &qctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    }
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/coredir/after_q", 0, 0755);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/coredir/after_q_f",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    /* Regular-file WRITE rejected with EROFS while QUIESCING. */
    {
        const uint8_t payload[4] = {'X', 'Y', 'Z', 'W'};
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd;
        req.count = sizeof(payload);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, payload, sizeof(payload)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY
              && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    }
    /* MAP_IO_PWRITE rejected with EROFS while QUIESCING. */
    {
        const uint8_t payload[4] = {'P', 'W', 'R', 'T'};
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_MAP_IO);
        req.command = MICROS_VFS_MAP_IO_PWRITE;
        req.argument = MICROS_VFS_MAP_IO_USER_FD;
        req.descriptor = fd;
        req.seek_offset = 0;
        req.count = sizeof(payload);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, payload, sizeof(payload)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY
              && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    }
    /* AF_UNIX bind rejected with EROFS while QUIESCING. */
    {
        struct micros_vfs_socket_wire w = {0};
        uint32_t sfd = 0;

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SOCKET);
        req.descriptor = MICROS_VFS_AF_UNIX;
        req.command = MICROS_VFS_SOCKET_CREATE;
        req.argument = MICROS_VFS_SOCK_STREAM;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        sfd = act.descriptor;

        w.addr.family = MICROS_VFS_AF_UNIX;
        w.addr.path_len = 15;
        memcpy(w.addr.path, "/coredir/q.sock", 15);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SOCKET);
        req.descriptor = sfd;
        req.command = MICROS_VFS_SOCKET_BIND;
        req.count = sizeof(w);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&w, sizeof(w)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY
              && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, sfd, MICROS_VFS_RESULT_OK));
    }
    /* VFS_CONTROL_WRITE_CORE rejected with CONTROL_RESULT_STATE while QUIESCING. */
    {
        struct micros_vfs_control_request wctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_WRITE_CORE,
            .source = pm,
            .reply_token = 5015,
            .child_endpoint = p1,
            .request_grant = 1,
            .request_size = 4,
        };
        CHECK(micros_vfs_handle_control(&context->state, &wctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_STATE);
    }
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/coredir/core", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    context->state.shutdown_flags = 0;

    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool dirfd_at_utimens_fchdir_and_flags_test(struct vfs_core_test_context *context)
{
    micros_endpoint_t p1;
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    uint32_t d1_fd = 0;
    uint32_t d2_fd = 0;
    uint32_t file_fd = 0;
    uint8_t buf[256];
    struct micros_vfs_stat_info info;

    CHECK(vfs_core_test_initialize_full(context));
    p1 = context->application_endpoint;

    /* Create /at1 and /at2 and open directory fds for both */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/at1", 0, 0755);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/at2", 0, 0755);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/at1", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    d1_fd = act.descriptor;
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/at2", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    d2_fd = act.descriptor;

    /* 1. openat: relative to d1_fd, invalid dirfd -> EBADF, non-dir dirfd -> ENOTDIR, abs ignores dirfd */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "alpha",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
    );
    req.flags = MICROS_VFS_PATH_AT_DIRFD;
    req.dirfd = d1_fd;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    file_fd = act.descriptor;

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "alpha", MICROS_VFS_OPEN_READ, 0);
    req.flags = MICROS_VFS_PATH_AT_DIRFD;
    req.dirfd = 29;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR);

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "alpha", MICROS_VFS_OPEN_READ, 0);
    req.flags = MICROS_VFS_PATH_AT_DIRFD;
    req.dirfd = file_fd;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);

    /* Absolute path ignores bogus dirfd = 31 */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/at1/alpha", 0, 0);
    req.flags = MICROS_VFS_PATH_AT_DIRFD;
    req.dirfd = 31;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 2. mkdirat, mkfifoat, symlinkat (AT_DIRFD2), readlinkat (AT_DIRFD) */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "sub", 0, 0755);
    req.flags = MICROS_VFS_PATH_AT_DIRFD;
    req.dirfd = d1_fd;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKFIFO, "fifo1", 0, 0640);
    req.flags = MICROS_VFS_PATH_AT_DIRFD;
    req.dirfd = d1_fd;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    {
        static const uint8_t sym_pair[] = "alpha\0sym";
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SYMLINK);
        req.flags = MICROS_VFS_PATH_AT_DIRFD2;
        req.dirfd2 = d1_fd;
        req.path_length = 6;
        req.count = 4;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, sym_pair, sizeof(sym_pair)
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        memset(buf, 0, sizeof(buf));
        memcpy(buf, "sym", 4);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READLINK);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d1_fd;
        req.path_length = 4;
        req.count = 32;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == 5
              && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant),
                        "alpha", 5) == 0
              && vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    }

    /* 3. fchmodat(AT_SYMLINK_NOFOLLOW) rejects symlink with NOT_SUPPORTED; works on regular file */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "sym", 0, 0600);
    req.flags = MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_PATH_NOFOLLOW;
    req.dirfd = d1_fd;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "alpha", 0, 0600);
    req.flags = MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_PATH_NOFOLLOW;
    req.dirfd = d1_fd;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 4. fchownat(AT_SYMLINK_NOFOLLOW) updates symlink uid/gid without changing target */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHOWN, "sym", 0, 0);
    req.flags = MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_PATH_NOFOLLOW;
    req.dirfd = d1_fd;
    req.command = 1001;
    req.argument = 2002;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "sym", 0, 0);
    req.flags = MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_STAT_NOFOLLOW;
    req.dirfd = d1_fd;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.uid == 1001 && act.gid == 2002);

    /* 5. renameat across d1_fd -> d2_fd, then unlinkat(0) and unlinkat(RMDIR) */
    {
        static const uint8_t ren_pair[] = "fifo1\0moved_fifo";
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_RENAME);
        req.flags = MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_PATH_AT_DIRFD2;
        req.dirfd = d1_fd;
        req.dirfd2 = d2_fd;
        req.path_length = 6;
        req.count = 11;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, ren_pair, sizeof(ren_pair)
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_UNLINK, "moved_fifo", 0, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d2_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_RMDIR, "sub", 0, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d1_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    /* 6. UTIMENS + FUTIMENS + authoritative VFS clock + extended STAT/FSTAT + permissions */
    {
        /* Sync VFS wall clock offset via PM control (SYNC_CLOCK) and set TTY clock ticks. */
        struct micros_vfs_control_request clk_req = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CLOCK,
            .source = context->state.pm_endpoint,
            .reply_token = 9101,
            .lifecycle_token = UINT64_C(1700000000000000000),
        };
        struct micros_vfs_control_result_action clk_act = {0};

        context->fixture.tty_ticks = 100000; /* 10 ms -> VFS now = 1700000000_010000000 */
        CHECK(micros_vfs_handle_control(&context->state, &clk_req, &context->fixture.io, &clk_act)
                  == MICROS_VFS_CORE_OK
              && clk_act.active && clk_act.result == MICROS_VFS_CONTROL_RESULT_OK);

        /* Explicit PAST timestamps: ctime_ns must equal authoritative VFS now (NOT max()) */
        struct micros_vfs_utimens ut = {
            .atime_ns = UINT64_C(1000000123),
            .mtime_ns = UINT64_C(2000000456),
            .flags = MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_MTIME_SET,
        };
        memset(buf, 0, sizeof(buf));
        memcpy(buf, &ut, sizeof(ut));
        memcpy(buf + sizeof(ut), "alpha", 6);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_UTIMENS);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d1_fd;
        req.path_length = 6;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, buf, sizeof(ut) + 6
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Extended STAT reads back exact past timestamps AND authoritative VFS ctime_ns */
        memset(buf, 0, sizeof(buf));
        memcpy(buf, "alpha", 6);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_STAT);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d1_fd;
        req.path_length = 6;
        req.count = sizeof(struct micros_vfs_stat_info);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&info, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(info));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(info.atime_ns == UINT64_C(1000000123)
              && info.mtime_ns == UINT64_C(2000000456)
              && info.ctime_ns == UINT64_C(1700000000010000000)
              && info.nlink == 1U && info.blksize == 4096U);

        /* FUTIMENS updates only mtime to a FUTURE timestamp: ctime_ns must still equal VFS now */
        context->fixture.tty_ticks = 200000; /* 20 ms -> VFS now = 1700000000_020000000 */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
        req.descriptor = file_fd;
        req.open_flags = MICROS_VFS_UTIME_MTIME_SET;
        req.mtime_ns = UINT64_C(1900000030000000789);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Extended FSTAT reads back updated future mtime, preserved atime, and VFS now ctime */
        memset(buf, 0, sizeof(buf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
        req.descriptor = file_fd;
        req.count = sizeof(struct micros_vfs_stat_info);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(info)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&info, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(info));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(info.atime_ns == UINT64_C(1000000123)
              && info.mtime_ns == UINT64_C(1900000030000000789)
              && info.ctime_ns == UINT64_C(1700000000020000000));

        /* Non-owner (uid 1000) on root-owned 0666 file:
         * explicit -> PERM; partial NOW -> PERM; forging non-zero ts with NOW -> MALFORMED;
         * valid BOTH NOW with W_OK -> OK with authoritative VFS now; on 0644 -> ACCESS */
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "alpha", 0, 0666);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d1_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(sync_cred_ids(context, p1, 1000, 1000, 1000, 1000));

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
        req.descriptor = file_fd;
        req.open_flags = MICROS_VFS_UTIME_ATIME_SET;
        req.atime_ns = UINT64_C(1700000040000000000);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);

        /* Partial ATIME_NOW (mtime omitted) requires owner -> PERM */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
        req.descriptor = file_fd;
        req.open_flags = MICROS_VFS_UTIME_ATIME_NOW;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);

        /* Non-owner attempting to pass forged timestamp alongside ATIME_NOW|MTIME_NOW -> MALFORMED */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
        req.descriptor = file_fd;
        req.open_flags = MICROS_VFS_UTIME_ATIME_NOW | MICROS_VFS_UTIME_MTIME_NOW;
        req.atime_ns = UINT64_C(999999999999);
        req.mtime_ns = UINT64_C(999999999999);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);

        /* Valid BOTH NOW with zero client timestamps -> OK using VFS clock */
        context->fixture.tty_ticks = 300000; /* 30 ms -> VFS now = 1700000000_030000000 */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
        req.descriptor = file_fd;
        req.open_flags = MICROS_VFS_UTIME_ATIME_NOW | MICROS_VFS_UTIME_MTIME_NOW;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        memset(buf, 0, sizeof(buf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
        req.descriptor = file_fd;
        req.count = sizeof(struct micros_vfs_stat_info);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(info)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&info, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(info));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(info.atime_ns == UINT64_C(1700000000030000000)
              && info.mtime_ns == UINT64_C(1700000000030000000)
              && info.ctime_ns == UINT64_C(1700000000030000000));

        CHECK(sync_cred_ids(context, p1, 0, 0, 0, 0));
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "alpha", 0, 0644);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d1_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(sync_cred_ids(context, p1, 1000, 1000, 1000, 1000));

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
        req.descriptor = file_fd;
        req.open_flags = MICROS_VFS_UTIME_ATIME_NOW | MICROS_VFS_UTIME_MTIME_NOW;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

        /* both_omit succeeds without updating ctime even for non-owner without write permission */
        context->fixture.tty_ticks = 400000;
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
        req.descriptor = file_fd;
        req.open_flags = 0;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        memset(buf, 0, sizeof(buf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
        req.descriptor = file_fd;
        req.count = sizeof(struct micros_vfs_stat_info);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(info)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&info, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(info));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(info.ctime_ns == UINT64_C(1700000000030000000));
        CHECK(sync_cred_ids(context, p1, 0, 0, 0, 0));
    }

    /* 7. FCHDIR: succeeds on d1_fd (then relative "alpha" resolves!), fails on file_fd & bad fd */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHDIR);
    req.descriptor = file_fd;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    req.descriptor = 29;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR);
    req.descriptor = d1_fd;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "alpha", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 8. PIPE with O_NONBLOCK + CLOEXEC|CLOFORK and DUP2 with REJECT_SAME (dup3) */
    {
        uint32_t rfd, wfd;

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
        req.argument = MICROS_VFS_FD_CLOEXEC | MICROS_VFS_FD_CLOFORK;
        req.open_flags = MICROS_VFS_OPEN_NONBLOCK;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        rfd = act.descriptor;
        wfd = act.mode;

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
        req.descriptor = rfd;
        req.command = MICROS_VFS_FCNTL_GETFL;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && (act.descriptor & MICROS_VFS_OPEN_NONBLOCK) != 0);
        req.descriptor = wfd;
        req.command = MICROS_VFS_FCNTL_GETFD;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == (MICROS_VFS_FD_CLOEXEC | MICROS_VFS_FD_CLOFORK));

        /* dup3(rfd, rfd) -> MALFORMED (EINVAL); dup3(rfd, 25, CLOFORK) -> OK with CLOFORK */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
        req.flags = MICROS_VFS_DUP2_REJECT_SAME;
        req.descriptor = rfd;
        req.target_descriptor = rfd;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
        req.target_descriptor = 25;
        req.argument = MICROS_VFS_FD_CLOFORK;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == 25);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
        req.descriptor = 25;
        req.command = MICROS_VFS_FCNTL_GETFD;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == MICROS_VFS_FD_CLOFORK);

        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, 25, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, rfd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, wfd, MICROS_VFS_RESULT_OK));
    }

    /* 9. O_SEARCH / O_EXEC distinct access authority (non-root 0111 vs 0444, GETDENTS/READ EBADF,
     * F_GETFL round-trip, O_SEARCH dirfd & fchdir surviving chmod 0000) */
    {
        uint32_t xdir_fd;
        uint32_t rdir_fd;
        uint32_t xfile_fd;

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/xdir", 0, 0755);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/rdir", 0, 0755);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/xdir/execf",
            MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0111
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/xdir/readf",
            MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0444
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/xdir/execf", 0, 0111);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/xdir/readf", 0, 0444);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/xdir", 0, 0111);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/rdir", 0, 0444);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Switch to non-root uid 1000 */
        CHECK(sync_cred_ids(context, p1, 1000, 1000, 1000, 1000));
        /* 0111 dir: OPEN_READ -> ACCESS; OPEN_EXEC -> OK + F_GETFL == OPEN_EXEC */
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/xdir",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/xdir",
            MICROS_VFS_OPEN_EXEC | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        xdir_fd = act.descriptor;
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
        req.descriptor = xdir_fd;
        req.command = MICROS_VFS_FCNTL_GETFL;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == MICROS_VFS_OPEN_EXEC);
        /* GETDENTS on O_SEARCH dirfd must fail with ACCESS (not readable!) */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.descriptor = xdir_fd;
        req.count = MICROS_VFS_DIRECTORY_RECORD_SIZE;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf,
            MICROS_VFS_DIRECTORY_RECORD_SIZE
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

        /* 0444 dir: OPEN_EXEC -> ACCESS; OPEN_READ -> OK; FCHDIR on O_RDONLY 0444 dir -> ACCESS */
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/rdir",
            MICROS_VFS_OPEN_EXEC | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/rdir",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        rdir_fd = act.descriptor;
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHDIR);
        req.descriptor = rdir_fd;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

        /* Regular files under O_SEARCH xdir_fd: 0111 execf opens with O_EXEC, 0444 readf -> ACCESS */
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "readf", MICROS_VFS_OPEN_EXEC, 0
        );
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = xdir_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "execf", MICROS_VFS_OPEN_EXEC, 0
        );
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = xdir_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        xfile_fd = act.descriptor;
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
        req.descriptor = xfile_fd;
        req.count = 8;
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, 8
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

        /* Even after root chmods /xdir to 0000, O_SEARCH xdir_fd still resolves relative paths & fchdir */
        CHECK(sync_cred_ids(context, p1, 0, 0, 0, 0));
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/xdir", 0, 0000);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(sync_cred_ids(context, p1, 1000, 1000, 1000, 1000));
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "./readf", 0, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = xdir_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHDIR);
        req.descriptor = xdir_fd;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        /* Malformed OPEN_EXEC combinations rejected; /dev/console with OPEN_EXEC rejected */
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/dev/console", MICROS_VFS_OPEN_EXEC, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/rdir",
            MICROS_VFS_OPEN_EXEC | MICROS_VFS_OPEN_READ, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);

        CHECK(sync_cred_ids(context, p1, 0, 0, 0, 0));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHDIR);
        req.descriptor = d1_fd;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, xfile_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, xdir_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, rdir_fd, MICROS_VFS_RESULT_OK));
    }

    /* 10. Unlinked-while-open fstat must report st_nlink == 0 (not fallback 1) */
    {
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_UNLINK, "alpha", 0, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = d1_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        memset(buf, 0, sizeof(buf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
        req.descriptor = file_fd;
        req.count = sizeof(struct micros_vfs_stat_info);
        req.grant = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(info)
        );
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&info, vfs_test_fixture_application_bytes(&context->fixture, req.grant), sizeof(info));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
        CHECK(info.nlink == 0U);
    }

    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, file_fd, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, d1_fd, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, d2_fd, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool issue8_ofd_clofork_getdents_fexec_test(struct vfs_core_test_context *context)
{
    micros_endpoint_t p1;
    micros_endpoint_t p2;
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;

    CHECK(vfs_core_test_initialize_full(context));
    p1 = context->application_endpoint;
    p2 = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 23U;

    /* 1. OFD record locks: same-process two-open conflict, dup sharing, fork inheritance,
     *    l_pid == -1 on GETLK, interaction with process locks, and release-on-last-OFD-close wakeup. */
    {
        uint32_t fd1;
        uint32_t fd2;
        uint32_t fd1_dup;

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/ofdlk",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd1 = act.descriptor;
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/ofdlk",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd2 = act.descriptor;

        /* fd1 sets OFD WRLCK [0, 19] */
        req = flock_request(p1, 6001, fd1, MICROS_VFS_FLOCK_OFD_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 20);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

        /* Same process on fd2 (distinct OFD!) conflicts with fd1's OFD lock; GETLK reports l_pid == -1 */
        req = flock_request(p1, 6002, fd2, MICROS_VFS_FLOCK_OFD_GETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 5, 10);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == MICROS_VFS_LOCK_WR && act.position == 0 && act.transferred_count == 20
              && act.uid == UINT32_MAX && act.gid == UINT32_MAX);
        req = flock_request(p1, 6003, fd2, MICROS_VFS_FLOCK_OFD_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 5, 10);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_AGAIN);
        /* Process-associated F_GETLK / F_SETLK on same process ALSO conflicts with OFD lock! */
        req = flock_request(p1, 6004, fd2, MICROS_VFS_FLOCK_GETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 10);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == MICROS_VFS_LOCK_WR && act.uid == UINT32_MAX && act.gid == UINT32_MAX);
        req = flock_request(p1, 6005, fd2, MICROS_VFS_FLOCK_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 10);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_AGAIN);

        /* dup(fd1) shares the same OFD: no conflict, and closing fd1 preserves the OFD lock! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
        req.source = p1;
        req.reply_token = 6006;
        req.descriptor = fd1;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd1_dup = act.descriptor;
        req = flock_request(p1, 6007, fd1_dup, MICROS_VFS_FLOCK_OFD_GETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 20);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == MICROS_VFS_LOCK_UN);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd1, MICROS_VFS_RESULT_OK));
        req = flock_request(p1, 6008, fd2, MICROS_VFS_FLOCK_OFD_SETLK, MICROS_VFS_LOCK_RD, MICROS_VFS_SEEK_SET, 0, 20);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_AGAIN);

        /* Fork p2: p2 inherits fd1_dup (same OFD) and fd2 (second OFD).
         * Closing p1's fd1_dup still keeps the OFD lock alive via p2's fd1_dup! */
        CHECK(fork_test_process(context, p1, p2, 20, 6009));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd1_dup, MICROS_VFS_RESULT_OK));
        req = flock_request(p1, 6010, fd2, MICROS_VFS_FLOCK_OFD_SETLK, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 10);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_AGAIN);

        /* Park p1 in OFD_SETLKW on fd2; closing p2's fd1_dup drops OFD refcount to 0 -> wakes p1! */
        req = flock_request(p1, 6011, fd2, MICROS_VFS_FLOCK_OFD_SETLKW, MICROS_VFS_LOCK_WR, MICROS_VFS_SEEK_SET, 0, 10);
        CHECK(dispatch(context, &req, &act) && !act.active);
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
        context->fixture.async_reply_count = 0;
        CHECK(fd_call(context, p2, MICROS_VFS_MESSAGE_CLOSE, fd1_dup, MICROS_VFS_RESULT_OK));
        CHECK(context->fixture.async_reply_count == 1
              && context->fixture.async_replies[0].reply_token == 6011
              && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);

        CHECK(exit_process(context, p2));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd2, MICROS_VFS_RESULT_OK));
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    }

    /* 2. AF_UNIX SCM_RIGHTS MSG_CMSG_CLOFORK (+ MSG_CMSG_CLOEXEC independence) */
    {
        uint32_t sp0;
        uint32_t sp1;
        uint32_t sent_fd;
        uint32_t recv_fd;
        struct micros_vfs_socket_wire w;
        uint8_t page[MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 8];
        micros_grant_t g;

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SOCKET);
        req.source = p1;
        req.reply_token = 6020;
        req.descriptor = MICROS_VFS_AF_UNIX;
        req.command = MICROS_VFS_SOCKET_PAIR;
        req.argument = MICROS_VFS_SOCK_STREAM;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        sp0 = act.descriptor;
        sp1 = act.mode;

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/ofdlk", MICROS_VFS_OPEN_READ, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        sent_fd = act.descriptor;

        memset(&w, 0, sizeof(w));
        w.data_len = 1;
        w.fd_count = 1;
        w.fds[0] = (int32_t)sent_fd;
        memset(page, 0, sizeof(page));
        memcpy(page, &w, sizeof(w));
        page[MICROS_VFS_SOCKET_WIRE_HEADER_SIZE] = 'X';
        g = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, page, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 1U
        );
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SOCKET);
        req.source = p1;
        req.reply_token = 6021;
        req.descriptor = sp0;
        req.command = MICROS_VFS_SOCKET_SEND;
        req.grant = g;
        req.count = MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 1U;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        memset(page, 0, sizeof(page));
        g = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, page, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 4U
        );
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SOCKET);
        req.source = p1;
        req.reply_token = 6022;
        req.descriptor = sp1;
        req.command = MICROS_VFS_SOCKET_RECV;
        req.argument = MICROS_VFS_MSG_CMSG_CLOFORK | (1U << 16);
        req.grant = g;
        req.count = MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 4U;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&w, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(w));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        CHECK(w.fd_count == 1U && w.fds[0] >= 0);
        recv_fd = (uint32_t)w.fds[0];

        /* Received fd must have FD_CLOFORK set and FD_CLOEXEC clear */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCNTL);
        req.source = p1;
        req.reply_token = 6023;
        req.descriptor = recv_fd;
        req.command = MICROS_VFS_FCNTL_GETFD;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == MICROS_VFS_FD_CLOFORK);

        /* Fork p2: recv_fd is closed in p2 because of FD_CLOFORK! */
        CHECK(fork_test_process(context, p1, p2, 21, 6024));
        CHECK(fd_call(context, p2, MICROS_VFS_MESSAGE_CLOSE, recv_fd, MICROS_VFS_RESULT_DESCRIPTOR));
        CHECK(exit_process(context, p2));

        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, recv_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, sent_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, sp0, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, sp1, MICROS_VFS_RESULT_OK));
    }

    /* 3. MICROS_VFS_GETDENTS_POSIX: packed posix_dent, real d_ino, small-buffer RANGE without cursor loss */
    {
        uint32_t dfd;
        uint64_t dir_ino;
        uint64_t file_ino;
        uint8_t dbuf[512];
        micros_grant_t g;

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/pdir", 0, 0755);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/pdir", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        dir_ino = act.position;

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/pdir/alpha_file",
            MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/pdir/alpha_file", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        file_ino = act.position;

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/pdir",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        dfd = act.descriptor;

        /* count == 0 when NOT at EOF -> RANGE without advancing cursor */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.source = p1;
        req.reply_token = 6030;
        req.flags = MICROS_VFS_GETDENTS_POSIX;
        req.descriptor = dfd;
        req.count = 0;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);

        /* count == 16 gets "." (reclen 16, d_type == 4, d_ino == dir_ino) */
        memset(dbuf, 0, sizeof(dbuf));
        g = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, dbuf, 16
        );
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.source = p1;
        req.reply_token = 6031;
        req.flags = MICROS_VFS_GETDENTS_POSIX;
        req.descriptor = dfd;
        req.grant = g;
        req.count = 16;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == MICROS_VFS_GETDENTS_POSIX && act.transferred_count == 16);
        memcpy(dbuf, vfs_test_fixture_application_bytes(&context->fixture, g), 16);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        {
            uint64_t got_ino;
            uint16_t got_reclen;

            memcpy(&got_ino, dbuf, 8);
            memcpy(&got_reclen, dbuf + 8, 2);
            CHECK(got_ino == dir_ino && got_reclen == 16U && dbuf[10] == 4U
                  && strcmp((const char *)(dbuf + 11), ".") == 0);
        }

        /* Next is ".." (16 bytes), then "alpha_file" (11+11=22 -> 24 bytes): count=16 gets "..",
         * next count=16 fails RANGE without losing "alpha_file"! */
        g = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, dbuf, 16
        );
        req.reply_token = 6032;
        req.grant = g;
        req.count = 16;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == 16);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

        g = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, dbuf, 16
        );
        req.reply_token = 6033;
        req.grant = g;
        req.count = 16;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);

        /* Now read with 256 bytes -> gets "alpha_file" with exact file_ino and DT_REG (8)! */
        g = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, dbuf, 256
        );
        req.reply_token = 6034;
        req.grant = g;
        req.count = 256;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == MICROS_VFS_GETDENTS_POSIX && act.transferred_count == 24);
        memcpy(dbuf, vfs_test_fixture_application_bytes(&context->fixture, g), 24);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        {
            uint64_t got_ino;
            uint16_t got_reclen;

            memcpy(&got_ino, dbuf, 8);
            memcpy(&got_reclen, dbuf + 8, 2);
            CHECK(got_ino == file_ino && got_reclen == 24U && dbuf[10] == 8U
                  && strcmp((const char *)(dbuf + 11), "alpha_file") == 0);
        }

        /* At EOF, count == 0 succeeds returning 0! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.source = p1;
        req.reply_token = 6035;
        req.flags = MICROS_VFS_GETDENTS_POSIX;
        req.descriptor = dfd;
        req.count = 0;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == MICROS_VFS_GETDENTS_POSIX && act.transferred_count == 0);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, dfd, MICROS_VFS_RESULT_OK));
    }

    /* 4. MICROS_VFS_PREPARE_IMAGE_BY_FD (for fexecve): O_EXEC, unlinked fd, O_WRONLY -> DESCRIPTOR, non-exec -> ACCESS */
    {
        uint32_t exec_fd;
        uint32_t wo_fd;
        uint32_t noexec_fd;
        uint8_t sreq[MICROS_SPAWN_REQUEST_SIZE_MAX];
        size_t sreq_size = 0;
        const char *const argv[1] = {"fexecve"};
        micros_grant_t g;
        struct micros_vfs_control_request ctrl;
        struct micros_vfs_control_result_action cact;

        CHECK(micros_spawn_request_build(
            sreq, sizeof(sreq), "/fexecve", argv, 1, NULL, 0, NULL, 0, &sreq_size
        ) == MICROS_SPAWN_REQUEST_BUILD_OK);

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/fexec_bin",
            MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0755
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        wo_fd = act.descriptor;
        req = transfer(context, p1, wo_fd, 6040, (const uint8_t *)"ELFDATA", 7);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/fexec_bin", 0, 0755);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/fexec_bin", MICROS_VFS_OPEN_EXEC, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        exec_fd = act.descriptor;

        /* Revoke execute bits AFTER open(O_EXEC): POSIX fexecve on O_EXEC fd must still succeed! */
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHMOD, "/fexec_bin", 0, 0644);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/ofdlk", MICROS_VFS_OPEN_READ, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        noexec_fd = act.descriptor;

        /* Unlink /fexec_bin before fexecve: open exec_fd still succeeds! */
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_UNLINK, "/fexec_bin", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        g = vfs_test_fixture_add_application_grant(
            &context->fixture, context->state.pm_endpoint, MICROS_GRANT_PERMISSION_READ, sreq, sreq_size
        );
        ctrl = (struct micros_vfs_control_request){
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_PREPARE_IMAGE,
            .source = context->state.pm_endpoint,
            .reply_token = 6041,
            .lifecycle_token = 9001,
            .semantic_pid = 1,
            .parent_endpoint = p1,
            .request_grant = g,
            .request_size = (uint32_t)sreq_size,
            .extra = MICROS_VFS_PREPARE_IMAGE_BY_FD | 28U,
        };
        /* Invalid fd -> DESCRIPTOR */
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_DESCRIPTOR);
        /* O_WRONLY console fd 1 -> DESCRIPTOR (EBADF before non-RAMFS EACCES) */
        ctrl.reply_token = 6046;
        ctrl.extra = MICROS_VFS_PREPARE_IMAGE_BY_FD | 1U;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_DESCRIPTOR);
        /* O_WRONLY regular fd -> DESCRIPTOR */
        ctrl.reply_token = 6042;
        ctrl.extra = MICROS_VFS_PREPARE_IMAGE_BY_FD | wo_fd;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_DESCRIPTOR);
        /* Non-executable 0644 O_RDONLY fd -> ACCESS */
        ctrl.reply_token = 6043;
        ctrl.extra = MICROS_VFS_PREPARE_IMAGE_BY_FD | noexec_fd;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_ACCESS);
        /* Valid unlinked, chmod-0644 O_EXEC fd -> OK with exact bytes, followed by RELEASE_IMAGE! */
        ctrl.reply_token = 6044;
        ctrl.extra = MICROS_VFS_PREPARE_IMAGE_BY_FD | exec_fd;
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
              == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK
              && cact.executable_size == 7U
              && memcmp(context->state.spawn_executable_bytes, "ELFDATA", 7) == 0);
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

        {
            struct micros_vfs_control_request rel = {
                .version = MICROS_VFS_PROTOCOL_VERSION,
                .command = MICROS_VFS_CONTROL_RELEASE_IMAGE,
                .source = context->state.pm_endpoint,
                .reply_token = 6045,
                .lifecycle_token = 9001,
                .image_token = cact.image_token,
            };
            CHECK(micros_vfs_handle_control(&context->state, &rel, &context->fixture.io, &cact)
                  == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
        }
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, exec_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, wo_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, noexec_fd, MICROS_VFS_RESULT_OK));
    }
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool virtual_read_all(
    struct vfs_core_test_context *context,
    micros_endpoint_t ep,
    uint32_t fd,
    char *out,
    size_t cap,
    size_t *len_out
)
{
    uint8_t buf[512];
    size_t total = 0;

    for (uint64_t tok = 7100;; ++tok) {
        size_t ask = cap - 1U - total;
        if (ask == 0) break;
        if (ask > sizeof(buf)) ask = sizeof(buf);
        micros_grant_t g = vfs_test_fixture_add_application_grant(
            &context->fixture, ep, MICROS_GRANT_PERMISSION_WRITE, buf, ask
        );
        struct micros_vfs_request req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
        struct micros_vfs_result_action act;

        req.source = ep;
        req.reply_token = tok;
        req.descriptor = fd;
        req.grant = g;
        req.count = (uint32_t)ask;
        if (!dispatch(context, &req, &act) || act.result != MICROS_VFS_RESULT_OK) {
            (void)vfs_test_fixture_revoke_application_grant(&context->fixture, g);
            return false;
        }
        if (act.transferred_count > 0) {
            memcpy(out + total, vfs_test_fixture_application_bytes(&context->fixture, g),
                   (size_t)act.transferred_count);
            total += (size_t)act.transferred_count;
        }
        if (!vfs_test_fixture_revoke_application_grant(&context->fixture, g)) {
            return false;
        }
        if (act.transferred_count == 0) {
            break;
        }
    }
    out[total] = '\0';
    *len_out = total;
    return true;
}

static uint64_t mock_cp_samples = 9U;
static bool mock_cp_partial_only = false;
static bool mock_cp_with_services = false;

static bool mock_query_net_info_enabled;
static bool mock_query_net_info_full_v6;

static bool mock_query_net_info(
    void *context,
    struct micros_net_info_snapshot *out
)
{
    (void)context;
    if (!mock_query_net_info_enabled || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    out->flags = MICROS_NET_SNAP_FLAG_LINK_UP | MICROS_NET_SNAP_FLAG_DHCP_BOUND;
    out->mtu = 1500U;
    out->ipv4_be = UINT32_C(0x1002000a);     /* 10.0.2.16 */
    out->netmask_be = UINT32_C(0x00ffffff);  /* 255.255.255.0 */
    out->gateway_v4_be = UINT32_C(0x0202000a); /* 10.0.2.2 */
    out->dns_v4_be = UINT32_C(0x0302000a);   /* 10.0.2.3 */
    out->mac[0] = 0x52; out->mac[1] = 0x54; out->mac[2] = 0x00;
    out->mac[3] = 0x12; out->mac[4] = 0x34; out->mac[5] = 0x56;
    out->ipv6_prefix_len = 64U;
    out->ipv6_global[0] = 0xfd; out->ipv6_global[15] = 0x15;
    out->ipv6_ll[0] = 0xfe; out->ipv6_ll[1] = 0x80; out->ipv6_ll[15] = 0x56;
    out->rx_packets = 11U; out->rx_bytes = 2200U; out->rx_drops = 1U;
    out->tx_packets = 9U; out->tx_bytes = 1800U;
    out->lo_rx_packets = 4U; out->lo_rx_bytes = 400U;
    out->lo_tx_packets = 4U; out->lo_tx_bytes = 400U;
    if (mock_query_net_info_full_v6) {
        out->socket_count = MICROS_NET_SOCKET_CAPACITY;
        for (uint8_t i = 0U; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
            struct micros_net_socket_info *si = &out->sockets[i];

            si->domain = MICROS_VFS_AF_INET6;
            si->sock_type = MICROS_VFS_SOCK_STREAM;
            si->protocol = MICROS_VFS_IPPROTO_TCP;
            si->tcp_state = MICROS_TCP_ESTABLISHED;
            si->local_port = (uint16_t)(40000U + i);
            si->peer_port = (uint16_t)(50000U + i);
            memset(si->local_ip, 0xab, 16U);
            memset(si->peer_ip, 0xcd, 16U);
            si->rx_queue = 65535U;
            si->tx_queue = 65535U;
            si->flags = MICROS_NET_SOCK_INFO_BOUND | MICROS_NET_SOCK_INFO_CONNECTED;
        }
        return true;
    }
    out->socket_count = 3U;
    out->sockets[0] = (struct micros_net_socket_info){
        .domain = MICROS_VFS_AF_INET,
        .sock_type = MICROS_VFS_SOCK_STREAM,
        .protocol = MICROS_VFS_IPPROTO_TCP,
        .tcp_state = MICROS_TCP_LISTEN,
        .local_port = 8080U,
        .flags = MICROS_NET_SOCK_INFO_BOUND | MICROS_NET_SOCK_INFO_LISTENING,
    };
    out->sockets[1] = (struct micros_net_socket_info){
        .domain = MICROS_VFS_AF_INET6,
        .sock_type = MICROS_VFS_SOCK_STREAM,
        .protocol = MICROS_VFS_IPPROTO_TCP,
        .tcp_state = MICROS_TCP_ESTABLISHED,
        .local_port = 2323U,
        .peer_port = 51000U,
        .local_ip = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
        .peer_ip = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
        .rx_queue = 12U,
        .flags = MICROS_NET_SOCK_INFO_BOUND | MICROS_NET_SOCK_INFO_CONNECTED,
    };
    out->sockets[2] = (struct micros_net_socket_info){
        .domain = MICROS_VFS_AF_INET,
        .sock_type = MICROS_VFS_SOCK_DGRAM,
        .protocol = MICROS_VFS_IPPROTO_UDP,
        .local_port = 5353U,
        .local_ip = {127, 0, 0, 1},
        .flags = MICROS_NET_SOCK_INFO_BOUND,
    };
    out->arp_count = 1U;
    out->arp[0] = (struct micros_net_arp_info){
        .ipv4_be = UINT32_C(0x0202000a), /* 10.0.2.2 */
        .mac = {0x52, 0x54, 0x00, 0xaa, 0xbb, 0x01},
        .flags = MICROS_NET_ARP_FLAG_COMPLETE,
    };
    return true;
}

static bool mock_query_control_plane(
    void *ctx,
    struct micros_vfs_control_plane_status *out
)
{
    static const struct micros_rs_service_info mock_svcs[2] = {
        {
            .version = MICROS_RS_SERVICE_INFO_VERSION,
            .size = MICROS_RS_SERVICE_INFO_SIZE,
            .endpoint = UINT32_C(0x00002010),
            .instance_id = 2U,
            .state = MICROS_RS_STATE_RUNNING,
            .restart_count = 1U,
            .max_restarts = 3U,
            .label_length = 3U,
            .label = "web",
        },
        {
            .version = MICROS_RS_SERVICE_INFO_VERSION,
            .size = MICROS_RS_SERVICE_INFO_SIZE,
            .endpoint = 0U,
            .instance_id = 4U,
            .state = MICROS_RS_STATE_FAILED,
            .restart_count = 3U,
            .max_restarts = 2U,
            .label_length = 7U,
            .label = "crasher",
        },
    };
    (void)ctx;
    out->ds_online = true;
    if (mock_cp_partial_only) {
        return true;
    }
    out->sched_online = true;
    out->rs_online = true;
    out->sched_endpoint = UINT32_C(0x00001009);
    out->rs_endpoint = UINT32_C(0x0000100a);
    out->sched_load_samples = mock_cp_samples;
    out->sched_load_runnable = 2U;
    out->rs_managed_count = mock_cp_with_services ? 2U : 3U;
    if (mock_cp_with_services) {
        out->rs_services = mock_svcs;
        out->rs_service_count = 2U;
    }
    mock_cp_samples = 1000U; /* Grow formatted length across calls to verify EOF stability. */
    return true;
}

static bool virtual_dev_and_procfs_test(struct vfs_core_test_context *context)
{
    micros_endpoint_t p1;
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    uint32_t fd;
    uint8_t buf[512];
    char text[512];
    size_t text_len = 0;
    micros_grant_t g;

    CHECK(vfs_core_test_initialize_full(context));
    p1 = context->application_endpoint;
    context->state.processes[p1 & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)].semantic_pid = 42;
    context->fixture.tty_ticks = UINT64_C(123450000); /* 12.34 s */

    /* 1. /dev/null: O_WRONLY|O_CREAT|O_TRUNC shell redirection, write sink, read EOF, lseek 0, fstat, poll */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/null",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC, 0666
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_VFS_MODE_CHAR | 0666U));
    fd = act.descriptor;
    CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    memset(buf, 'X', 128);
    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_READ, buf, 128);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    req.descriptor = fd;
    req.grant = g;
    req.count = 128;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 128U);

    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, 32);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
    req.descriptor = fd;
    req.grant = g;
    req.count = 32;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 0U);

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    req.descriptor = fd;
    req.command = MICROS_VFS_SEEK_SET;
    req.seek_offset = 100;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 0U);

    req = poll_request(p1, 7190, UINT32_C(1) << fd, UINT32_C(1) << fd, UINT32_C(1) << fd, 0);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && (act.position & (UINT64_C(1) << fd)) != 0
          && ((act.position >> 32) & (UINT64_C(1) << fd)) != 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* /dev/null edge rejections: O_EXCL -> EXISTS, trailing slash -> NOT_DIRECTORY */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/null",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE, 0666
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_EXISTS);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/dev/null/", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);

    /* 2. /dev/zero: reads 300 zero bytes (> 256 chunk boundary), discards writes */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/zero", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    memset(buf, 0xaa, 300);
    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, 300);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
    req.descriptor = fd;
    req.grant = g;
    req.count = 300;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 300U);
    memcpy(buf, vfs_test_fixture_application_bytes(&context->fixture, g), 300);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
    for (size_t i = 0; i < 300; ++i) CHECK(buf[i] == 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 3. /dev/full: reads zeros, writes fail with NO_SPACE */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/full", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_READ, buf, 16);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    req.descriptor = fd;
    req.grant = g;
    req.count = 16;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NO_SPACE);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 4. /dev/urandom: write stirs entropy, consecutive reads produce distinct non-zero bytes */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev/urandom", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    memcpy(buf, "seed-entropy-bytes", 18);
    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_READ, buf, 18);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    req.descriptor = fd;
    req.grant = g;
    req.count = 18;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 18U);
    {
        uint8_t r1[32], r2[32];
        bool any_nz = false;

        g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, r1, 32);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
        req.descriptor = fd;
        req.grant = g;
        req.count = 32;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 32U);
        memcpy(r1, vfs_test_fixture_application_bytes(&context->fixture, g), 32);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

        g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, r2, 32);
        req.grant = g;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 32U);
        memcpy(r2, vfs_test_fixture_application_bytes(&context->fixture, g), 32);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

        /* ChaCha20 CSPRNG multi-block (>256B) read + fast-key-erasure state advancement */
        uint32_t key_before[8];
        uint8_t big_rnd[320];

        memcpy(key_before, context->state.csprng_key, sizeof(key_before));
        g = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, big_rnd, sizeof(big_rnd)
        );
        req.grant = g;
        req.count = sizeof(big_rnd);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == sizeof(big_rnd));
        memcpy(big_rnd, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(big_rnd));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        CHECK(memcmp(big_rnd, big_rnd + 256, 64) != 0);
        CHECK(context->state.csprng_seeded && context->state.csprng_counter >= 3U);
        CHECK(memcmp(key_before, context->state.csprng_key, sizeof(key_before)) != 0);
        for (size_t i = 0; i < 32; ++i) any_nz |= (r1[i] != 0);
        CHECK(any_nz && memcmp(r1, r2, 32) != 0);
    }
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 5. /dev directory listing via POSIX getdents + rewind */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf));
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
    req.flags = MICROS_VFS_GETDENTS_POSIX;
    req.descriptor = fd;
    req.grant = g;
    req.count = sizeof(buf);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == MICROS_VFS_GETDENTS_POSIX && act.transferred_count > 0);
    memcpy(buf, vfs_test_fixture_application_bytes(&context->fixture, g), (size_t)act.transferred_count);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
    {
        bool saw_null = false, saw_urandom = false, saw_pts = false;
        size_t off = 0;
        while (off < (size_t)act.transferred_count) {
            uint16_t reclen;
            memcpy(&reclen, buf + off + 8, 2);
            const char *nm = (const char *)(buf + off + 11);
            if (strcmp(nm, "null") == 0) saw_null = true;
            if (strcmp(nm, "urandom") == 0) saw_urandom = true;
            if (strcmp(nm, "pts") == 0) saw_pts = true;
            off += reclen;
        }
        CHECK(saw_null && saw_urandom && saw_pts);
    }
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 6. /proc files: version, mounts, uptime, cpuinfo, meminfo, /proc/self symlink + /proc/self/status */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/version", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "micros 0.1.0 riscv64") != NULL);
    /* Seek back to 0 and re-read */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    req.descriptor = fd;
    req.command = MICROS_VFS_SEEK_SET;
    req.seek_offset = 0;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 0);
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "micros 0.1.0 riscv64") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* Read-only rejections on /proc */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/version", MICROS_VFS_OPEN_WRITE, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/proc/newfile", MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_UNLINK, "/proc/version", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/mounts", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "ramfs / ramfs") != NULL && strstr(text, "devfs /dev") != NULL && strstr(text, "proc /proc") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/uptime", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strcmp(text, "12.34 0.00\n") == 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/meminfo", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "VfsVnodesTotal:\t512\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* /proc/services: offline when callback absent, partial-online, live telemetry + EOF/lseek + read-only checks */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/services", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strcmp(text, "ds offline\nsched offline\nrs offline\n") == 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    context->fixture.io.query_control_plane = mock_query_control_plane;
    mock_cp_partial_only = true;
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/services", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strcmp(text, "ds online\nsched offline\nrs offline\n") == 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    mock_cp_partial_only = false;
    mock_cp_samples = 9U;
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/services", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    /* virtual_read_all reads full snapshot (load_samples=9), then verifies EOF=0 even though mock bumps to 1000 */
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strcmp(text,
                 "ds online\n"
                 "sched online endpoint=0x00001009 load_samples=9 load_runnable=2\n"
                 "rs online endpoint=0x0000100a managed=3\n") == 0);
    /* lseek(0, SEEK_SET) clears EOF and exposes updated telemetry */
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    req.descriptor = fd;
    req.command = MICROS_VFS_SEEK_SET;
    req.seek_offset = 0;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.position == 0);
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "load_samples=1000 ") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* Per-service managed lines in /proc/services */
    mock_cp_with_services = true;
    mock_cp_samples = 42U;
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/services", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "rs online endpoint=0x0000100a managed=2\n") != NULL);
    CHECK(strstr(text, "service web state=running endpoint=0x00002010 instance=2 restarts=1/3\n") != NULL);
    CHECK(strstr(text, "service crasher state=failed endpoint=0x00000000 instance=4 restarts=3/2\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    mock_cp_with_services = false;

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/services", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0444U) && act.transferred_count > 0);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/services", MICROS_VFS_OPEN_WRITE, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/proc/services", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_TRUNC, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_UNLINK, "/proc/services", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    context->fixture.io.query_control_plane = NULL;

    /* /proc/net directory + /proc/net/{dev,tcp,udp} telemetry and read-only enforcement */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/net", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_DIRECTORY | 0555U));
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/dev", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "lo UP 65536 ") != NULL && strstr(text, "eth0 ") == NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    context->fixture.io.query_net_info = mock_query_net_info;
    mock_query_net_info_enabled = true;
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/dev", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "eth0 UP 1500 52:54:00:12:34:56 10.0.2.16 255.255.255.0 10.0.2.2 10.0.2.3 fd00::15/64 fe80::56/64 11 2200 1 9 1800\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/tcp", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "tcp 0.0.0.0:8080 0.0.0.0:0 LISTEN 0 0\n") != NULL);
    CHECK(strstr(text, "tcp6 [::1]:2323 [::1]:51000 ESTABLISHED 12 0\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/udp", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "udp 127.0.0.1:5353 0.0.0.0:0 UNCONN 0 0\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/arp", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "10.0.2.2 0x1 0x2 52:54:00:aa:bb:01 * eth0\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/route", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "eth0 0.0.0.0 10.0.2.2 0003 0 0 100 0.0.0.0 1500 0 0\n") != NULL);
    CHECK(strstr(text, "eth0 10.0.2.0 0.0.0.0 0001 0 0 0 255.255.255.0 1500 0 0\n") != NULL);
    CHECK(strstr(text, "lo 127.0.0.0 0.0.0.0 0001 0 0 0 255.0.0.0 65536 0 0\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/arp", MICROS_VFS_OPEN_WRITE, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/route", MICROS_VFS_OPEN_WRITE, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/tcp", MICROS_VFS_OPEN_WRITE, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);

    /* 24 worst-case IPv6 sockets fit completely in /proc/net/tcp without mid-line truncation */
    {
        char big_text[4096];
        size_t big_len = 0U;

        mock_query_net_info_full_v6 = true;
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/net/tcp", MICROS_VFS_OPEN_READ, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        CHECK(virtual_read_all(context, p1, fd, big_text, sizeof(big_text), &big_len));
        CHECK(big_len > 2500U && big_text[big_len - 1U] == '\n');
        size_t lines = 0U;
        for (size_t k = 0U; k < big_len; ++k) {
            if (big_text[k] == '\n') ++lines;
        }
        CHECK(lines == 1U + MICROS_NET_SOCKET_CAPACITY);
        CHECK(strstr(big_text, ":40023 [cdcd:cdcd:cdcd:cdcd:cdcd:cdcd:cdcd:cdcd]:50023 ESTABLISHED 65535 65535\n") != NULL);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
        mock_query_net_info_full_v6 = false;
    }

    /* /proc/net getdents + openat(proc_net_fd, "dev") and "../version" traversal */
    {
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/proc/net", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        uint32_t pnet_fd = act.descriptor;
        micros_grant_t dg = vfs_test_fixture_add_application_grant(
            &context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf)
        );
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.flags = MICROS_VFS_GETDENTS_POSIX;
        req.descriptor = pnet_fd;
        req.grant = dg;
        req.count = sizeof(buf);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == MICROS_VFS_GETDENTS_POSIX && act.transferred_count > 0);
        memcpy(buf, vfs_test_fixture_application_bytes(&context->fixture, dg), (size_t)act.transferred_count);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, dg));
        bool saw_arp = false, saw_dev = false, saw_route = false, saw_tcp = false, saw_udp = false;
        size_t off = 0U;
        while (off < (size_t)act.transferred_count) {
            uint16_t reclen;
            memcpy(&reclen, buf + off + 8, 2);
            const char *nm = (const char *)(buf + off + 11);
            if (strcmp(nm, "arp") == 0) saw_arp = true;
            if (strcmp(nm, "dev") == 0) saw_dev = true;
            if (strcmp(nm, "route") == 0) saw_route = true;
            if (strcmp(nm, "tcp") == 0) saw_tcp = true;
            if (strcmp(nm, "udp") == 0) saw_udp = true;
            off += reclen;
        }
        CHECK(saw_arp && saw_dev && saw_route && saw_tcp && saw_udp);

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "dev", MICROS_VFS_OPEN_READ, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = pnet_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "../version", 0, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = pnet_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0444U));

        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pnet_fd, MICROS_VFS_RESULT_OK));
    }

    mock_query_net_info_enabled = false;
    context->fixture.io.query_net_info = NULL;

    /* /proc/self: lstat -> symlink (and protocol wire-valid!), readlink -> "42", O_NOFOLLOW -> LOOP */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/self", 0, 0);
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_VFS_MODE_SYMLINK | 0777U)
          && micros_vfs_success_fields_are_valid(
              MICROS_VFS_MESSAGE_STAT, act.descriptor, act.mode, act.transferred_count, act.position));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/dev/null", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_VFS_MODE_CHAR | 0666U)
          && micros_vfs_success_fields_are_valid(
              MICROS_VFS_MESSAGE_STAT, act.descriptor, act.mode, act.transferred_count, act.position));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/version", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0444U)
          && micros_vfs_success_fields_are_valid(
              MICROS_VFS_MESSAGE_STAT, act.descriptor, act.mode, act.transferred_count, act.position));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == (MICROS_RAMFS_MODE_DIRECTORY | 0555U)
          && micros_vfs_success_fields_are_valid(
              MICROS_VFS_MESSAGE_STAT, act.descriptor, act.mode, act.transferred_count, act.position));

    req = readlink_request(context, p1, 7201, "/proc/self", 32);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 2U
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "42", 2) == 0);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));

    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/proc/self", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NOFOLLOW, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_LOOP);

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/self/status", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "Pid:\t42\n") != NULL && strstr(text, "OpenFds:\t4\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/42/status", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "Pid:\t42\n") != NULL);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* /proc directory listing contains version, mounts, self, and live PID "42" */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/proc", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf));
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
    req.flags = MICROS_VFS_GETDENTS_POSIX;
    req.descriptor = fd;
    req.grant = g;
    req.count = sizeof(buf);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.mode == MICROS_VFS_GETDENTS_POSIX && act.transferred_count > 0);
    memcpy(buf, vfs_test_fixture_application_bytes(&context->fixture, g), (size_t)act.transferred_count);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
    {
        bool saw_ver = false, saw_self = false, saw_svc = false, saw_pid42 = false;
        size_t off = 0;
        while (off < (size_t)act.transferred_count) {
            uint16_t reclen;
            memcpy(&reclen, buf + off + 8, 2);
            const char *nm = (const char *)(buf + off + 11);
            if (strcmp(nm, "version") == 0) saw_ver = true;
            if (strcmp(nm, "self") == 0) saw_self = true;
            if (strcmp(nm, "services") == 0) saw_svc = true;
            if (strcmp(nm, "42") == 0) saw_pid42 = true;
            off += reclen;
        }
        CHECK(saw_ver && saw_self && saw_svc && saw_pid42);
    }
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* /proc/999999 -> NOT_FOUND; access checks */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/999999", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 7202, "/dev/null");
    req.mode = MICROS_VFS_R_OK | MICROS_VFS_W_OK;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = path_request(context, p1, MICROS_VFS_MESSAGE_ACCESS, 7203, "/proc/version");
    req.mode = MICROS_VFS_W_OK;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

    /* 7. Regression tests for Pass 1 independent review findings:
     *    (a) Generation-safe /proc/<pid>/status across process exit + same-slot reuse */
    {
        enum micros_vfs_trusted_result att = MICROS_VFS_TRUSTED_BUSY;
        uint32_t slot2 = 24U;
        micros_endpoint_t ep_old = (UINT32_C(2) << MICROS_ENDPOINT_SLOT_BITS) | slot2;
        micros_endpoint_t ep_new = (UINT32_C(3) << MICROS_ENDPOINT_SLOT_BITS) | slot2;
        uint32_t st_fd;

        CHECK(micros_vfs_attach_console(&context->state, ep_old, 0, &att) == MICROS_VFS_CORE_OK
              && att == MICROS_VFS_TRUSTED_OK);
        context->state.processes[slot2].semantic_pid = 99;
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/99/status", MICROS_VFS_OPEN_READ, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        st_fd = act.descriptor;
        CHECK(virtual_read_all(context, p1, st_fd, text, sizeof(text), &text_len));
        CHECK(strstr(text, "Pid:\t99\n") != NULL);

        /* Detach old process and spawn a new process into the EXACT same slot with new generation! */
        CHECK(micros_vfs_detach(&context->state, ep_old, &context->fixture.io, &att) == MICROS_VFS_CORE_OK
              && att == MICROS_VFS_TRUSTED_OK);
        CHECK(micros_vfs_attach_console(&context->state, ep_new, 0, &att) == MICROS_VFS_CORE_OK
              && att == MICROS_VFS_TRUSTED_OK);
        context->state.processes[slot2].semantic_pid = 100;

        /* Rewind stale FD: must return 0 bytes EOF, NEVER leaking new process Pid 100! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
        req.descriptor = st_fd;
        req.command = MICROS_VFS_SEEK_SET;
        req.seek_offset = 0;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(virtual_read_all(context, p1, st_fd, text, sizeof(text), &text_len));
        CHECK(text_len == 0U);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, st_fd, MICROS_VFS_RESULT_OK));
        CHECK(micros_vfs_detach(&context->state, ep_new, &context->fixture.io, &att) == MICROS_VFS_CORE_OK
              && att == MICROS_VFS_TRUSTED_OK);
    }

    /*    (b) Relative paths from / and *at(dirfd, ...) on virtual /dev and /proc dirs */
    {
        uint32_t dev_fd;
        uint32_t proc_fd;
        uint32_t rel_fd;

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "dev/null",
            MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC, 0666
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == (MICROS_VFS_MODE_CHAR | 0666U));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_RMDIR, "dev", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_RMDIR, "proc", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/dev", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        dev_fd = act.descriptor;

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "null", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
        );
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = dev_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == (MICROS_VFS_MODE_CHAR | 0666U));
        rel_fd = act.descriptor;
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, rel_fd, MICROS_VFS_RESULT_OK));

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/proc", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        proc_fd = act.descriptor;

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "version", 0, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = proc_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0444U));

        req = readlink_request(context, p1, 7208, "self", 32);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = proc_fd;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 2U
              && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "42", 2) == 0);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));

        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, dev_fd, MICROS_VFS_RESULT_OK));
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, proc_fd, MICROS_VFS_RESULT_OK));
    }

    /*    (c) Strict left-to-right POSIX path traversal (no lexical .. popping past files/missing dirs) */
    {
        static const char *const enotdir_paths[] = {
            "/dev/null/..", "/dev/null/.", "/dev/null/foo",
            "/proc/version/..", "/proc/version/.", "/proc/version/foo",
            "/proc/self/status/..",
        };
        for (size_t i = 0; i < sizeof(enotdir_paths) / sizeof(enotdir_paths[0]); ++i) {
            req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, enotdir_paths[i], 0, 0);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
        }
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/nonexistent/..", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/nonexistent/../dev/null", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);

        /* /proc/self/. follows self symlink even under NOFOLLOW */
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/self/.", 0, 0);
        req.flags = MICROS_VFS_STAT_NOFOLLOW;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == (MICROS_RAMFS_MODE_DIRECTORY | 0555U));
        req = readlink_request(context, p1, 7209, "/proc/self/.", 32);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/proc/self/.", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NOFOLLOW, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    }

    /*    (d) O_CREAT|O_EXCL on /proc/self -> EXISTS; O_CREAT on virtual dirs -> IS_DIRECTORY */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/proc/self",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_EXISTS);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/dev", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CREATE, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_IS_DIRECTORY);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/proc", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CREATE, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_IS_DIRECTORY);

    /*    (e) Blocking poll(POLLOUT) on O_RDONLY /proc/version & /dev/null never deadlocks */
    {
        uint32_t vfd;

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/version", MICROS_VFS_OPEN_READ, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        vfd = act.descriptor;
        req = poll_request(p1, 7210, 0, UINT32_C(1) << vfd, UINT32_C(1) << vfd, MICROS_VFS_POLL_BLOCK);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && ((act.position >> 32) & (UINT64_C(1) << vfd)) != 0);

        /* (f) futimens / utimensat on read-only /proc fails READ_ONLY even as root */
        {
            struct micros_vfs_utimens ut = {.flags = MICROS_VFS_UTIME_ATIME_NOW};

            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FUTIMENS);
            req.descriptor = vfd;
            req.open_flags = MICROS_VFS_UTIME_ATIME_NOW;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);

            uint8_t ubuf[sizeof(ut) + 16];
            memcpy(ubuf, &ut, sizeof(ut));
            memcpy(ubuf + sizeof(ut), "/proc/version", 14);
            g = vfs_test_fixture_add_application_grant(
                &context->fixture, p1, MICROS_GRANT_PERMISSION_READ, ubuf, sizeof(ut) + 14
            );
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_UTIMENS);
            req.grant = g;
            req.path_length = 14;
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        }
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, vfd, MICROS_VFS_RESULT_OK));
    }

    /*    (g) /dev/pts omits ungranted PTY slave; /dev d_ino matches stat st_ino */
    {
        uint32_t ptmx_fd;
        uint32_t pts_fd;
        uint64_t ptmx_stat_ino = 0;

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/dev/ptmx", 0, 0);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        ptmx_stat_ino = act.position;

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/dev/ptmx", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        ptmx_fd = act.descriptor;

        /* PTY 0 is not granted yet -> /dev/pts must NOT list "0" */
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/dev/pts", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        pts_fd = act.descriptor;
        g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.flags = MICROS_VFS_GETDENTS_POSIX;
        req.descriptor = pts_fd;
        req.grant = g;
        req.count = sizeof(buf);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(buf, vfs_test_fixture_application_bytes(&context->fixture, g), (size_t)act.transferred_count);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        {
            size_t off = 0;
            while (off < (size_t)act.transferred_count) {
                uint16_t reclen;
                memcpy(&reclen, buf + off + 8, 2);
                const char *nm = (const char *)(buf + off + 11);
                CHECK(strcmp(nm, "0") != 0);
                off += reclen;
            }
        }
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pts_fd, MICROS_VFS_RESULT_OK));

        /* Grant + unlock PTY 0, open /dev/pts/0, test root fchown(1000, 2000) and non-root rejection */
        {
            uint32_t slave_fd;
            size_t p1_slot = p1 & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);

            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_TTY_IOCTL);
            req.descriptor = ptmx_fd;
            req.command = MICROS_VFS_TTY_IOCTL_GRANTPT;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            req.command = MICROS_VFS_TTY_IOCTL_UNLOCKPT;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

            req = vfs_core_test_path_request(
                context, MICROS_VFS_MESSAGE_OPEN, "/dev/pts/0", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0
            );
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            slave_fd = act.descriptor;

            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHOWN);
            req.descriptor = slave_fd;
            req.command = 1000U;
            req.argument = 2000U;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
            req.descriptor = slave_fd;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
                  && act.uid == 1000U && act.gid == 2000U);

            context->state.processes[p1_slot].euid = 1000U;
            context->state.processes[p1_slot].egid = 2000U;
            context->state.processes[p1_slot].ngroups = 1U;
            context->state.processes[p1_slot].groups[0] = 2500U;
            /* Non-root owner UID change rejected */
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHOWN);
            req.descriptor = slave_fd;
            req.command = 1001U;
            req.argument = 2000U;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
            /* Non-root owner GID change to foreign group rejected */
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHOWN);
            req.descriptor = slave_fd;
            req.command = MICROS_CRED_NO_CHANGE;
            req.argument = 9999U;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
            /* Non-root owner GID change to supplementary member group succeeds with NO_CHANGE UID */
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHOWN);
            req.descriptor = slave_fd;
            req.command = MICROS_CRED_NO_CHANGE;
            req.argument = 2500U;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTAT);
            req.descriptor = slave_fd;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
                  && act.uid == 1000U && act.gid == 2500U);
            /* Non-root non-owner rejected */
            context->state.processes[p1_slot].euid = 1002U;
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHOWN);
            req.descriptor = slave_fd;
            req.command = MICROS_CRED_NO_CHANGE;
            req.argument = 2500U;
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
            context->state.processes[p1_slot].euid = 0U;
            context->state.processes[p1_slot].egid = 0U;
            context->state.processes[p1_slot].ngroups = 0U;
            context->state.processes[p1_slot].groups[0] = 0U;

            CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, slave_fd, MICROS_VFS_RESULT_OK));
        }
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, ptmx_fd, MICROS_VFS_RESULT_OK));

        /* Check /dev d_ino parity for ".." and "ptmx" */
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/dev", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        pts_fd = act.descriptor;
        g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.flags = MICROS_VFS_GETDENTS_POSIX;
        req.descriptor = pts_fd;
        req.grant = g;
        req.count = sizeof(buf);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(buf, vfs_test_fixture_application_bytes(&context->fixture, g), (size_t)act.transferred_count);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        {
            size_t off = 0;
            bool checked_dotdot = false, checked_ptmx = false;
            while (off < (size_t)act.transferred_count) {
                uint64_t dino;
                uint16_t reclen;
                memcpy(&dino, buf + off, 8);
                memcpy(&reclen, buf + off + 8, 2);
                const char *nm = (const char *)(buf + off + 11);
                if (strcmp(nm, "..") == 0) { CHECK(dino == context->state.vnodes[0].node); checked_dotdot = true; }
                if (strcmp(nm, "ptmx") == 0) { CHECK(dino == ptmx_stat_ino); checked_ptmx = true; }
                off += reclen;
            }
            CHECK(checked_dotdot && checked_ptmx);
        }
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, pts_fd, MICROS_VFS_RESULT_OK));
    }

    /*    (h) Pass 2 regression: *at(sub_fd, "dev") renameat/symlinkat/openat-symlink work from CWD / */
    {
        uint32_t sub_fd;
        uint32_t ffd;

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/sub", 0, 0755);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "/sub", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
        );
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        sub_fd = act.descriptor;

        req = vfs_core_test_path_request(
            context, MICROS_VFS_MESSAGE_OPEN, "src",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
        );
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = sub_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

        /* renameat(sub_fd, "src", sub_fd, "dev") must succeed even though CWD is "/"! */
        req = two_path_request(context, p1, MICROS_VFS_MESSAGE_RENAME, 7250, "src", "dev");
        req.flags = MICROS_VFS_PATH_AT_DIRFD | MICROS_VFS_PATH_AT_DIRFD2;
        req.dirfd = sub_fd;
        req.dirfd2 = sub_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* symlinkat("dev", sub_fd, "lnk") and openat(sub_fd, "lnk") must open real /sub/dev! */
        req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 7251, "dev", "lnk");
        req.flags = MICROS_VFS_PATH_AT_DIRFD2;
        req.dirfd2 = sub_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "lnk", MICROS_VFS_OPEN_READ, 0);
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = sub_fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.mode == (MICROS_RAMFS_MODE_REGULAR | 0644U));
        ffd = act.descriptor;
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, ffd, MICROS_VFS_RESULT_OK));

        /* Symmetric check: from CWD /sub, openat(root_fd, "rlnk") where /rlnk -> "dev" must NOT escape! */
        {
            uint32_t root_fd;

            req = two_path_request(context, p1, MICROS_VFS_MESSAGE_SYMLINK, 7252, "dev", "/rlnk");
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            req = vfs_core_test_path_request(
                context, MICROS_VFS_MESSAGE_OPEN, "/", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
            );
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            root_fd = act.descriptor;
            req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHDIR, "/sub", 0, 0);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

            req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "rlnk", MICROS_VFS_OPEN_READ, 0);
            req.flags = MICROS_VFS_PATH_AT_DIRFD;
            req.dirfd = root_fd;
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);

            req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_CHDIR, "/", 0, 0);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, root_fd, MICROS_VFS_RESULT_OK));
        }
        CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, sub_fd, MICROS_VFS_RESULT_OK));
    }

    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool chroot_and_sticky_protections_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    const micros_endpoint_t root_ep = context->application_endpoint;
    const micros_endpoint_t alice_ep = UINT32_C(0x0001100c);
    const micros_endpoint_t bob_ep = UINT32_C(0x0001100d);
    const micros_endpoint_t jail_ep = UINT32_C(0x0001100e);
    const micros_endpoint_t jail_child = UINT32_C(0x0001100f);
    uint32_t fd;

    CHECK(vfs_core_test_initialize_full(context));

    /* Set up directories and files: /secret, /root_suid (4777), /pub_rw (0666),
     * /jail, /jail/sub, /jail/ok.txt, /jail/sub/deep.txt, /stmp (1777), /nstmp (0777). */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4100, "/secret");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4101, "/root_suid");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0777;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 4102, "/root_suid");
    req.mode = MICROS_VFS_MODE_ISUID | 0777U;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4103, "/pub_rw");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 4104, "/pub_rw");
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    static const char *const mkdirs[] = {"/jail", "/jail/sub", "/stmp", "/nstmp"};
    for (size_t i = 0; i < sizeof(mkdirs) / sizeof(mkdirs[0]); ++i) {
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 4105 + i, mkdirs[i]);
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 4110, "/stmp");
    req.mode = MICROS_VFS_MODE_ISVTX | 0777U;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 4111, "/nstmp");
    req.mode = 0777U;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4112, "/jail/ok.txt");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4113, "/jail/sub/deep.txt");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_SYMLINK, 4114, "../secret", "/jail/esc");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_SYMLINK, 4115, "/secret", "/jail/abs");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_SYMLINK, 4116, "/ok.txt", "/jail/in");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 1. Spawn alice (uid=1000) and bob (uid=2000); test non-root chroot EPERM and protected_hardlinks. */
    CHECK(fork_test_process(context, root_ep, alice_ep, 41, 4120));
    CHECK(sync_cred_ids(context, alice_ep, 1000, 1000, 1000, 1000));
    CHECK(fork_test_process(context, root_ep, bob_ep, 42, 4121));
    CHECK(sync_cred_ids(context, bob_ep, 2000, 2000, 2000, 2000));

    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_CHROOT, 4122, "/jail");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_CHROOT, 4123, "/dev");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);

    /* protected_hardlinks: alice denied on root 0644, root 4777 SUID, root 2777 SGID,
     * root 0666 FIFO, and root symlink (NOFOLLOW); allowed past check on own / 0666 regular. */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 41230, "/root_sgid");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0777;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 41231, "/root_sgid");
    req.mode = MICROS_VFS_MODE_ISGID | 0777U;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKFIFO, 41232, "/root_fifo");
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 41233, "/root_fifo");
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_LINK, 4124, "/secret", "/stmp/hl1");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_LINK, 4125, "/root_suid", "/stmp/hl2");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_LINK, 41250, "/root_sgid", "/stmp/hl2b");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_LINK, 41251, "/root_fifo", "/stmp/hl2c");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_LINK, 41252, "/jail/in", "/stmp/hl2d");
    req.flags = MICROS_VFS_PATH_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_LINK, 4126, "/pub_rw", "/stmp/hl3");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);

    /* 2. protected_symlinks (final & intermediate) & protected_regular/fifos (including openat dirfd). */
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_SYMLINK, 4130, "/secret", "/stmp/asym");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_SYMLINK, 41300, "/jail", "/stmp/asym_dir");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_SYMLINK, 4131, "/stmp/dangled", "/stmp/adangle");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_SYMLINK, 4132, "/secret", "/nstmp/asym");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_SYMLINK, 4133, "/secret", "/stmp/rsym");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Root & bob cannot follow alice's symlink in sticky 1777 /stmp; alice can; root can lstat/readlink & follow own. */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4134, "/stmp/asym");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_STAT, 4135, "/stmp/asym");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* Intermediate untrusted symlink in sticky /stmp blocked for both open and lstat! */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 41350, "/stmp/asym_dir/ok.txt");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_STAT, 41351, "/stmp/asym_dir/ok.txt");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4136, "/stmp/adangle");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_STAT, 4137, "/stmp/dangled");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, bob_ep, MICROS_VFS_MESSAGE_OPEN, 4138, "/stmp/asym");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_OPEN, 4139, "/stmp/asym");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, alice_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_STAT, 4140, "/stmp/asym");
    req.flags = MICROS_VFS_STAT_NOFOLLOW;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4141, "/stmp/rsym");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, bob_ep, MICROS_VFS_MESSAGE_OPEN, 4142, "/stmp/rsym");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, bob_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    /* Non-sticky 0777 dir permits following alice's symlink. */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4143, "/nstmp/asym");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    /* protected_regular & protected_fifos: O_CREAT without O_EXCL on alice's file/FIFO in /stmp denied for root/bob. */
    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_OPEN, 4150, "/stmp/afile");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, alice_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_CHMOD, 4151, "/stmp/afile");
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_MKFIFO, 4152, "/stmp/afifo");
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4153, "/stmp/rfile");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_OPEN, 4154, "/nstmp/afile");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0666;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, alice_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    /* Own hardlink check passes protected_hardlinks (reaches RAMFS NOT_SUPPORTED). */
    req = two_path_request(context, alice_ep, MICROS_VFS_MESSAGE_LINK, 4155, "/stmp/afile", "/stmp/hl_own");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);

    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4156, "/stmp/afile");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* openat(stmp_dirfd, "afile", O_CREAT) is also rejected for root! */
    {
        uint32_t stmp_dfd;

        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 41560, "/stmp");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        stmp_dfd = act.descriptor;
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 41561, "afile");
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = stmp_dfd;
        req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, stmp_dfd, MICROS_VFS_RESULT_OK));
    }
    req = path_request(context, bob_ep, MICROS_VFS_MESSAGE_OPEN, 4157, "/stmp/afile");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4158, "/stmp/afifo");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_NONBLOCK;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* Root WITHOUT O_CREAT, alice WITH O_CREAT, root on own rfile WITH O_CREAT, and non-sticky /nstmp all succeed. */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4159, "/stmp/afile");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, alice_ep, MICROS_VFS_MESSAGE_OPEN, 4160, "/stmp/afile");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, alice_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4161, "/stmp/rfile");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 4162, "/nstmp/afile");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    /* 3. Root chroot("/jail"): non-dir/virtual rejection, containment, virtual isolation, nesting, fork, exit, QUIESCE. */
    CHECK(fork_test_process(context, root_ep, jail_ep, 43, 4170));
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 4171, "/secret");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 4172, "/dev");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    /* CHROOT must reject MICROS_VFS_PATH_AT_DIRFD as MALFORMED. */
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 41720, "jail");
    req.flags = MICROS_VFS_PATH_AT_DIRFD;
    req.dirfd = 0;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 4173, "/jail");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHDIR, 4174, "/");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    /* Same-node chroot(".") is an idempotent no-op. */
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 4175, ".");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Inside /jail: /ok.txt & /in resolve; /secret, /../secret, /esc, /abs, /dev and /proc do NOT! */
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_OPEN, 4176, "/ok.txt");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(fd_call(context, jail_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_STAT, 4177, "/in");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    static const char *const blocked_paths[] = {
        "/secret", "/../secret", "/../../secret", "/esc", "/abs",
        "/dev/null", "/dev/console", "/dev/tty", "/dev/ptmx", "/proc/version", "/proc/1/status",
    };
    for (size_t i = 0; i < sizeof(blocked_paths) / sizeof(blocked_paths[0]); ++i) {
        req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_STAT, 4180 + i, blocked_paths[i]);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    }
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_OPEN, 4195, "/dev/null");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    /* Nested chroot("/sub") narrows jail further, and forked child inherits /jail/sub. */
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 4196, "/sub");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHDIR, 4197, "/");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_STAT, 4198, "/deep.txt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_STAT, 4199, "/../ok.txt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    CHECK(fork_test_process(context, jail_ep, jail_child, 44, 4200));
    req = path_request(context, jail_child, MICROS_VFS_MESSAGE_STAT, 4201, "/deep.txt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, jail_child, MICROS_VFS_MESSAGE_STAT, 4202, "/ok.txt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    req = path_request(context, jail_child, MICROS_VFS_MESSAGE_STAT, 4203, "/proc/version");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    CHECK(exit_process(context, jail_child));
    CHECK(exit_process(context, jail_ep));
    CHECK(exit_process(context, bob_ep));
    CHECK(exit_process(context, alice_ep));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static bool rlimit_enforcement_and_proc_limits_test(struct vfs_core_test_context *context)
{
    micros_endpoint_t p1 = context->application_endpoint;
    micros_endpoint_t p2 = 0x00010018U;
    struct micros_vfs_control_request ctrl;
    struct micros_vfs_control_result_action cact;
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    char text[1024];
    size_t text_len = 0;
    uint8_t buf[512];
    uint32_t fd3, fd4, fd5, fd_lim;
    micros_grant_t g;

    CHECK(vfs_core_test_initialize_full(context));
    context->state.processes[p1 & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)].semantic_pid = 51;

    /* 1. Sync RLIMIT_NOFILE = (5, 16) -> open FDs 3, 4 succeed; 3rd open, pipe, dup, socket fail with DESCRIPTOR_LIMIT;
     *    dup2(1, 5) fails with DESCRIPTOR; F_DUPFD(target=5) fails with RANGE. */
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.command = MICROS_VFS_CONTROL_SYNC_RLIMIT;
    ctrl.version = MICROS_VFS_PROTOCOL_VERSION;
    ctrl.source = context->state.pm_endpoint;
    ctrl.reply_token = 5100;
    ctrl.lifecycle_token = ((uint64_t)p1 << 32) | MICROS_PM_RLIMIT_NOFILE;
    ctrl.semantic_pid = 5U;
    ctrl.image_token = 16U;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/rlim.txt",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.descriptor == 3U);
    fd3 = act.descriptor;

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/rlim.txt", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.descriptor == 4U);
    fd4 = act.descriptor;

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/rlim.txt", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT);

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_PIPE);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT);

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
    req.descriptor = 1U;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT);

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
    req.descriptor = 1U;
    req.target_descriptor = 5U;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
    req.descriptor = 1U;
    req.target_descriptor = 5U;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR);

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP2);
    req.descriptor = 1U;
    req.target_descriptor = 4U;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.descriptor == 4U);

    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_SOCKET);
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.descriptor = MICROS_VFS_AF_UNIX;
    req.argument = MICROS_VFS_SOCK_STREAM;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT);

    /* Raise NOFILE to 6, open FD 5, then lower NOFILE to 4 -> already-open FD 5 remains usable & closeable! */
    ctrl.reply_token = 5101;
    ctrl.semantic_pid = 6U;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/rlim.txt", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.descriptor == 5U);
    fd5 = act.descriptor;

    ctrl.reply_token = 5102;
    ctrl.semantic_pid = 4U;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_FSTAT, fd5, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd5, MICROS_VFS_RESULT_OK));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd4, MICROS_VFS_RESULT_OK));

    /* Restore NOFILE to 12 for FSIZE & /proc/self/limits checks. */
    ctrl.reply_token = 5103;
    ctrl.semantic_pid = 12U;
    ctrl.image_token = 16U;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

    /* 2. Sync RLIMIT_FSIZE = (10, 20) -> partial write clamp, EFBIG at/above limit, pwrite/ftruncate/truncate. */
    ctrl.reply_token = 5104;
    ctrl.lifecycle_token = ((uint64_t)p1 << 32) | MICROS_PM_RLIMIT_FSIZE;
    ctrl.semantic_pid = 10U;
    ctrl.image_token = 20U;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

    {
        static const uint8_t d6[6] = {'a', 'b', 'c', 'd', 'e', 'f'};
        static const uint8_t d8[8] = {'0', '1', '2', '3', '4', '5', '6', '7'};

        g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_READ, d6, sizeof(d6));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd3;
        req.grant = g;
        req.count = sizeof(d6);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 6U);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

        /* Straddling write (offset 6 + 8 > 10) clamps to 4 bytes! */
        g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_READ, d8, sizeof(d8));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd3;
        req.grant = g;
        req.count = sizeof(d8);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.transferred_count == 4U && act.position == 10U);

        /* Next write at offset 10 >= 10 -> FILE_TOO_LARGE! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd3;
        req.grant = g;
        req.count = 1U;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_FILE_TOO_LARGE);

        /* Zero-byte write at offset 10 -> OK! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd3;
        req.count = 0U;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 0U);

        /* pwrite (USER_FD) at offset 8 len 6 -> clamps to 2 bytes; at offset 10 len 1 -> FILE_TOO_LARGE! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_MAP_IO);
        req.command = MICROS_VFS_MAP_IO_PWRITE;
        req.descriptor = fd3;
        req.argument = MICROS_VFS_MAP_IO_USER_FD;
        req.seek_offset = 8;
        req.grant = g;
        req.count = 6U;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 2U);

        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_MAP_IO);
        req.command = MICROS_VFS_MAP_IO_PWRITE;
        req.descriptor = fd3;
        req.argument = MICROS_VFS_MAP_IO_USER_FD;
        req.seek_offset = 10;
        req.grant = g;
        req.count = 1U;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_FILE_TOO_LARGE);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

        /* ftruncate / truncate above limit -> FILE_TOO_LARGE; at/below limit -> OK! */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FTRUNCATE);
        req.descriptor = fd3;
        req.seek_offset = 11;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_FILE_TOO_LARGE);
        /* Exceeding backend file size limit when RLIMIT_FSIZE is lower still yields FILE_TOO_LARGE! */
        req.seek_offset = (int64_t)MICROS_RAMFS_FILE_SIZE_MAX + 128;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_FILE_TOO_LARGE);
        req.seek_offset = 10;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* truncate validates path/type before RLIMIT_FSIZE! */
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_TRUNCATE, "/does_not_exist", 0, 0);
        req.seek_offset = 100;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKDIR, "/rlim_dir", 0, 0755);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_TRUNCATE, "/rlim_dir", 0, 0);
        req.seek_offset = 100;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_IS_DIRECTORY);

        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_TRUNCATE, "/rlim.txt", 0, 0);
        req.seek_offset = 11;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_FILE_TOO_LARGE);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_TRUNCATE, "/rlim.txt", 0, 0);
        req.seek_offset = (int64_t)MICROS_RAMFS_FILE_SIZE_MAX + 128;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_FILE_TOO_LARGE);
        req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_TRUNCATE, "/rlim.txt", 0, 0);
        req.seek_offset = 5;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    /* 2b. RLIMIT_NOFILE == 0 -> F_DUPFD(target=0) returns RANGE (EINVAL) and FIFO open returns DESCRIPTOR_LIMIT (EMFILE). */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_MKFIFO, "/rlim.fifo", 0, 0644);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    ctrl.reply_token = 5105;
    ctrl.lifecycle_token = ((uint64_t)p1 << 32) | MICROS_PM_RLIMIT_NOFILE;
    ctrl.semantic_pid = 0U;
    ctrl.image_token = 16U;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_DUP);
    req.descriptor = 1U;
    req.target_descriptor = 0U;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/rlim.fifo", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NONBLOCK, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT);
    ctrl.reply_token = 5106;
    ctrl.semantic_pid = 12U;
    CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact)
          == MICROS_VFS_CORE_OK && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

    /* 3. /proc/self/ directory lists both status & limits; /proc/self/limits renders live synced values! */
    req = vfs_core_test_path_request(
        context, MICROS_VFS_MESSAGE_OPEN, "/proc/self",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_lim = act.descriptor;
    g = vfs_test_fixture_add_application_grant(&context->fixture, p1, MICROS_GRANT_PERMISSION_WRITE, buf, sizeof(buf));
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
    req.flags = MICROS_VFS_GETDENTS_POSIX;
    req.descriptor = fd_lim;
    req.grant = g;
    req.count = sizeof(buf);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count > 0);
    memcpy(buf, vfs_test_fixture_application_bytes(&context->fixture, g), (size_t)act.transferred_count);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
    {
        bool saw_status = false, saw_limits = false;
        size_t off = 0;
        while (off < (size_t)act.transferred_count) {
            uint16_t reclen;
            memcpy(&reclen, buf + off + 8, 2);
            const char *nm = (const char *)(buf + off + 11);
            if (strcmp(nm, "status") == 0) saw_status = true;
            if (strcmp(nm, "limits") == 0) saw_limits = true;
            off += reclen;
        }
        CHECK(saw_status && saw_limits);
    }
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_lim, MICROS_VFS_RESULT_OK));

    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/self/limits", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd_lim = act.descriptor;
    CHECK(virtual_read_all(context, p1, fd_lim, text, sizeof(text), &text_len));
    CHECK(strstr(text, "Max file size") != NULL && strstr(text, "10") != NULL && strstr(text, "20") != NULL);
    CHECK(strstr(text, "Max open files") != NULL && strstr(text, "12") != NULL && strstr(text, "16") != NULL);
    CHECK(strstr(text, "Max cpu time") != NULL && strstr(text, "unlimited") != NULL);
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_STAT, "/proc/self/limits", 0, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == text_len && text_len > 0);
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd_lim, MICROS_VFS_RESULT_OK));

    /* 4. Fork inherits all 7 limits and enforces them on child! */
    CHECK(fork_test_process(context, p1, p2, 52, 5110));
    req = path_request(context, p2, MICROS_VFS_MESSAGE_TRUNCATE, 5111, "/rlim.txt");
    req.seek_offset = 11;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_FILE_TOO_LARGE);
    CHECK(exit_process(context, p2));
    CHECK(fd_call(context, p1, MICROS_VFS_MESSAGE_CLOSE, fd3, MICROS_VFS_RESULT_OK));
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

static struct micros_vfs_request mount_wire_request(
    struct vfs_core_test_context *context,
    micros_endpoint_t ep,
    uint64_t token,
    const char *source,
    const char *target,
    const char *fstype,
    uint32_t flags,
    const char *options
)
{
    struct micros_vfs_mount_wire wire;
    struct micros_vfs_request req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_MOUNT);
    size_t slen = source != NULL ? strlen(source) : 0U;
    size_t tlen = target != NULL ? strlen(target) : 0U;
    size_t flen = fstype != NULL ? strlen(fstype) : 0U;
    size_t olen = options != NULL ? strlen(options) : 0U;

    memset(&wire, 0, sizeof(wire));
    wire.flags = flags;
    wire.source_len = (uint32_t)slen;
    wire.target_len = (uint32_t)tlen;
    wire.fstype_len = (uint32_t)flen;
    wire.options_len = (uint32_t)olen;
    if (slen > 0U && slen < sizeof(wire.source)) {
        memcpy(wire.source, source, slen);
    }
    if (tlen > 0U && tlen < sizeof(wire.target)) {
        memcpy(wire.target, target, tlen);
    }
    if (flen > 0U && flen < sizeof(wire.fstype)) {
        memcpy(wire.fstype, fstype, flen);
    }
    if (olen > 0U && olen < sizeof(wire.options)) {
        memcpy(wire.options, options, olen);
    }
    req.source = ep;
    req.reply_token = token;
    req.path_length = (uint32_t)sizeof(wire);
    req.grant = vfs_test_fixture_add_application_grant(
        &context->fixture, ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&wire, sizeof(wire)
    );
    return req;
}

static bool dynamic_mounts_tmpfs_bind_and_security_test(struct vfs_core_test_context *context)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    const micros_endpoint_t root_ep = context->application_endpoint;
    const micros_endpoint_t alice_ep = UINT32_C(0x0001100c);
    const micros_endpoint_t jail_ep = UINT32_C(0x0001100d);
    uint8_t page[4096];
    char text[1024];
    size_t text_len = 0U;
    micros_grant_t g;
    uint32_t fd;
    uint32_t fd2;

    CHECK(vfs_core_test_initialize_full(context));
    memset(page, 'A', sizeof(page));

    /* Create mountpoints & source tree on root ramfs */
    static const char *const dirs[] = {"/mnt", "/run", "/src", "/bind", "/jail"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6100 + i, dirs[i]);
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6110, "/src/hello");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"HELLO", 5);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    req.descriptor = fd;
    req.grant = g;
    req.count = 5;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 1. Non-root mount/umount rejected with EPERM (ACCESS) */
    CHECK(fork_test_process(context, root_ep, alice_ep, 61, 6115));
    {
        size_t aslot = alice_ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
        context->state.processes[aslot].ruid = 1000U;
        context->state.processes[aslot].euid = 1000U;
    }
    req = mount_wire_request(context, alice_ep, 6116, "tmpfs", "/mnt", "tmpfs", 0U, "size=8k");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);

    /* Reject invalid targets (/dev, /proc, regular file) and unknown fstype */
    req = mount_wire_request(context, root_ep, 6117, "tmpfs", "/dev", "tmpfs", 0U, "size=8k");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = mount_wire_request(context, root_ep, 6118, "tmpfs", "/src/hello", "tmpfs", 0U, "size=8k");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_DIRECTORY);
    req = mount_wire_request(context, root_ep, 6119, "ext9", "/mnt", "ext9", 0U, "");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);

    /* 2. Mount quota-bounded tmpfs (8 KiB = 2 blocks) at /mnt */
    req = mount_wire_request(context, root_ep, 6120, "tmpfs", "/mnt", "tmpfs", 0U, "size=8k");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Live /proc/mounts contains the mounted tmpfs */
    req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/mounts", MICROS_VFS_OPEN_READ, 0);
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(virtual_read_all(context, root_ep, fd, text, sizeof(text), &text_len));
    CHECK(strstr(text, "tmpfs /mnt tmpfs rw,size=8k 0 0\n") != NULL);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* Verify stat(st_dev) differs between / (dev=0) and /mnt (dev=1), and statvfs reports 2 blocks */
    {
        struct micros_vfs_stat_info si_root = {0}, si_mnt = {0};
        struct micros_vfs_statvfs sv = {0};
        uint8_t sbuf[128];

        memset(sbuf, 0, sizeof(sbuf));
        memcpy(sbuf, "/", 2);
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, sbuf, sizeof(si_root));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_STAT);
        req.grant = g;
        req.path_length = 2;
        req.count = sizeof(si_root);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&si_root, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(si_root));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));

        memset(sbuf, 0, sizeof(sbuf));
        memcpy(sbuf, "/mnt", 5);
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, sbuf, sizeof(si_mnt));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_STAT);
        req.grant = g;
        req.path_length = 5;
        req.count = sizeof(si_mnt);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&si_mnt, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(si_mnt));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        CHECK(si_root.dev == 0U && si_mnt.dev == 1U);

        memset(sbuf, 0, sizeof(sbuf));
        memcpy(sbuf, "/mnt", 5);
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, sbuf, sizeof(sv));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_STATVFS);
        req.grant = g;
        req.path_length = 5;
        req.count = sizeof(sv);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&sv, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(sv));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        CHECK(sv.bsize == 4096U && sv.blocks == 2U && sv.bfree == 2U && sv.flag == 0U);
    }

    /* Quota enforcement: write 2 x 4 KiB blocks succeeds; 3rd block fails with NO_SPACE (ENOSPC) */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6125, "/mnt/big");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0755;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    for (int blk = 0; blk < 2; ++blk) {
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ, page, sizeof(page));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd;
        req.grant = g;
        req.count = sizeof(page);
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == sizeof(page));
    }
    g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ, page, 16);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
    req.descriptor = fd;
    req.grant = g;
    req.count = 16;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NO_SPACE);

    /* Unlink-while-open retains data until close, then reclaims blocks cleanly */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UNLINK, 6126, "/mnt/big");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_LSEEK);
    req.descriptor = fd;
    req.command = MICROS_VFS_SEEK_SET;
    req.seek_offset = 0;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    {
        uint8_t rbuf[16] = {0};
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_WRITE, rbuf, sizeof(rbuf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_READ);
        req.descriptor = fd;
        req.grant = g;
        req.count = sizeof(rbuf);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 16);
        CHECK(memcmp(vfs_test_fixture_application_bytes(&context->fixture, g), page, 16) == 0);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
    }
    /* Busy umount & rw->ro remount rejected with EBUSY while writer fd is open */
    req = mount_wire_request(context, root_ep, 6127, "", "/mnt", "", MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY, "");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6128, "/mnt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* Directory ops, link, symlink, rename, getdents d_ino == st_ino on tmpfs */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6130, "/mnt/sub");
    req.mode = 0755;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6131, "/mnt/sub/execf");
    req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0755;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    uint64_t execf_ino = 0U;
    fd = act.descriptor;
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_STAT, 6132, "/mnt/sub/execf");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    execf_ino = act.position;
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_LINK, 6133, "/mnt/sub/execf", "/mnt/sub/hl");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_SYMLINK, 6134, "execf", "/mnt/sub/sl");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = readlink_request(context, root_ep, 6135, "/mnt/sub/sl", 32);
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5
          && memcmp(vfs_test_fixture_application_bytes(&context->fixture, req.grant), "execf", 5) == 0);
    CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, req.grant));
    {
        uint8_t dbuf[512];
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6136, "/mnt/sub");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd2 = act.descriptor;
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_WRITE, dbuf, sizeof(dbuf));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
        req.flags = MICROS_VFS_GETDENTS_POSIX;
        req.descriptor = fd2;
        req.grant = g;
        req.count = sizeof(dbuf);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(dbuf, vfs_test_fixture_application_bytes(&context->fixture, g), (size_t)act.transferred_count);
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        bool found_execf = false;
        size_t off = 0U;
        while (off < (size_t)act.transferred_count) {
            uint64_t dino = 0U;
            uint16_t reclen = 0U;
            memcpy(&dino, dbuf + off, 8);
            memcpy(&reclen, dbuf + off + 8, 2);
            if (strcmp((const char *)(dbuf + off + 11), "execf") == 0) {
                CHECK(dino == execf_ino);
                found_execf = true;
            }
            off += reclen;
        }
        CHECK(found_execf);
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd2, MICROS_VFS_RESULT_OK));
    }

    /* Cross-mount rename and link fail with EXDEV; rmdir/rename of active mountpoint fail with BUSY */
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_RENAME, 6137, "/mnt/sub/hl", "/src/hl");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_EXDEV);
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_LINK, 6138, "/mnt/sub/execf", "/src/hl2");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_EXDEV);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_RMDIR, 6139, "/mnt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
    req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_RENAME, 6140, "/mnt", "/mnt2");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);

    /* Upward .. crossing out of tmpfs back to root */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_STAT, 6141, "/mnt/../src/hello");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5);

    /* 3. Remount /mnt with RO + NOEXEC + NOSUID + NODEV and verify every enforcement */
    req = mount_wire_request(
        context, root_ep, 6142, "", "/mnt", "",
        MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY | MICROS_VFS_MOUNT_NOEXEC
            | MICROS_VFS_MOUNT_NOSUID | MICROS_VFS_MOUNT_NODEV,
        ""
    );
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* statvfs reflects RDONLY|NOSUID|NOEXEC|NODEV */
    {
        struct micros_vfs_statvfs sv = {0};
        uint8_t sbuf[128];

        memset(sbuf, 0, sizeof(sbuf));
        memcpy(sbuf, "/mnt", 5);
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, sbuf, sizeof(sv));
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_STATVFS);
        req.grant = g;
        req.path_length = 5;
        req.count = sizeof(sv);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        memcpy(&sv, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(sv));
        CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
        CHECK((sv.flag & (MICROS_VFS_STATVFS_RDONLY | MICROS_VFS_STATVFS_NOSUID
                          | MICROS_VFS_STATVFS_NOEXEC | MICROS_VFS_STATVFS_NODEV))
              == (MICROS_VFS_STATVFS_RDONLY | MICROS_VFS_STATVFS_NOSUID
                  | MICROS_VFS_STATVFS_NOEXEC | MICROS_VFS_STATVFS_NODEV));
    }
    /* EROFS checks */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6143, "/mnt/ro_fail");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6144, "/mnt/ro_dir");
    req.mode = 0755;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UNLINK, 6145, "/mnt/sub/hl");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 6146, "/mnt/sub/execf");
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_TRUNCATE, 6147, "/mnt/sub/execf");
    req.seek_offset = 0;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_ACCESS, 6148, "/mnt/sub/execf");
    req.mode = MICROS_VFS_W_OK;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);

    /* MS_NOEXEC checks: O_EXEC, access(X_OK) on file, MAP_IO_AUTH_EXEC denied; access(X_OK) on dir allowed */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6149, "/mnt/sub/execf");
    req.open_flags = MICROS_VFS_OPEN_EXEC;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_ACCESS, 6150, "/mnt/sub/execf");
    req.mode = MICROS_VFS_X_OK;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_ACCESS, 6151, "/mnt/sub");
    req.mode = MICROS_VFS_X_OK;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6152, "/mnt/sub/execf");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    fd = act.descriptor;
    req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_MAP_IO);
    req.command = MICROS_VFS_MAP_IO_AUTH_PIN;
    req.descriptor = fd;
    req.argument = MICROS_VFS_MAP_IO_AUTH_EXEC;
    CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

    /* 4. MS_NODEV on root remount blocks /dev/null open, then clearing restores it */
    req = mount_wire_request(context, root_ep, 6153, "", "/", "", MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_NODEV, "");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6154, "/dev/null");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
    req = mount_wire_request(context, root_ep, 6155, "", "/", "", MICROS_VFS_MOUNT_REMOUNT, "");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6156, "/dev/null");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));

    /* 5. Read-only MS_BIND mount of /src onto /bind + chroot into /bind */
    req = mount_wire_request(context, root_ep, 6160, "/src", "/bind", "", MICROS_VFS_MOUNT_BIND | MICROS_VFS_MOUNT_RDONLY, "");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6161, "/bind/hello");
    req.open_flags = MICROS_VFS_OPEN_READ;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6162, "/bind/new");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);

    CHECK(fork_test_process(context, root_ep, jail_ep, 62, 6163));
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 6164, "/bind");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHDIR, 6165, "/");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    /* Chrooted jail sees /hello, blocked from writes (RO bind) and mount/umount (EPERM) */
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_STAT, 6166, "/hello");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5);
    req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_OPEN, 6167, "/x");
    req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
    req.mode = 0644;
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = mount_wire_request(context, jail_ep, 6168, "tmpfs", "/", "tmpfs", 0U, "size=4k");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    /* Busy umount of /bind while jail_ep has root+cwd on it -> BUSY */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6169, "/bind");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
    {
        enum micros_vfs_trusted_result det = MICROS_VFS_TRUSTED_BUSY;
        CHECK(micros_vfs_detach(&context->state, jail_ep, &context->fixture.io, &det) == MICROS_VFS_CORE_OK
              && det == MICROS_VFS_TRUSTED_OK);
        CHECK(micros_vfs_detach(&context->state, alice_ep, &context->fixture.io, &det) == MICROS_VFS_CORE_OK
              && det == MICROS_VFS_TRUSTED_OK);
    }

    /* 6. Clean umount of /bind and /mnt, verify / umount -> BUSY, non-mount -> MALFORMED, and pool reuse */
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6170, "/");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6171, "/src");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_MALFORMED);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6172, "/bind");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6173, "/mnt");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(context->state.dynamic_mount_count == 0U);

    /* 7. Independent-review regression suite (Findings 1..11) */
    {
        /* Finding 2: atomic cross-block tmpfs write hitting quota must fail NO_SPACE with zero mutation */
        req = mount_wire_request(context, root_ep, 6200, "tmpfs", "/mnt", "tmpfs", 0U, "size=4k");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6201, "/mnt/straddle");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ, page, 4000);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd;
        req.grant = g;
        req.count = 4000;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 4000);
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ, page, 200);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd;
        req.grant = g;
        req.count = 200;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NO_SPACE);
        /* Finding 11c: ftruncate beyond 128 KiB on tmpfs returns RANGE (EINVAL), not NO_SPACE */
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FTRUNCATE);
        req.descriptor = fd;
        req.seek_offset = (int64_t)(MICROS_VFS_TMPFS_DIRECT_BLOCKS * MICROS_VFS_TRANSFER_MAX + 1U);
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UNLINK, 6202, "/mnt/straddle");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Finding 3: tmpfs getdents with >66 entries on RAMFS root paginates all entries cleanly */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6203, "/mnt/seed");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, act.descriptor, MICROS_VFS_RESULT_OK));
        for (int idx = 0; idx < 70; ++idx) {
            char ln_path[32];
            snprintf(ln_path, sizeof(ln_path), "/mnt/h%02d", idx);
            req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_LINK, 6210 + (uint64_t)idx, "/mnt/seed", ln_path);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        }
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6290, "/mnt");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        size_t total_ents = 0U;
        for (int round = 0; round < 8; ++round) {
            uint8_t dbuf[4096];
            g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_WRITE, dbuf, sizeof(dbuf));
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
            req.flags = MICROS_VFS_GETDENTS_POSIX;
            req.descriptor = fd;
            req.grant = g;
            req.count = sizeof(dbuf);
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            if (act.transferred_count == 0U) {
                CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
                break;
            }
            memcpy(dbuf, vfs_test_fixture_application_bytes(&context->fixture, g), (size_t)act.transferred_count);
            CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
            size_t off = 0U;
            while (off < (size_t)act.transferred_count) {
                uint16_t reclen = 0U;
                memcpy(&reclen, dbuf + off + 8, 2);
                ++total_ents;
                off += reclen;
            }
        }
        CHECK(total_ents == 73U); /* ".", "..", "seed", "h00".."h69" */
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6291, "/mnt");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Finding 4: unlinked tmpfs directory mutations & dangling parent_ino rejected cleanly */
        req = mount_wire_request(context, root_ep, 6292, "tmpfs", "/mnt", "tmpfs", 0U, "size=8k");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6293, "/mnt/d1");
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6294, "/mnt/d1/d2");
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6295, "/mnt/d1/d2");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_RMDIR, 6296, "/mnt/d1/d2");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_RMDIR, 6297, "/mnt/d1");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        /* Create in unlinked dir -> NOT_FOUND; .. lookup -> NOT_FOUND; getdents -> 0 EOF */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6298, "x");
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = fd;
        req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_STAT, 6299, "..");
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_FOUND);
        {
            uint8_t dbuf[256];
            g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_WRITE, dbuf, sizeof(dbuf));
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_GETDENTS);
            req.flags = MICROS_VFS_GETDENTS_POSIX;
            req.descriptor = fd;
            req.grant = g;
            req.count = sizeof(dbuf);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 0U);
        }
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));

        /* Finding 5 & 11a: bind-mount remount flag inheritance, active bind writer blocks backing rw->ro, chained bind statvfs */
        req = mount_wire_request(context, root_ep, 6300, "/mnt", "/bind", "", MICROS_VFS_MOUNT_BIND, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = mount_wire_request(context, root_ep, 6301, "/bind", "/run", "", MICROS_VFS_MOUNT_BIND, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        /* Chained bind /run over /bind over tmpfs /mnt reports tmpfs statvfs (2 blocks) & /proc/mounts fstype=tmpfs */
        {
            struct micros_vfs_statvfs sv = {0};
            uint8_t sbuf[128] = {0};
            memcpy(sbuf, "/run", 5);
            g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, sbuf, sizeof(sv));
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_STATVFS);
            req.grant = g;
            req.path_length = 5;
            req.count = sizeof(sv);
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            memcpy(&sv, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(sv));
            CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
            CHECK(sv.blocks == 2U && sv.bsize == 4096U);

            req = vfs_core_test_path_request(context, MICROS_VFS_MESSAGE_OPEN, "/proc/mounts", MICROS_VFS_OPEN_READ, 0);
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            fd2 = act.descriptor;
            CHECK(virtual_read_all(context, root_ep, fd2, text, sizeof(text), &text_len));
            CHECK(strstr(text, "/bind /run tmpfs rw,bind 0 0\n") != NULL);
            CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd2, MICROS_VFS_RESULT_OK));
        }
        /* Open writer on chained bind /run blocks remount,ro on backing /mnt! */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6302, "/run/wf");
        req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        req = mount_wire_request(context, root_ep, 6303, "", "/mnt", "", MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
        /* Remount backing /mnt ro,noexec -> /bind & /run inherit ro,noexec and cannot strip them! */
        req = mount_wire_request(context, root_ep, 6304, "", "/mnt", "", MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY | MICROS_VFS_MOUNT_NOEXEC, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = mount_wire_request(context, root_ep, 6305, "", "/bind", "", MICROS_VFS_MOUNT_REMOUNT, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        req = mount_wire_request(context, root_ep, 6306, "", "/bind", "", MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6307, "/run/ro2");
        req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6308, "/run");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6309, "/bind");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6310, "/mnt");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Finding 6: bind-alias rmdir of active mountpoint rejected BUSY, and bind-alias ancestor rename preserves mount enforcement */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6311, "/src/dir");
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6312, "/src/dir/sub");
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = mount_wire_request(context, root_ep, 6313, "/src", "/bind", "", MICROS_VFS_MOUNT_BIND, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = mount_wire_request(context, root_ep, 6314, "tmpfs", "/src/dir/sub", "tmpfs", MICROS_VFS_MOUNT_RDONLY, "size=4k");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_RMDIR, 6315, "/bind/dir/sub");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
        req = two_path_request(context, root_ep, MICROS_VFS_MESSAGE_RENAME, 6316, "/bind/dir", "/bind/dir2");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        /* Root lookup under renamed path MUST still cross ro tmpfs and return READ_ONLY! */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6317, "/src/dir2/sub/f");
        req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6318, "/src/dir2/sub");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6319, "/bind");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Finding 8: chroot cross-mount ancestor containment (outside cwd on mount 0 & pre-chroot dirfd on tmpfs) */
        req = mount_wire_request(context, root_ep, 6320, "tmpfs", "/mnt", "tmpfs", 0U, "size=8k");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKDIR, 6321, "/mnt/sub");
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fork_test_process(context, root_ep, jail_ep, 63, 6322));
        /* jail_ep has cwd=/ (mount 0), chroots into /mnt (mount 1) WITHOUT chdir -> relative lookup must return RANGE! */
        req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 6323, "/mnt");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_STAT, 6324, "src/hello");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        /* Open / (=/mnt) dirfd, then chroot into /sub inside tmpfs -> openat(mnt_fd, "sub") must return RANGE! */
        req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_OPEN, 6325, "/");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_CHROOT, 6326, "/sub");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, jail_ep, MICROS_VFS_MESSAGE_STAT, 6327, "sub");
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = fd;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_RANGE);
        {
            enum micros_vfs_trusted_result det = MICROS_VFS_TRUSTED_BUSY;
            CHECK(micros_vfs_detach(&context->state, jail_ep, &context->fixture.io, &det) == MICROS_VFS_CORE_OK
                  && det == MICROS_VFS_TRUSTED_OK);
        }
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6328, "/mnt");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Finding 9: FIFO opened via read-only bind mount enforces EROFS on fchmod and reports ST_RDONLY on fstatvfs */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_MKFIFO, 6330, "/src/p");
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = mount_wire_request(context, root_ep, 6331, "/src", "/bind", "", MICROS_VFS_MOUNT_BIND | MICROS_VFS_MOUNT_RDONLY, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6332, "/bind/p");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NONBLOCK;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FCHMOD);
        req.descriptor = fd;
        req.mode = 0600;
        CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        {
            struct micros_vfs_statvfs sv = {0};
            uint8_t sbuf[128] = {0};
            g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_WRITE, sbuf, sizeof(sv));
            req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_FSTATVFS);
            req.descriptor = fd;
            req.grant = g;
            req.count = sizeof(sv);
            CHECK(dispatch(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
            memcpy(&sv, vfs_test_fixture_application_bytes(&context->fixture, g), sizeof(sv));
            CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, g));
            CHECK((sv.flag & MICROS_VFS_STATVFS_RDONLY) != 0U);
        }
        /* Busy umount of /bind while FIFO fd opened via /bind is active -> BUSY, and state validates live! */
        CHECK(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6333, "/bind");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6334, "/bind");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Finding 1 & 7: MS_NOSUID suppresses setuid in vfs_spawn_commit_hidden (posix_spawn) & busy umount on staged exec_mount_id */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6340, "/src/suid_bin");
        req.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0755;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        fd = act.descriptor;
        g = vfs_test_fixture_add_application_grant(&context->fixture, root_ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"\x7f" "ELF", 4);
        req = vfs_core_test_request(context, MICROS_VFS_MESSAGE_WRITE);
        req.descriptor = fd;
        req.grant = g;
        req.count = 4;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(fd_call(context, root_ep, MICROS_VFS_MESSAGE_CLOSE, fd, MICROS_VFS_RESULT_OK));
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_CHMOD, 6341, "/src/suid_bin");
        req.mode = MICROS_VFS_MODE_ISUID | 0755U;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        req = mount_wire_request(context, root_ep, 6342, "/src", "/bind", "", MICROS_VFS_MOUNT_BIND | MICROS_VFS_MOUNT_NOSUID, "");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        {
            uint8_t sreq_bytes[MICROS_SPAWN_REQUEST_SIZE_MAX] = {0};
            size_t sreq_size = 0U;
            const char *sargv[1] = {"suid_bin"};
            const struct micros_spawn_descriptor_action sacts[3] = {
                {0, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
                {1, 1, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
                {2, 2, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
            };
            CHECK(micros_spawn_request_build(
                sreq_bytes, sizeof(sreq_bytes),
                "/bind/suid_bin", sargv, 1U, NULL, 0U, sacts, 3U, &sreq_size
            ) == MICROS_SPAWN_REQUEST_BUILD_OK);
            micros_grant_t sg = vfs_test_fixture_add_application_grant(
                &context->fixture, context->state.pm_endpoint, MICROS_GRANT_PERMISSION_READ,
                sreq_bytes, sreq_size
            );
            struct micros_vfs_control_request ctrl = {
                .version = MICROS_VFS_PROTOCOL_VERSION,
                .command = MICROS_VFS_CONTROL_PREPARE_IMAGE,
                .source = context->state.pm_endpoint,
                .reply_token = 6343,
                .lifecycle_token = 6343,
                .semantic_pid = 99,
                .parent_endpoint = root_ep,
                .request_grant = sg,
                .request_size = (uint32_t)sreq_size,
            };
            struct micros_vfs_control_result_action cact = {0};
            CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
            CHECK(vfs_test_fixture_revoke_application_grant(&context->fixture, sg));
            uint64_t img_tok = cact.image_token;
            /* Finding 7: umount("/bind") while spawn has exec_mount_id on /bind MUST return BUSY! */
            req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6344, "/bind");
            CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_BUSY);

            ctrl = (struct micros_vfs_control_request){
                .version = MICROS_VFS_PROTOCOL_VERSION,
                .command = MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS,
                .source = context->state.pm_endpoint,
                .reply_token = 6345,
                .lifecycle_token = 6343,
                .image_token = img_tok,
                .semantic_pid = 99,
            };
            CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
            uint64_t desc_tok = cact.descriptor_token;

            ctrl = (struct micros_vfs_control_request){
                .version = MICROS_VFS_PROTOCOL_VERSION,
                .command = MICROS_VFS_CONTROL_COMMIT_HIDDEN,
                .source = context->state.pm_endpoint,
                .reply_token = 6346,
                .lifecycle_token = 6343,
                .image_token = img_tok,
                .descriptor_token = desc_tok,
                .child_endpoint = jail_ep,
            };
            CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK
                  && cact.image_token == 0U); /* Finding 1: S_ISUID suppressed by MS_NOSUID! */

            ctrl.command = MICROS_VFS_CONTROL_REVERT_HIDDEN;
            ctrl.reply_token = 6347;
            CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
            ctrl.command = MICROS_VFS_CONTROL_ABORT_DESCRIPTORS;
            ctrl.reply_token = 6348;
            ctrl.child_endpoint = 0;
            CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
            ctrl.command = MICROS_VFS_CONTROL_RELEASE_IMAGE;
            ctrl.reply_token = 63481;
            ctrl.descriptor_token = 0;
            CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact) == MICROS_VFS_CORE_OK
                  && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
        }
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6349, "/bind");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    /* Mount another tmpfs at /run and verify QUIESCE blocks MOUNT/UMOUNT and forces read-only */
    req = mount_wire_request(context, root_ep, 6174, "tmpfs", "/run", "tmpfs", MICROS_VFS_MOUNT_NOSUID | MICROS_VFS_MOUNT_NOEXEC, "size=64k");
    CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(context->state.dynamic_mount_count == 1U);
    {
        struct micros_vfs_control_request ctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_QUIESCE,
            .source = context->state.pm_endpoint,
            .reply_token = 6175,
        };
        struct micros_vfs_control_result_action cact = {0};
        CHECK(micros_vfs_handle_control(&context->state, &ctrl, &context->fixture.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
        /* Finding 11b: Quiescing forces dynamic mounts read-only (open + access W_OK) and blocks MOUNT/UMOUNT. */
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_OPEN, 6176, "/run/after_q");
        req.open_flags = MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE;
        req.mode = 0644;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_ACCESS, 6177, "/run");
        req.mode = MICROS_VFS_W_OK;
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        req = mount_wire_request(context, root_ep, 6178, "tmpfs", "/mnt", "tmpfs", 0U, "size=4k");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
        req = path_request(context, root_ep, MICROS_VFS_MESSAGE_UMOUNT, 6179, "/run");
        CHECK(dispatch_and_revoke(context, &req, &act) && act.result == MICROS_VFS_RESULT_READ_ONLY);
    }
    return micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK;
}

bool vfs_core_posix_run(struct vfs_core_test_context *context)
{
    return shared_offset_and_flags(context) && write_fifo_and_last_reader(context)
        && exit_unlinks_waiter(context, false) && exit_unlinks_waiter(context, true)
        && deferred_read_and_eof(context) && pipe_progress_while_console_waits(context)
        && pipe_creation_failure_is_atomic(context) && pipe_queue_checks_selected_links(context)
        && flags_truncate_mutations_and_fsync(context)
        && named_fifo_rendezvous_and_lifecycle(context)
        && fifo_session_reset_and_edge_cases(context)
        && console_interrupt_and_file_pending_test(context)
        && credentials_and_permissions_test(context)
        && pty_pair_lifecycle(context) && pty_overlong_line_delimiter(context)
        && pty_retained_read_lifetime(context) && pty_ordered_output(context)
        && pty_blocking_write_progress(context, false) && pty_blocking_write_progress(context, true)
        && pty_close_order_model(context) && pty_permissions(context) && pty_manager_drain_and_flush(context)
        && pty_session_lifetime(context, true) && pty_session_lifetime(context, false)
        && pty_signal_target_and_flush(context, false) && pty_signal_target_and_flush(context, true)
        && pty_and_console_job_control_flow_winch_test(context)
        && pty_timed_reads_test(context)
        && symlinks_test(context)
        && advisory_record_locks_test(context)
        && advisory_record_locks_randomized_model(context)
        && clofork_and_poll_test(context)
        && map_io_pins_and_pread_pwrite_test(context)
        && write_core_control_test(context)
        && dirfd_at_utimens_fchdir_and_flags_test(context)
        && issue8_ofd_clofork_getdents_fexec_test(context)
        && virtual_dev_and_procfs_test(context)
        && chroot_and_sticky_protections_test(context)
        && rlimit_enforcement_and_proc_limits_test(context)
        && dynamic_mounts_tmpfs_bind_and_security_test(context);
}
