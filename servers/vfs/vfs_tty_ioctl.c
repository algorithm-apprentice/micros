#include "servers/vfs/vfs_internal.h"

enum micros_vfs_core_error vfs_copy_tty_control_buffer(
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    enum micros_vfs_client_direction direction, void *buffer, size_t size, struct micros_vfs_result_action *action
)
{
    if (request->count < size || request->count > MICROS_VFS_TRANSFER_MAX || request->grant == 0
        || request->grant == MICROS_GRANT_NONE || request->grant_offset > UINT64_MAX - size) {
        action->result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result result = io->client_copy(
        io->context, direction, request->source, request->grant, request->grant_offset, buffer,
        size
    );

    if (result == MICROS_VFS_CLIENT_REJECTED) {
        action->result = MICROS_VFS_RESULT_GRANT;
    }
    return result == MICROS_VFS_CLIENT_INVARIANT ? MICROS_VFS_CORE_ERROR_INVARIANT : MICROS_VFS_CORE_OK;
}

static enum micros_vfs_result tty_control_result(enum micros_tty_result result)
{
    switch (result) {
    case MICROS_TTY_RESULT_OK:
        return MICROS_VFS_RESULT_OK;
    case MICROS_TTY_RESULT_AGAIN:
        return MICROS_VFS_RESULT_TRY_DRAIN;
    case MICROS_TTY_RESULT_BUSY:
        return MICROS_VFS_RESULT_BUSY;
    case MICROS_TTY_RESULT_MALFORMED:
        return MICROS_VFS_RESULT_MALFORMED;
    case MICROS_TTY_RESULT_GRANT:
    case MICROS_TTY_RESULT_PENDING:
    case MICROS_TTY_RESULT_TIMED_WAIT:
    case MICROS_TTY_RESULT_REQUEST:
    case MICROS_TTY_RESULT_STATE:
    case MICROS_TTY_RESULT_CALLER:
    case MICROS_TTY_RESULT_BAD_VERSION:
    case MICROS_TTY_RESULT_BAD_TYPE:
        return MICROS_VFS_RESULT_IO;
    }
    return MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_core_error exchange_control(
    const struct micros_vfs_io *io,
    const struct micros_vfs_tty_request *request, struct micros_vfs_tty_response *response,
    struct micros_vfs_result_action *action
)
{
    if (vfs_console_call(io, request, response) != MICROS_VFS_CORE_OK
        || response->request_id != request->request_id) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    action->result = tty_control_result(response->result);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error control_attributes(
    struct micros_vfs_state *state, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_tty_request *tty_request,
    struct micros_vfs_result_action *action
)
{
    bool get = tty_request->operation == MICROS_VFS_TTY_GET_TERMIOS;
    struct micros_vfs_tty_response response = {0};
    enum micros_vfs_result grant_result;
    enum micros_vfs_core_error error;

    if (state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (get) {
        error = vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_WRITE, &action->result);
    } else {
        error = vfs_copy_tty_control_buffer(request, io, MICROS_VFS_CLIENT_FROM_APPLICATION, state->client_page,
                                            request->count, action);
    }
    if (error != MICROS_VFS_CORE_OK || action->result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    tty_request->count = request->count;
    error = vfs_create_backend_grant(
        state, io, state->tty_endpoint, state->client_page, request->count,
        get ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ, &tty_request->grant, &grant_result
    );
    if (error != MICROS_VFS_CORE_OK || grant_result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error == MICROS_VFS_CORE_OK) {
            action->result = grant_result;
        }
        return error;
    }
    error = exchange_control(io, tty_request, &response, action);
    enum micros_vfs_core_error revoke = vfs_revoke_backend_grant(io, tty_request->grant);

    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK || revoke != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (get && action->result == MICROS_VFS_RESULT_OK) {
        error = vfs_copy_tty_control_buffer(request, io, MICROS_VFS_CLIENT_TO_APPLICATION, state->client_page,
                                            request->count, action);
        if (error == MICROS_VFS_CORE_OK && action->result == MICROS_VFS_RESULT_OK) {
            action->transferred_count = request->count;
        }
    }
    return error;
}

static enum micros_vfs_core_error control_window(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_tty_request *tty_request,
    struct micros_vfs_result_action *action
)
{
    bool get = tty_request->operation == MICROS_VFS_TTY_GET_WINSIZE;
    struct micros_winsize_wire window;
    struct micros_vfs_tty_response response = {0};
    enum micros_vfs_core_error error;

    if (!get) {
        error = vfs_copy_tty_control_buffer(request, io, MICROS_VFS_CLIENT_FROM_APPLICATION, &window,
                                            sizeof(window), action);
        if (error != MICROS_VFS_CORE_OK || action->result != MICROS_VFS_RESULT_OK) {
            return error;
        }
        tty_request->count = micros_winsize_pack(&window);
    }
    error = exchange_control(io, tty_request, &response, action);
    if (get && error == MICROS_VFS_CORE_OK && action->result == MICROS_VFS_RESULT_OK) {
        window = micros_winsize_unpack(response.transferred_count);
        error = vfs_copy_tty_control_buffer(request, io, MICROS_VFS_CLIENT_TO_APPLICATION, &window,
                                            sizeof(window), action);
        if (error == MICROS_VFS_CORE_OK && action->result == MICROS_VFS_RESULT_OK) {
            action->transferred_count = sizeof(window);
        }
    }
    return error;
}

enum micros_vfs_core_error vfs_tty_handle_ioctl(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    static const uint8_t name[] = "/dev/console";
    struct micros_vfs_open_file *file;
    size_t open_slot;
    enum micros_vfs_result result = vfs_resolve_descriptor(state, process_slot, request->descriptor,
                                                           &open_slot, &file);
    /* Controls complete synchronously and never occupy the data request slots. */
    struct micros_vfs_tty_request tty_request = {.request_id = UINT64_MAX};
    size_t size = 0;

    vfs_prepare_result(request, result, action);
    if (result != MICROS_VFS_RESULT_OK) {
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_kind_is_pty(file->kind)) {
        return vfs_pty_ioctl(state, process_slot, file, request, io, action);
    }
    if (request->command == MICROS_VFS_TTY_IOCTL_GRANTPT || request->command == MICROS_VFS_TTY_IOCTL_UNLOCKPT
        || request->command == MICROS_VFS_TTY_IOCTL_PTSNAME) {
        action->result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (file->kind != MICROS_VFS_OBJECT_CONSOLE) {
        action->result = MICROS_VFS_RESULT_NOT_TTY;
        return MICROS_VFS_CORE_OK;
    }
    switch ((enum micros_vfs_tty_ioctl_command)request->command) {
    case MICROS_VFS_TTY_IOCTL_TCGETS:
        tty_request.operation = MICROS_VFS_TTY_GET_TERMIOS;
        size = sizeof(struct micros_termios_wire);
        break;
    case MICROS_VFS_TTY_IOCTL_TCSETS:
    case MICROS_VFS_TTY_IOCTL_TCSETSW:
    case MICROS_VFS_TTY_IOCTL_TCSETSF:
        tty_request.operation = MICROS_VFS_TTY_SET_TERMIOS;
        tty_request.flags = request->command - MICROS_VFS_TTY_IOCTL_TCSETS;
        size = sizeof(struct micros_termios_wire);
        break;
    case MICROS_VFS_TTY_IOCTL_TCFLSH:
        tty_request.operation = MICROS_VFS_TTY_FLUSH;
        if (request->grant_offset > MICROS_TERMIOS_TCIOFLUSH) {
            action->result = MICROS_VFS_RESULT_MALFORMED;
            return MICROS_VFS_CORE_OK;
        }
        tty_request.flags = (uint32_t)request->grant_offset;
        break;
    case MICROS_VFS_TTY_IOCTL_TCDRAIN:
        tty_request.operation = MICROS_VFS_TTY_DRAIN;
        break;
    case MICROS_VFS_TTY_IOCTL_TIOCGWINSZ:
    case MICROS_VFS_TTY_IOCTL_TIOCSWINSZ:
        tty_request.operation = request->command == MICROS_VFS_TTY_IOCTL_TIOCGWINSZ
            ? MICROS_VFS_TTY_GET_WINSIZE : MICROS_VFS_TTY_SET_WINSIZE;
        size = sizeof(struct micros_winsize_wire);
        break;
    case MICROS_VFS_TTY_IOCTL_TTYNAME:
        size = request->count;
        if (size < sizeof(name)) {
            action->result = MICROS_VFS_RESULT_RANGE;
            return MICROS_VFS_CORE_OK;
        }
        break;
    case MICROS_VFS_TTY_IOCTL_TCGETSID:
        break;
    default:
        action->result = MICROS_VFS_RESULT_NOT_SUPPORTED;
        return MICROS_VFS_CORE_OK;
    }
    if (size != request->count || size > MICROS_VFS_TRANSFER_MAX
        || (size != 0 && (request->grant == 0 || request->grant == MICROS_GRANT_NONE
                         || request->grant_offset > UINT64_MAX - size))
        || (size == 0 && (request->grant != 0
                         || (request->command != MICROS_VFS_TTY_IOCTL_TCFLSH && request->grant_offset != 0)))) {
        action->result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (request->command == MICROS_VFS_TTY_IOCTL_TTYNAME) {
        char buffer[sizeof(name)] = "/dev/console";

        enum micros_vfs_core_error error = vfs_copy_tty_control_buffer(
            request, io, MICROS_VFS_CLIENT_TO_APPLICATION, buffer, sizeof(buffer), action
        );

        if (error == MICROS_VFS_CORE_OK && action->result == MICROS_VFS_RESULT_OK) {
            action->transferred_count = sizeof(buffer);
        }
        return error;
    }
    if (request->command == MICROS_VFS_TTY_IOCTL_TCGETSID) {
        const struct micros_vfs_process_record *process = &state->processes[process_slot];

        if (!process->has_ctty || state->ctty_sid == 0 || process->sid != state->ctty_sid) {
            action->result = MICROS_VFS_RESULT_NOT_TTY;
        } else {
            action->position = state->ctty_sid;
        }
        return MICROS_VFS_CORE_OK;
    }
    if (tty_request.operation == MICROS_VFS_TTY_GET_TERMIOS || tty_request.operation == MICROS_VFS_TTY_SET_TERMIOS) {
        return control_attributes(state, request, io, &tty_request, action);
    }
    if (tty_request.operation == MICROS_VFS_TTY_GET_WINSIZE || tty_request.operation == MICROS_VFS_TTY_SET_WINSIZE) {
        return control_window(request, io, &tty_request, action);
    }
    struct micros_vfs_tty_response response = {0};

    return exchange_control(io, &tty_request, &response, action);
}
