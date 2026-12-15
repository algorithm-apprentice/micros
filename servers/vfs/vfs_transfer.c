#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

enum micros_vfs_core_error vfs_create_backend_grant(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    micros_endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    micros_grant_t *grant,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_backend_grant_result grant_result;
    /* Short controls and NET delegation use client_page while console I/O retains backend_page. */
    enum micros_vfs_page_owner owner =
        local == state->client_page
            && (endpoint == state->tty_endpoint
                || (state->net_endpoint != 0U && endpoint == state->net_endpoint))
        ? state->client_page_owner : state->backend_page_owner;

    if (
        io == NULL
        || io->backend_grant_create == NULL
        || grant == NULL
        || result == NULL
        || owner != MICROS_VFS_PAGE_SYNCHRONOUS
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    grant_result = io->backend_grant_create(
        io->context,
        endpoint,
        local,
        length,
        permission,
        grant
    );
    if (grant_result == MICROS_VFS_BACKEND_GRANT_CAPACITY) {
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    if (grant_result == MICROS_VFS_BACKEND_GRANT_DEAD_ENDPOINT) {
        *result = MICROS_VFS_RESULT_CONN_RESET;
        return MICROS_VFS_CORE_OK;
    }
    if (
        grant_result != MICROS_VFS_BACKEND_GRANT_OK
        || *grant == MICROS_GRANT_NONE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_revoke_backend_grant(
    const struct micros_vfs_io *io,
    micros_grant_t grant
)
{
    if (
        io == NULL
        || io->backend_grant_revoke == NULL
        || grant == MICROS_GRANT_NONE
        || io->backend_grant_revoke(
            io->context,
            grant
        ) != MICROS_VFS_BACKEND_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_copy_application_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_client_result copy_result;
    size_t index;

    if (
        io == NULL
        || io->client_copy == NULL
        || state->client_page_owner != MICROS_VFS_PAGE_FREE
        || request->path_length < 2
        || request->path_length > MICROS_VFS_PATH_MAX
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    copy_result = io->client_copy(
        io->context,
        MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        state->client_page,
        request->path_length
    );
    if (copy_result == MICROS_VFS_CLIENT_REJECTED) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_GRANT;
        return MICROS_VFS_CORE_OK;
    }
    if (copy_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (state->client_page[request->path_length - 1] != 0) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    for (index = 0; index + 1 < request->path_length; ++index) {
        if (state->client_page[index] == 0) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            *result = MICROS_VFS_RESULT_MALFORMED;
            return MICROS_VFS_CORE_OK;
        }
    }
    if (request->type != MICROS_VFS_MESSAGE_OPEN && request->type != MICROS_VFS_MESSAGE_STAT
        && request->type != MICROS_VFS_MESSAGE_ACCESS && request->type != MICROS_VFS_MESSAGE_READLINK
        && request->type != MICROS_VFS_MESSAGE_STATVFS
        && request->type != MICROS_VFS_MESSAGE_UNVEIL) {
        size_t pslot = MICROS_VFS_PROCESS_CAPACITY;
        (void)vfs_find_process(state, request->source, &pslot);
        bool is_console_pty =
            vfs_console_path_selected_for(state, pslot, state->client_page, request->path_length)
            || vfs_pty_path_selected_for(state, pslot, state->client_page, request->path_length)
            || vfs_ctty_path_selected_for(state, pslot, state->client_page, request->path_length);
        bool is_virt = false;

        if (!is_console_pty) {
            is_virt = vfs_virtual_path_is_selected(
                state, pslot, request, state->client_page, request->path_length
            );
        }
        if (is_console_pty || is_virt) {
            if (
                pslot < MICROS_VFS_PROCESS_CAPACITY
                && !vfs_sandbox_check_virtual_path(
                    state, pslot, request, state->client_page, request->path_length,
                    state->active_unveil_req, io, result
                )
            ) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                return MICROS_VFS_CORE_OK;
            }
            bool virt_dir = is_virt && vfs_virtual_path_is_dir(
                state, pslot, request, state->client_page, request->path_length
            );

            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (request->type == MICROS_VFS_MESSAGE_RMDIR) {
                *result = virt_dir ? MICROS_VFS_RESULT_BUSY : MICROS_VFS_RESULT_NOT_DIRECTORY;
            } else if (
                request->type == MICROS_VFS_MESSAGE_SWAPON
                || request->type == MICROS_VFS_MESSAGE_SWAPOFF
            ) {
                *result = MICROS_VFS_RESULT_MALFORMED;
            } else if (
                request->type == MICROS_VFS_MESSAGE_CHDIR
                || request->type == MICROS_VFS_MESSAGE_CHROOT
                || request->type == MICROS_VFS_MESSAGE_UMOUNT
            ) {
                *result = request->type == MICROS_VFS_MESSAGE_UMOUNT
                    ? MICROS_VFS_RESULT_BUSY
                    : (virt_dir ? MICROS_VFS_RESULT_ACCESS : MICROS_VFS_RESULT_NOT_DIRECTORY);
            } else {
                *result = MICROS_VFS_RESULT_ACCESS;
            }
            return MICROS_VFS_CORE_OK;
        }
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_validate_application_range(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    uint32_t permission,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_client_result validate_result;

    if (io == NULL || io->client_validate == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    validate_result = io->client_validate(
        io->context,
        request->source,
        request->grant,
        request->grant_offset,
        request->count,
        permission
    );
    if (validate_result == MICROS_VFS_CLIENT_REJECTED) {
        *result = MICROS_VFS_RESULT_GRANT;
        return MICROS_VFS_CORE_OK;
    }
    if (validate_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}
