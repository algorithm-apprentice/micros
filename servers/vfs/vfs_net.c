#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

static uint32_t vnet_rd32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void vnet_wr32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static uint8_t vnet_fd_flags(uint32_t flags)
{
    return (uint8_t)(
        ((flags & MICROS_VFS_SOCK_FLAG_CLOEXEC) != 0 ? MICROS_VFS_FD_CLOEXEC : 0U)
        | ((flags & MICROS_VFS_SOCK_FLAG_CLOFORK) != 0 ? MICROS_VFS_FD_CLOFORK : 0U)
    );
}

static uint16_t vnet_open_flags(uint32_t flags)
{
    return (uint16_t)(
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
        | ((flags & MICROS_VFS_SOCK_FLAG_NONBLOCK) != 0 ? MICROS_VFS_OPEN_NONBLOCK : 0U)
    );
}

static bool vnet_find_free_sock(const struct micros_vfs_state *state, size_t *slot_out)
{
    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
        if (state->sockets[i].state == MICROS_VFS_SOCK_FREE) {
            *slot_out = i;
            return true;
        }
    }
    return false;
}

bool vfs_net_is_active(
    const struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    return state != NULL
        && state->net_endpoint != 0U
        && io != NULL
        && io->net_call != NULL;
}

static enum micros_vfs_core_error vnet_try_rotate(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool *rotated_out
)
{
    if (rotated_out != NULL) {
        *rotated_out = false;
    }
    if (io != NULL && io->net_refresh_endpoint != NULL) {
        micros_endpoint_t new_ep = io->net_refresh_endpoint(io->context, true);

        if (
            new_ep != 0U
            && new_ep != MICROS_ENDPOINT_NONE
            && new_ep != state->net_endpoint
        ) {
            if (rotated_out != NULL) {
                *rotated_out = true;
            }
            return micros_vfs_handle_net_endpoint_rotated(state, new_ep, io);
        }
    }
    return micros_vfs_reset_net_sockets(state, io);
}

static enum micros_vfs_core_error vnet_exchange(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint32_t cmd,
    uint32_t handle,
    uint32_t arg0,
    uint32_t arg1,
    uint32_t grant_perm,
    uint32_t grant_len,
    enum micros_vfs_result *res_out,
    uint32_t *v0_out,
    uint32_t *v1_out
)
{
    int max_attempts = (cmd == MICROS_NET_SOCK_CREATE) ? 2 : 1;

    *res_out = MICROS_VFS_RESULT_IO;
    if (v0_out != NULL) {
        *v0_out = 0U;
    }
    if (v1_out != NULL) {
        *v1_out = 0U;
    }
    if (!vfs_net_is_active(state, io)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }

    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        struct micros_ipc_message msg;
        micros_grant_t grant = MICROS_GRANT_NONE;
        enum micros_vfs_result gres = MICROS_VFS_RESULT_OK;

        if (grant_perm != 0U) {
            if (grant_len == 0U || grant_len > MICROS_VFS_TRANSFER_MAX) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            enum micros_vfs_core_error gerr = vfs_create_backend_grant(
                state, io, state->net_endpoint, state->client_page, grant_len, grant_perm, &grant, &gres
            );

            if (gerr != MICROS_VFS_CORE_OK) {
                return gerr;
            }
            if (gres == MICROS_VFS_RESULT_CONN_RESET) {
                bool rotated = false;
                enum micros_vfs_core_error rerr = vnet_try_rotate(state, io, &rotated);

                if (rerr != MICROS_VFS_CORE_OK) {
                    return rerr;
                }
                if (cmd == MICROS_NET_SOCK_CREATE && rotated && attempt + 1 < max_attempts) {
                    continue;
                }
                *res_out = MICROS_VFS_RESULT_CONN_RESET;
                return MICROS_VFS_CORE_OK;
            }
            if (gres != MICROS_VFS_RESULT_OK) {
                *res_out = gres;
                return MICROS_VFS_CORE_OK;
            }
        }

        vfs_zero_bytes(&msg, sizeof(msg));
        msg.type = MICROS_NET_MESSAGE_SOCKET;
        vnet_wr32_le(&msg.payload[0], MICROS_NET_PROTOCOL_VERSION);
        vnet_wr32_le(&msg.payload[4], cmd);
        vnet_wr32_le(&msg.payload[8], handle);
        vnet_wr32_le(&msg.payload[12], arg0);
        vnet_wr32_le(&msg.payload[16], arg1);
        vnet_wr32_le(&msg.payload[20], grant);
        vnet_wr32_le(&msg.payload[24], grant_len);

        bool ok = io->net_call(io->context, &msg);

        if (grant != MICROS_GRANT_NONE) {
            if (ok) {
                if (vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
            } else {
                /* When NET dies mid-call, kernel reincarnation cancels its grants before waking VFS. */
                (void)vfs_revoke_backend_grant(io, grant);
            }
        }
        if (!ok) {
            bool rotated = false;
            enum micros_vfs_core_error rerr = vnet_try_rotate(state, io, &rotated);

            if (rerr != MICROS_VFS_CORE_OK) {
                return rerr;
            }
            if (cmd == MICROS_NET_SOCK_CREATE && rotated && attempt + 1 < max_attempts) {
                continue;
            }
            *res_out = MICROS_VFS_RESULT_CONN_RESET;
            return MICROS_VFS_CORE_OK;
        }
        if (msg.type != MICROS_NET_MESSAGE_RESULT
            || vnet_rd32_le(&msg.payload[0]) != MICROS_NET_PROTOCOL_VERSION) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *res_out = (enum micros_vfs_result)(int32_t)vnet_rd32_le(&msg.payload[4]);
        if (v0_out != NULL) {
            *v0_out = vnet_rd32_le(&msg.payload[8]);
        }
        if (v1_out != NULL) {
            *v1_out = vnet_rd32_le(&msg.payload[12]);
        }
        return MICROS_VFS_CORE_OK;
    }
    *res_out = MICROS_VFS_RESULT_CONN_RESET;
    return MICROS_VFS_CORE_OK;
}

static void vnet_close_handle(
    const struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint32_t handle
)
{
    struct micros_ipc_message msg;

    if (!vfs_net_is_active(state, io) || handle == 0U) {
        return;
    }
    vfs_zero_bytes(&msg, sizeof(msg));
    msg.type = MICROS_NET_MESSAGE_CLOSE;
    vnet_wr32_le(&msg.payload[0], MICROS_NET_PROTOCOL_VERSION);
    vnet_wr32_le(&msg.payload[4], handle);
    (void)io->net_call(io->context, &msg);
}

static void vnet_init_vfs_slot(
    struct micros_vfs_socket *s,
    uint8_t domain,
    uint8_t sock_type,
    uint8_t protocol,
    uint32_t net_handle,
    uint16_t poll_mask
)
{
    vfs_zero_bytes(s, sizeof(*s));
    s->state = MICROS_VFS_SOCK_UNBOUND;
    s->domain = domain;
    s->sock_type = sock_type;
    s->protocol = protocol;
    s->net_handle = net_handle;
    s->net_poll_mask = poll_mask;
    s->open_refs = 1U;
    s->sndbuf = MICROS_VFS_SOCKET_BUF_SIZE;
    s->rcvbuf = MICROS_VFS_SOCKET_BUF_SIZE;
}

enum micros_vfs_core_error vfs_net_handle_create(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint32_t domain = request->descriptor;
    uint32_t sock_type = request->argument & MICROS_VFS_SOCK_TYPE_MASK;
    uint32_t flags = request->argument & MICROS_VFS_SOCK_FLAGS_MASK;
    uint32_t proto = (request->argument >> 16) & UINT32_C(0xffff);
    size_t fd = 0U;
    size_t file_slot = 0U;
    size_t sock_slot = 0U;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    uint32_t new_h = 0U;
    uint32_t v1 = 0U;

    if (
        request->grant != 0
        || request->grant_offset != 0
        || request->count != 0
        || (request->argument & ~(MICROS_VFS_SOCK_TYPE_MASK | MICROS_VFS_SOCK_FLAGS_MASK
                                  | UINT32_C(0xffff0000))) != 0
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (proto > 255U) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_PROTO_NO_SUPPORT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_descriptor(state, process_slot, 0, &fd)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_open_files(state, 1, &file_slot)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OPEN_FILE_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vnet_find_free_sock(state, &sock_slot)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_BUFS, action);
        return MICROS_VFS_CORE_OK;
    }
    uint32_t arg0 = (sock_type & 0xffU)
        | ((proto & 0xffU) << 16)
        | (proc->euid == 0U ? 0x8000U : 0U);
    uint8_t caller_net_ns = state->container[process_slot].net_ns;
    enum micros_vfs_core_error err = vnet_exchange(
        state, io, MICROS_NET_SOCK_CREATE, domain, arg0, caller_net_ns, 0U, 0U, &res, &new_h, &v1
    );

    if (err != MICROS_VFS_CORE_OK) {
        return err;
    }
    if (res != MICROS_VFS_RESULT_OK || new_h == 0U) {
        vfs_prepare_result(request, res != MICROS_VFS_RESULT_OK ? res : MICROS_VFS_RESULT_NO_BUFS, action);
        return MICROS_VFS_CORE_OK;
    }
    uint8_t resolved_proto = (uint8_t)proto;

    if (resolved_proto == 0U) {
        resolved_proto = (sock_type == MICROS_VFS_SOCK_STREAM)
            ? MICROS_VFS_IPPROTO_TCP
            : (sock_type == MICROS_VFS_SOCK_DGRAM ? MICROS_VFS_IPPROTO_UDP : 0U);
    }
    vnet_init_vfs_slot(
        &state->sockets[sock_slot],
        (uint8_t)domain,
        (uint8_t)sock_type,
        resolved_proto,
        new_h,
        (uint16_t)(v1 >> 16)
    );
    state->sockets[sock_slot].net_ns = caller_net_ns;
    state->open_files[file_slot] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE,
        .kind = MICROS_VFS_OBJECT_SOCKET,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = vnet_open_flags(flags),
        .reference_count = 1U,
        .socket = (uint16_t)(sock_slot + 1U),
    };
    proc->descriptors[fd] = (uint16_t)(file_slot + 1U);
    proc->descriptor_flags[fd] = vnet_fd_flags(flags);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)fd;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error vnet_try_accept(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *sock,
    uint32_t accept_flags,
    micros_endpoint_t app_ep,
    micros_grant_t app_grant,
    uint64_t app_offset,
    uint32_t app_count,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *res_out,
    uint32_t *new_fd_out
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    size_t new_fd = 0U;
    size_t new_file = 0U;
    size_t new_sock = 0U;
    uint32_t child_h = 0U;
    uint32_t v1 = 0U;

    *res_out = MICROS_VFS_RESULT_OK;
    *new_fd_out = 0U;
    if (!vfs_find_free_descriptor(state, process_slot, 0, &new_fd)) {
        *res_out = MICROS_VFS_RESULT_DESCRIPTOR_LIMIT;
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_open_files(state, 1, &new_file)) {
        *res_out = MICROS_VFS_RESULT_OPEN_FILE_LIMIT;
        return MICROS_VFS_CORE_OK;
    }
    if (!vnet_find_free_sock(state, &new_sock)) {
        *res_out = MICROS_VFS_RESULT_NO_BUFS;
        return MICROS_VFS_CORE_OK;
    }
    if (app_grant != 0 && app_count == sizeof(struct micros_vfs_socket_wire)) {
        if (io->client_validate == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        enum micros_vfs_client_result vr = io->client_validate(
            io->context,
            app_ep,
            app_grant,
            app_offset,
            sizeof(struct micros_vfs_socket_wire),
            MICROS_GRANT_PERMISSION_WRITE
        );

        if (vr == MICROS_VFS_CLIENT_REJECTED) {
            *res_out = MICROS_VFS_RESULT_GRANT;
            return MICROS_VFS_CORE_OK;
        }
        if (vr != MICROS_VFS_CLIENT_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    enum micros_vfs_core_error err = vnet_exchange(
        state,
        io,
        MICROS_NET_SOCK_ACCEPT,
        sock->net_handle,
        0U,
        0U,
        MICROS_GRANT_PERMISSION_WRITE,
        sizeof(struct micros_vfs_socket_wire),
        res_out,
        &child_h,
        &v1
    );

    if (err != MICROS_VFS_CORE_OK) {
        return err;
    }
    if (*res_out != MICROS_VFS_RESULT_OK) {
        if (sock->net_reset == 0U) {
            sock->net_poll_mask = (uint16_t)(v1 >> 16);
        }
        return MICROS_VFS_CORE_OK;
    }
    sock->net_poll_mask = (uint16_t)(v1 & UINT32_C(0xffff));
    if (app_grant != 0 && app_count == sizeof(struct micros_vfs_socket_wire)) {
        enum micros_vfs_client_result cr = io->client_copy(
            io->context,
            MICROS_VFS_CLIENT_TO_APPLICATION,
            app_ep,
            app_grant,
            app_offset,
            state->client_page,
            sizeof(struct micros_vfs_socket_wire)
        );

        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            vnet_close_handle(state, io, child_h);
            *res_out = MICROS_VFS_RESULT_GRANT;
            return MICROS_VFS_CORE_OK;
        }
        if (cr != MICROS_VFS_CLIENT_OK) {
            vnet_close_handle(state, io, child_h);
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    vnet_init_vfs_slot(
        &state->sockets[new_sock],
        sock->domain,
        sock->sock_type,
        sock->protocol,
        child_h,
        (uint16_t)(v1 >> 16)
    );
    state->sockets[new_sock].net_ns = sock->net_ns;
    state->sockets[new_sock].state = MICROS_VFS_SOCK_CONNECTED;
    state->open_files[new_file] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE,
        .kind = MICROS_VFS_OBJECT_SOCKET,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = vnet_open_flags(accept_flags),
        .reference_count = 1U,
        .socket = (uint16_t)(new_sock + 1U),
    };
    proc->descriptors[new_fd] = (uint16_t)(new_file + 1U);
    proc->descriptor_flags[new_fd] = vnet_fd_flags(accept_flags);
    *new_fd_out = (uint32_t)new_fd;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error vnet_try_send_buf(
    struct micros_vfs_state *state,
    struct micros_vfs_socket *sock,
    uint32_t msg_flags,
    uint32_t payload_len,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *res_out,
    uint32_t *sent_out
)
{
    uint32_t v1 = 0U;
    enum micros_vfs_core_error err = vnet_exchange(
        state,
        io,
        MICROS_NET_SOCK_SEND,
        sock->net_handle,
        msg_flags,
        payload_len,
        MICROS_GRANT_PERMISSION_READ,
        MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + payload_len,
        res_out,
        sent_out,
        &v1
    );

    if (err == MICROS_VFS_CORE_OK && sock->net_reset == 0U) {
        sock->net_poll_mask = (uint16_t)(v1 >> 16);
    }
    return err;
}

static enum micros_vfs_core_error vnet_try_recv_buf(
    struct micros_vfs_state *state,
    struct micros_vfs_socket *sock,
    uint32_t msg_flags,
    uint32_t cap,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *res_out,
    uint32_t *got_out
)
{
    uint32_t v1 = 0U;
    enum micros_vfs_core_error err = vnet_exchange(
        state,
        io,
        MICROS_NET_SOCK_RECV,
        sock->net_handle,
        msg_flags,
        cap,
        MICROS_GRANT_PERMISSION_WRITE,
        MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + cap,
        res_out,
        got_out,
        &v1
    );

    if (err == MICROS_VFS_CORE_OK && sock->net_reset == 0U) {
        sock->net_poll_mask = (uint16_t)(v1 >> 16);
    }
    return err;
}

enum micros_vfs_core_error vfs_net_handle_socket(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    struct micros_vfs_socket *sock,
    uint16_t sock_ref,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    uint32_t v0 = 0U;
    uint32_t v1 = 0U;
    enum micros_vfs_core_error err;
    bool nonblock = (open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0;

    if (state->client_page_owner != MICROS_VFS_PAGE_FREE || io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (sock->net_reset != 0U) {
        if (
            request->command == MICROS_VFS_SOCKET_GETSOCKOPT
            && (request->argument >> 16) == MICROS_VFS_SOL_SOCKET
            && (request->argument & UINT32_C(0xffff)) == MICROS_VFS_SO_ERROR
            && request->grant != 0
            && request->count == sizeof(struct micros_vfs_socket_wire)
        ) {
            struct micros_vfs_socket_wire wire;

            vfs_zero_bytes(&wire, sizeof(wire));
            wire.opt_val[0] = (uint32_t)sock->so_error;
            sock->so_error = 0;
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                request->source, request->grant, request->grant_offset,
                (uint8_t *)&wire, sizeof(wire)
            );
            vfs_prepare_result(
                request,
                cr == MICROS_VFS_CLIENT_OK ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_GRANT,
                action
            );
            return cr == MICROS_VFS_CLIENT_INVARIANT
                ? MICROS_VFS_CORE_ERROR_INVARIANT : MICROS_VFS_CORE_OK;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_CONN_RESET, action);
        return MICROS_VFS_CORE_OK;
    }

    switch ((enum micros_vfs_socket_command)request->command) {
    case MICROS_VFS_SOCKET_BIND: {
        if (request->argument != 0 || request->grant == 0
            || request->count != sizeof(struct micros_vfs_socket_wire)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->client_page, sizeof(struct micros_vfs_socket_wire)
        );
        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        err = vnet_exchange(
            state, io, MICROS_NET_SOCK_BIND, sock->net_handle, 0U, 0U,
            MICROS_GRANT_PERMISSION_READ, sizeof(struct micros_vfs_socket_wire), &res, &v0, &v1
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (err != MICROS_VFS_CORE_OK) return err;
        if (res == MICROS_VFS_RESULT_OK) {
            sock->state = MICROS_VFS_SOCK_BOUND;
            sock->net_poll_mask = (uint16_t)(v1 >> 16);
        }
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_LISTEN: {
        if (request->grant != 0 || request->grant_offset != 0 || request->count != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        err = vnet_exchange(
            state, io, MICROS_NET_SOCK_LISTEN, sock->net_handle, request->argument, 0U,
            0U, 0U, &res, &v0, &v1
        );
        if (err != MICROS_VFS_CORE_OK) return err;
        if (res == MICROS_VFS_RESULT_OK) {
            sock->state = MICROS_VFS_SOCK_LISTENING;
            sock->net_poll_mask = (uint16_t)(v1 >> 16);
        }
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_ACCEPT: {
        uint32_t accept_flags = request->argument;
        uint32_t new_fd = 0U;

        if ((accept_flags & ~MICROS_VFS_SOCK_FLAGS_MASK) != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (request->grant != 0) {
            if (request->count != sizeof(struct micros_vfs_socket_wire)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
                return MICROS_VFS_CORE_OK;
            }
        } else if (request->count != 0 || request->grant_offset != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        err = vnet_try_accept(
            state, process_slot, sock, accept_flags,
            request->source, request->grant, request->grant_offset, request->count,
            io, &res, &new_fd
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (err != MICROS_VFS_CORE_OK) return err;
        if (res == MICROS_VFS_RESULT_AGAIN && !nonblock) {
            if (state->pending.endpoint == request->source) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                return MICROS_VFS_CORE_OK;
            }
            struct micros_vfs_socket_waiter waiter = {
                .reply_token = request->reply_token,
                .grant_offset = request->grant_offset,
                .endpoint = request->source,
                .grant = request->grant,
                .count = request->count,
                .msg_flags = accept_flags,
                .req_type = MICROS_VFS_MESSAGE_SOCKET,
                .socket = sock_ref,
                .descriptor = (uint16_t)request->descriptor,
                .op = MICROS_VFS_SOCK_WAIT_ACCEPT,
                .fd_flags = vnet_fd_flags(accept_flags),
            };
            vfs_socket_enqueue_waiter(state, process_slot, sock_ref, false, &waiter);
            vfs_zero_bytes(action, sizeof(*action));
            return MICROS_VFS_CORE_OK;
        }
        vfs_prepare_result(request, res, action);
        if (res == MICROS_VFS_RESULT_OK) {
            action->descriptor = new_fd;
        }
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_CONNECT: {
        if (request->argument != 0 || request->grant == 0
            || request->count != sizeof(struct micros_vfs_socket_wire)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->client_page, sizeof(struct micros_vfs_socket_wire)
        );
        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        err = vnet_exchange(
            state, io, MICROS_NET_SOCK_CONNECT, sock->net_handle, nonblock ? 1U : 0U, 0U,
            MICROS_GRANT_PERMISSION_READ, sizeof(struct micros_vfs_socket_wire), &res, &v0, &v1
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (err != MICROS_VFS_CORE_OK) return err;
        if (sock->net_reset == 0U) {
            sock->net_poll_mask = (uint16_t)(v1 >> 16);
        }
        if (res == MICROS_VFS_RESULT_OK) {
            sock->state = MICROS_VFS_SOCK_CONNECTED;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        if (res == MICROS_VFS_RESULT_IN_PROGRESS) {
            sock->state = MICROS_VFS_SOCK_CONNECTING;
            vfs_prepare_result(request, MICROS_VFS_RESULT_IN_PROGRESS, action);
            return MICROS_VFS_CORE_OK;
        }
        if (res == MICROS_VFS_RESULT_AGAIN && !nonblock) {
            if (state->pending.endpoint == request->source) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                return MICROS_VFS_CORE_OK;
            }
            sock->state = MICROS_VFS_SOCK_CONNECTING;
            struct micros_vfs_socket_waiter waiter = {
                .reply_token = request->reply_token,
                .endpoint = request->source,
                .req_type = MICROS_VFS_MESSAGE_SOCKET,
                .socket = sock_ref,
                .descriptor = (uint16_t)request->descriptor,
                .op = MICROS_VFS_SOCK_WAIT_CONNECT,
            };
            vfs_socket_enqueue_waiter(state, process_slot, sock_ref, true, &waiter);
            vfs_zero_bytes(action, sizeof(*action));
            return MICROS_VFS_CORE_OK;
        }
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_SEND: {
        uint32_t msg_flags = request->argument;
        bool nb = nonblock || (msg_flags & MICROS_VFS_MSG_DONTWAIT) != 0;

        if ((msg_flags & ~MICROS_VFS_MSG_SEND_MASK) != 0
            || request->grant == 0 || request->grant == MICROS_GRANT_NONE
            || request->count < MICROS_VFS_SOCKET_WIRE_HEADER_SIZE
            || request->count > MICROS_VFS_TRANSFER_MAX) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->client_page, request->count
        );
        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        const struct micros_vfs_socket_wire *wire =
            (const struct micros_vfs_socket_wire *)state->client_page;
        uint32_t payload_len = wire->data_len;

        if (payload_len > request->count - MICROS_VFS_SOCKET_WIRE_HEADER_SIZE) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (wire->fd_count > 0U) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (!vfs_sandbox_check_sendto(
                state, process_slot, sock->domain, sock->sock_type,
                wire->addr.family, io, &res
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, res, action);
            return MICROS_VFS_CORE_OK;
        }
        err = vnet_try_send_buf(state, sock, msg_flags, payload_len, io, &res, &v0);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (err != MICROS_VFS_CORE_OK) return err;
        if (res == MICROS_VFS_RESULT_AGAIN && !nb) {
            if (state->pending.endpoint == request->source) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                return MICROS_VFS_CORE_OK;
            }
            struct micros_vfs_socket_waiter waiter = {
                .reply_token = request->reply_token,
                .grant_offset = request->grant_offset,
                .endpoint = request->source,
                .grant = request->grant,
                .count = request->count,
                .msg_flags = msg_flags,
                .req_type = MICROS_VFS_MESSAGE_SOCKET,
                .socket = sock_ref,
                .descriptor = (uint16_t)request->descriptor,
                .op = MICROS_VFS_SOCK_WAIT_SEND,
            };
            vfs_socket_enqueue_waiter(state, process_slot, sock_ref, true, &waiter);
            vfs_zero_bytes(action, sizeof(*action));
            return MICROS_VFS_CORE_OK;
        }
        vfs_prepare_result(request, res, action);
        if (res == MICROS_VFS_RESULT_OK) {
            action->transferred_count = v0;
        }
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_RECV: {
        uint32_t msg_flags = request->argument & UINT32_C(0xffff);
        uint32_t max_fds = (request->argument >> 16) & UINT32_C(0xff);
        bool nb = nonblock || (msg_flags & MICROS_VFS_MSG_DONTWAIT) != 0;
        enum micros_vfs_result val_res = MICROS_VFS_RESULT_OK;

        if ((request->argument >> 24) != 0U
            || max_fds > MICROS_VFS_SOCKET_SCM_RIGHTS_MAX
            || (msg_flags & ~MICROS_VFS_MSG_RECV_MASK) != 0
            || request->grant == 0 || request->grant == MICROS_GRANT_NONE
            || request->count < MICROS_VFS_SOCKET_WIRE_HEADER_SIZE
            || request->count > MICROS_VFS_TRANSFER_MAX) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (
            vfs_validate_application_range(
                request, io, MICROS_GRANT_PERMISSION_WRITE, &val_res
            ) != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (val_res != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, val_res, action);
            return MICROS_VFS_CORE_OK;
        }
        uint32_t cap = request->count - MICROS_VFS_SOCKET_WIRE_HEADER_SIZE;

        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        err = vnet_try_recv_buf(state, sock, msg_flags, cap, io, &res, &v0);
        if (err != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return err;
        }
        if (res == MICROS_VFS_RESULT_AGAIN && !nb) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (state->pending.endpoint == request->source) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                return MICROS_VFS_CORE_OK;
            }
            struct micros_vfs_socket_waiter waiter = {
                .reply_token = request->reply_token,
                .grant_offset = request->grant_offset,
                .endpoint = request->source,
                .grant = request->grant,
                .count = request->count,
                .msg_flags = msg_flags,
                .req_type = MICROS_VFS_MESSAGE_SOCKET,
                .socket = sock_ref,
                .descriptor = (uint16_t)request->descriptor,
                .op = MICROS_VFS_SOCK_WAIT_RECV,
            };
            vfs_socket_enqueue_waiter(state, process_slot, sock_ref, false, &waiter);
            vfs_zero_bytes(action, sizeof(*action));
            return MICROS_VFS_CORE_OK;
        }
        if (res == MICROS_VFS_RESULT_OK) {
            uint32_t copy_bytes = v0 < cap ? v0 : cap;
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                request->source, request->grant, request->grant_offset,
                state->client_page, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + copy_bytes
            );

            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            if (cr != MICROS_VFS_CLIENT_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = v0;
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_SHUTDOWN: {
        if (request->grant != 0 || request->grant_offset != 0 || request->count != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        err = vnet_exchange(
            state, io, MICROS_NET_SOCK_SHUTDOWN, sock->net_handle, request->argument, 0U,
            0U, 0U, &res, &v0, &v1
        );
        if (err != MICROS_VFS_CORE_OK) return err;
        if (sock->net_reset == 0U) {
            sock->net_poll_mask = (uint16_t)(v1 >> 16);
        }
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_GETSOCKNAME:
    case MICROS_VFS_SOCKET_GETPEERNAME: {
        uint32_t cmd = request->command == MICROS_VFS_SOCKET_GETSOCKNAME
            ? MICROS_NET_SOCK_GETSOCKNAME : MICROS_NET_SOCK_GETPEERNAME;

        if (request->argument != 0 || request->grant == 0
            || request->count != sizeof(struct micros_vfs_socket_wire)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        err = vnet_exchange(
            state, io, cmd, sock->net_handle, 0U, 0U,
            MICROS_GRANT_PERMISSION_WRITE, sizeof(struct micros_vfs_socket_wire), &res, &v0, &v1
        );
        if (err != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return err;
        }
        if (res == MICROS_VFS_RESULT_OK) {
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                request->source, request->grant, request->grant_offset,
                state->client_page, sizeof(struct micros_vfs_socket_wire)
            );
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            if (cr != MICROS_VFS_CLIENT_OK) return MICROS_VFS_CORE_ERROR_INVARIANT;
        } else {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
        }
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_GETSOCKOPT: {
        uint32_t level = request->argument >> 16;
        uint32_t opt = request->argument & UINT32_C(0xffff);

        if (request->grant == 0 || request->count != sizeof(struct micros_vfs_socket_wire)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (level == MICROS_VFS_SOL_SOCKET
            && (opt == MICROS_VFS_SO_RCVTIMEO || opt == MICROS_VFS_SO_SNDTIMEO
                || opt == MICROS_VFS_SO_LINGER || opt == MICROS_VFS_SO_KEEPALIVE)) {
            struct micros_vfs_socket_wire wire;

            vfs_zero_bytes(&wire, sizeof(wire));
            if (opt == MICROS_VFS_SO_RCVTIMEO) {
                wire.opt_val[0] = (uint32_t)sock->rcvtimeo_sec;
                wire.opt_val[1] = (uint32_t)(sock->rcvtimeo_sec >> 32);
                wire.opt_val[2] = (uint32_t)sock->rcvtimeo_usec;
                wire.opt_val[3] = (uint32_t)(sock->rcvtimeo_usec >> 32);
            } else if (opt == MICROS_VFS_SO_SNDTIMEO) {
                wire.opt_val[0] = (uint32_t)sock->sndtimeo_sec;
                wire.opt_val[1] = (uint32_t)(sock->sndtimeo_sec >> 32);
                wire.opt_val[2] = (uint32_t)sock->sndtimeo_usec;
                wire.opt_val[3] = (uint32_t)(sock->sndtimeo_usec >> 32);
            } else if (opt == MICROS_VFS_SO_LINGER) {
                wire.opt_val[0] = sock->linger_onoff;
                wire.opt_val[1] = sock->linger_sec;
            } else {
                wire.opt_val[0] = sock->keepalive;
            }
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                request->source, request->grant, request->grant_offset,
                (uint8_t *)&wire, sizeof(wire)
            );
            vfs_prepare_result(
                request,
                cr == MICROS_VFS_CLIENT_OK ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_GRANT,
                action
            );
            return cr == MICROS_VFS_CLIENT_INVARIANT
                ? MICROS_VFS_CORE_ERROR_INVARIANT : MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        err = vnet_exchange(
            state, io, MICROS_NET_SOCK_GETSOCKOPT, sock->net_handle, level, opt,
            MICROS_GRANT_PERMISSION_WRITE, sizeof(struct micros_vfs_socket_wire), &res, &v0, &v1
        );
        if (err != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return err;
        }
        if (res == MICROS_VFS_RESULT_OK) {
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                request->source, request->grant, request->grant_offset,
                state->client_page, sizeof(struct micros_vfs_socket_wire)
            );
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            if (cr != MICROS_VFS_CLIENT_OK) return MICROS_VFS_CORE_ERROR_INVARIANT;
        } else {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
        }
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_SOCKET_SETSOCKOPT: {
        uint32_t level = request->argument >> 16;
        uint32_t opt = request->argument & UINT32_C(0xffff);

        if (request->grant == 0 || request->count != sizeof(struct micros_vfs_socket_wire)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->client_page, sizeof(struct micros_vfs_socket_wire)
        );
        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)state->client_page;

        if (level == MICROS_VFS_SOL_SOCKET && opt == MICROS_VFS_SO_RCVTIMEO) {
            uint64_t sec = (uint64_t)wire->opt_val[0] | ((uint64_t)wire->opt_val[1] << 32);
            uint64_t usec = (uint64_t)wire->opt_val[2] | ((uint64_t)wire->opt_val[3] << 32);

            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if ((int64_t)sec < 0 || usec >= UINT64_C(1000000)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
                return MICROS_VFS_CORE_OK;
            }
            sock->rcvtimeo_sec = sec;
            sock->rcvtimeo_usec = usec;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        if (level == MICROS_VFS_SOL_SOCKET && opt == MICROS_VFS_SO_SNDTIMEO) {
            uint64_t sec = (uint64_t)wire->opt_val[0] | ((uint64_t)wire->opt_val[1] << 32);
            uint64_t usec = (uint64_t)wire->opt_val[2] | ((uint64_t)wire->opt_val[3] << 32);

            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if ((int64_t)sec < 0 || usec >= UINT64_C(1000000)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
                return MICROS_VFS_CORE_OK;
            }
            sock->sndtimeo_sec = sec;
            sock->sndtimeo_usec = usec;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        if (level == MICROS_VFS_SOL_SOCKET && opt == MICROS_VFS_SO_LINGER) {
            sock->linger_onoff = wire->opt_val[0] != 0 ? 1U : 0U;
            sock->linger_sec = wire->opt_val[1];
        } else if (level == MICROS_VFS_SOL_SOCKET && opt == MICROS_VFS_SO_KEEPALIVE) {
            sock->keepalive = wire->opt_val[0] != 0 ? 1U : 0U;
        }
        if (wire->data_len == 0U) {
            wire->data_len = 4U;
        }
        err = vnet_exchange(
            state, io, MICROS_NET_SOCK_SETSOCKOPT, sock->net_handle, level, opt,
            MICROS_GRANT_PERMISSION_READ, sizeof(struct micros_vfs_socket_wire), &res, &v0, &v1
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (err != MICROS_VFS_CORE_OK) return err;
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    default:
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
}

enum micros_vfs_core_error vfs_net_handle_rw(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *open_file,
    struct micros_vfs_socket *sock,
    uint16_t sock_ref,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    bool is_read = request->type == MICROS_VFS_MESSAGE_READ;
    bool nonblock = (open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0
        || (is_read && (request->flags & MICROS_VFS_READ_FLAG_NONBLOCK) != 0);
    enum micros_vfs_result val_res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    uint32_t xfer = 0U;
    uint32_t max_payload = MICROS_VFS_SOCKET_PAYLOAD_MAX;
    uint32_t count = request->count < max_payload ? request->count : max_payload;

    if (sock->net_reset != 0U) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_CONN_RESET, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->client_page_owner != MICROS_VFS_PAGE_FREE || io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        vfs_validate_application_range(
            request,
            io,
            is_read ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ,
            &val_res
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (val_res != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, val_res, action);
        return MICROS_VFS_CORE_OK;
    }

    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (is_read) {
        enum micros_vfs_core_error err = vnet_try_recv_buf(
            state, sock, 0U, count, io, &res, &xfer
        );

        if (err != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return err;
        }
        if (res == MICROS_VFS_RESULT_AGAIN && !nonblock) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (state->pending.endpoint == request->source) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                return MICROS_VFS_CORE_OK;
            }
            struct micros_vfs_socket_waiter waiter = {
                .reply_token = request->reply_token,
                .grant_offset = request->grant_offset,
                .endpoint = request->source,
                .grant = request->grant,
                .count = count,
                .req_type = MICROS_VFS_MESSAGE_READ,
                .socket = sock_ref,
                .descriptor = (uint16_t)request->descriptor,
                .op = MICROS_VFS_SOCK_WAIT_RECV,
            };
            vfs_socket_enqueue_waiter(state, process_slot, sock_ref, false, &waiter);
            vfs_zero_bytes(action, sizeof(*action));
            return MICROS_VFS_CORE_OK;
        }
        if (res == MICROS_VFS_RESULT_OK && xfer > 0U) {
            uint32_t to_copy = xfer < count ? xfer : count;
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                request->source, request->grant, request->grant_offset,
                state->client_page + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE, to_copy
            );

            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            if (cr != MICROS_VFS_CLIENT_OK) return MICROS_VFS_CORE_ERROR_INVARIANT;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = to_copy;
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }

    /* write() on socket fd */
    vfs_zero_bytes(state->client_page, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE);
    if (count > 0U) {
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->client_page + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE, count
        );

        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    ((struct micros_vfs_socket_wire *)state->client_page)->data_len = count;
    enum micros_vfs_core_error err = vnet_try_send_buf(state, sock, 0U, count, io, &res, &xfer);

    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (err != MICROS_VFS_CORE_OK) return err;
    if (res == MICROS_VFS_RESULT_AGAIN && !nonblock) {
        if (state->pending.endpoint == request->source) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        struct micros_vfs_socket_waiter waiter = {
            .reply_token = request->reply_token,
            .grant_offset = request->grant_offset,
            .endpoint = request->source,
            .grant = request->grant,
            .count = count,
            .req_type = MICROS_VFS_MESSAGE_WRITE,
            .socket = sock_ref,
            .descriptor = (uint16_t)request->descriptor,
            .op = MICROS_VFS_SOCK_WAIT_SEND,
        };
        vfs_socket_enqueue_waiter(state, process_slot, sock_ref, true, &waiter);
        vfs_zero_bytes(action, sizeof(*action));
        return MICROS_VFS_CORE_OK;
    }
    vfs_prepare_result(request, res, action);
    if (res == MICROS_VFS_RESULT_OK) {
        action->transferred_count = xfer;
    }
    return MICROS_VFS_CORE_OK;
}

void vfs_net_release_socket(
    struct micros_vfs_state *state,
    struct micros_vfs_socket *sock,
    const struct micros_vfs_io *io
)
{
    uint32_t h = sock->net_handle;
    uint8_t old_ns = sock->net_ns;

    sock->net_handle = 0U;
    sock->net_reset = 0U;
    sock->net_poll_mask = 0U;
    sock->net_ns = 0U;
    if (h != 0U) {
        vnet_close_handle(state, io, h);
    }
    vfs_container_release_net_ns_if_unused(state, old_ns, io);
}

void vfs_net_poll_masks(
    const struct micros_vfs_socket *sock,
    bool want_in,
    bool want_out,
    bool *got_in,
    bool *got_out,
    bool *got_hup,
    bool *got_err
)
{
    uint16_t m = sock->net_poll_mask;

    if (want_in && (m & (MICROS_NET_POLL_IN | MICROS_NET_POLL_HUP | MICROS_NET_POLL_ERR)) != 0U) {
        *got_in = true;
    }
    if (want_out && (m & (MICROS_NET_POLL_OUT | MICROS_NET_POLL_ERR)) != 0U) {
        *got_out = true;
    }
    if ((m & MICROS_NET_POLL_HUP) != 0U) {
        *got_hup = true;
    }
    if ((m & MICROS_NET_POLL_ERR) != 0U) {
        *got_err = true;
    }
}

void vfs_net_refresh_poll_masks(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    struct micros_ipc_message msg;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_result gres = MICROS_VFS_RESULT_OK;

    if (!vfs_net_is_active(state, io) || state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->net_endpoint,
            state->client_page,
            sizeof(struct micros_net_poll_snapshot),
            MICROS_GRANT_PERMISSION_WRITE,
            &grant,
            &gres
        ) != MICROS_VFS_CORE_OK
        || gres != MICROS_VFS_RESULT_OK
    ) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (gres == MICROS_VFS_RESULT_CONN_RESET) {
            (void)vnet_try_rotate(state, io, NULL);
        }
        return;
    }
    vfs_zero_bytes(&msg, sizeof(msg));
    msg.type = MICROS_NET_MESSAGE_POLL_MASKS;
    vnet_wr32_le(&msg.payload[0], MICROS_NET_PROTOCOL_VERSION);
    vnet_wr32_le(&msg.payload[4], grant);
    bool ok = io->net_call(io->context, &msg);

    (void)vfs_revoke_backend_grant(io, grant);
    if (!ok) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        (void)vnet_try_rotate(state, io, NULL);
        return;
    }
    if (msg.type == MICROS_NET_MESSAGE_RESULT
        && (enum micros_vfs_result)(int32_t)vnet_rd32_le(&msg.payload[4]) == MICROS_VFS_RESULT_OK) {
        const struct micros_net_poll_snapshot *snap =
            (const struct micros_net_poll_snapshot *)state->client_page;
        uint32_t n = snap->count < MICROS_NET_POLL_CAPACITY ? snap->count : MICROS_NET_POLL_CAPACITY;

        for (size_t s = 0; s < MICROS_VFS_SOCKET_CAPACITY; ++s) {
            if (state->sockets[s].state == MICROS_VFS_SOCK_FREE || state->sockets[s].net_handle == 0U) {
                continue;
            }
            for (uint32_t k = 0; k < n; ++k) {
                if (snap->handles[k] == state->sockets[s].net_handle) {
                    state->sockets[s].net_poll_mask = snap->events[k];
                    break;
                }
            }
        }
    }
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
}

static enum micros_vfs_core_error vnet_wake_socket_waiters(
    struct micros_vfs_state *state,
    uint16_t sock_ref,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_socket *sock = &state->sockets[sock_ref - 1U];

    if (state->client_page_owner != MICROS_VFS_PAGE_FREE || io == NULL
        || io->client_copy == NULL || io->reply_application == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }

    /* 1. Wake TX / CONNECT waiters */
    while (sock->tx_waiter_first != 0U) {
        size_t pslot = (size_t)(sock->tx_waiter_first - 1U);
        struct micros_vfs_socket_waiter w = state->waiters[pslot].socket;
        struct micros_vfs_result_action reply;

        vfs_zero_bytes(&reply, sizeof(reply));
        reply.active = true;
        reply.reply_token = w.reply_token;
        reply.request_type = w.req_type;

        if (w.op == MICROS_VFS_SOCK_WAIT_CONNECT) {
            if ((sock->net_poll_mask & (MICROS_NET_POLL_OUT | MICROS_NET_POLL_ERR | MICROS_NET_POLL_HUP))
                == 0U) {
                break;
            }
            vfs_socket_unlink_waiter(state, pslot);
            enum micros_vfs_result conn_res = MICROS_VFS_RESULT_OK;

            if ((sock->net_poll_mask & (MICROS_NET_POLL_ERR | MICROS_NET_POLL_HUP)) != 0U) {
                uint32_t v0 = 0U, v1 = 0U;
                enum micros_vfs_result gopt_res = MICROS_VFS_RESULT_OK;

                state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
                (void)vnet_exchange(
                    state, io, MICROS_NET_SOCK_GETSOCKOPT, sock->net_handle,
                    MICROS_VFS_SOL_SOCKET, MICROS_VFS_SO_ERROR,
                    MICROS_GRANT_PERMISSION_WRITE, sizeof(struct micros_vfs_socket_wire),
                    &gopt_res, &v0, &v1
                );
                if (sock->net_reset != 0U || gopt_res == MICROS_VFS_RESULT_CONN_RESET) {
                    conn_res = MICROS_VFS_RESULT_CONN_RESET;
                } else if (gopt_res == MICROS_VFS_RESULT_OK) {
                    int32_t soerr = (int32_t)((struct micros_vfs_socket_wire *)state->client_page)->opt_val[0];

                    conn_res = soerr != 0 ? (enum micros_vfs_result)soerr : MICROS_VFS_RESULT_CONN_REFUSED;
                } else {
                    conn_res = MICROS_VFS_RESULT_CONN_REFUSED;
                }
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                sock->state = MICROS_VFS_SOCK_CLOSED_PEER;
            } else {
                sock->state = MICROS_VFS_SOCK_CONNECTED;
            }
            reply.result = conn_res;
            if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        /* MICROS_VFS_SOCK_WAIT_SEND */
        if ((sock->net_poll_mask & (MICROS_NET_POLL_OUT | MICROS_NET_POLL_ERR | MICROS_NET_POLL_HUP)) == 0U) {
            break;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        uint32_t payload_len = 0U;
        enum micros_vfs_client_result cr;

        if (w.req_type == MICROS_VFS_MESSAGE_WRITE) {
            vfs_zero_bytes(state->client_page, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE);
            cr = w.count > 0U
                ? io->client_copy(
                    io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
                    w.endpoint, w.grant, w.grant_offset,
                    state->client_page + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE, w.count
                )
                : MICROS_VFS_CLIENT_OK;
            payload_len = w.count;
            ((struct micros_vfs_socket_wire *)state->client_page)->data_len = payload_len;
        } else {
            cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
                w.endpoint, w.grant, w.grant_offset, state->client_page, w.count
            );
            payload_len = ((const struct micros_vfs_socket_wire *)state->client_page)->data_len;
            if (payload_len > w.count - MICROS_VFS_SOCKET_WIRE_HEADER_SIZE) {
                payload_len = w.count - MICROS_VFS_SOCKET_WIRE_HEADER_SIZE;
            }
        }
        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_socket_unlink_waiter(state, pslot);
            reply.result = MICROS_VFS_RESULT_GRANT;
            if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        enum micros_vfs_result sres = MICROS_VFS_RESULT_OK;
        uint32_t sent = 0U;
        enum micros_vfs_core_error serr = vnet_try_send_buf(
            state, sock, w.msg_flags, payload_len, io, &sres, &sent
        );

        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (serr != MICROS_VFS_CORE_OK) return serr;
        if (sock->net_reset != 0U) {
            break;
        }
        if (sres == MICROS_VFS_RESULT_AGAIN) {
            break;
        }
        vfs_socket_unlink_waiter(state, pslot);
        reply.result = sres;
        reply.transferred_count = sres == MICROS_VFS_RESULT_OK ? sent : 0U;
        if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }

    /* 2. Wake RX / ACCEPT waiters */
    while (sock->rx_waiter_first != 0U) {
        size_t pslot = (size_t)(sock->rx_waiter_first - 1U);
        struct micros_vfs_socket_waiter w = state->waiters[pslot].socket;
        struct micros_vfs_result_action reply;

        if ((sock->net_poll_mask & (MICROS_NET_POLL_IN | MICROS_NET_POLL_ERR | MICROS_NET_POLL_HUP)) == 0U) {
            break;
        }
        vfs_zero_bytes(&reply, sizeof(reply));
        reply.active = true;
        reply.reply_token = w.reply_token;
        reply.request_type = w.req_type;

        if (w.op == MICROS_VFS_SOCK_WAIT_ACCEPT) {
            enum micros_vfs_result ares = MICROS_VFS_RESULT_OK;
            uint32_t new_fd = 0U;

            state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
            enum micros_vfs_core_error aerr = vnet_try_accept(
                state, pslot, sock, w.msg_flags,
                w.endpoint, w.grant, w.grant_offset, w.count,
                io, &ares, &new_fd
            );
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (aerr != MICROS_VFS_CORE_OK) return aerr;
            if (sock->net_reset != 0U) {
                break;
            }
            if (ares == MICROS_VFS_RESULT_AGAIN) {
                break;
            }
            vfs_socket_unlink_waiter(state, pslot);
            reply.result = ares;
            reply.descriptor = ares == MICROS_VFS_RESULT_OK ? new_fd : 0U;
            if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }

        /* MICROS_VFS_SOCK_WAIT_RECV */
        uint32_t cap = w.req_type == MICROS_VFS_MESSAGE_READ
            ? w.count
            : (w.count - MICROS_VFS_SOCKET_WIRE_HEADER_SIZE);
        enum micros_vfs_result rres = MICROS_VFS_RESULT_OK;
        uint32_t got = 0U;

        if (io->client_validate != NULL) {
            enum micros_vfs_client_result vr = io->client_validate(
                io->context, w.endpoint, w.grant, w.grant_offset, w.count,
                MICROS_GRANT_PERMISSION_WRITE
            );

            if (vr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_socket_unlink_waiter(state, pslot);
                reply.result = MICROS_VFS_RESULT_GRANT;
                if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                continue;
            }
            if (vr != MICROS_VFS_CLIENT_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_core_error rerr = vnet_try_recv_buf(
            state, sock, w.msg_flags, cap, io, &rres, &got
        );
        if (rerr != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return rerr;
        }
        if (sock->net_reset != 0U) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            break;
        }
        if (rres == MICROS_VFS_RESULT_AGAIN) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            break;
        }
        vfs_socket_unlink_waiter(state, pslot);
        if (rres == MICROS_VFS_RESULT_OK) {
            uint32_t copy_bytes = got < cap ? got : cap;
            enum micros_vfs_client_result cr = MICROS_VFS_CLIENT_OK;

            if (w.req_type == MICROS_VFS_MESSAGE_READ) {
                if (copy_bytes > 0U) {
                    cr = io->client_copy(
                        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                        w.endpoint, w.grant, w.grant_offset,
                        state->client_page + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE, copy_bytes
                    );
                }
                reply.transferred_count = copy_bytes;
            } else {
                cr = io->client_copy(
                    io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                    w.endpoint, w.grant, w.grant_offset,
                    state->client_page, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + copy_bytes
                );
                reply.transferred_count = got;
            }
            if (cr != MICROS_VFS_CLIENT_OK) {
                rres = MICROS_VFS_RESULT_GRANT;
                reply.transferred_count = 0U;
            }
        }
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        reply.result = rres;
        if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_net_on_notification(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    if (!vfs_net_is_active(state, io)) {
        return MICROS_VFS_CORE_OK;
    }
    vfs_net_refresh_poll_masks(state, io);
    for (size_t s = 0; s < MICROS_VFS_SOCKET_CAPACITY; ++s) {
        if (state->sockets[s].state == MICROS_VFS_SOCK_FREE || state->sockets[s].net_handle == 0U) {
            continue;
        }
        enum micros_vfs_core_error err = vnet_wake_socket_waiters(state, (uint16_t)(s + 1U), io);

        if (err != MICROS_VFS_CORE_OK) {
            return err;
        }
    }
    return vfs_poll_wake(state, io);
}

static enum micros_vfs_core_error vnet_fail_waiter_reset(
    struct micros_vfs_state *state,
    size_t pslot,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_socket_waiter w = state->waiters[pslot].socket;
    struct micros_vfs_result_action reply;

    vfs_socket_unlink_waiter(state, pslot);
    if (io == NULL || io->reply_application == NULL) {
        return MICROS_VFS_CORE_OK;
    }
    vfs_zero_bytes(&reply, sizeof(reply));
    reply.active = true;
    reply.reply_token = w.reply_token;
    reply.request_type = w.req_type;
    reply.result = MICROS_VFS_RESULT_CONN_RESET;
    if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error micros_vfs_reset_net_sockets(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    uint8_t released_ns_mask = 0U;

    if (state == NULL) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    for (size_t s = 0U; s < MICROS_VFS_SOCKET_CAPACITY; ++s) {
        struct micros_vfs_socket *sock = &state->sockets[s];

        if (sock->state == MICROS_VFS_SOCK_FREE || sock->net_handle == 0U) {
            continue;
        }
        if (sock->net_ns > 0U && sock->net_ns < MICROS_NET_NS_CAPACITY) {
            released_ns_mask |= (uint8_t)(UINT8_C(1) << sock->net_ns);
        }
        sock->net_handle = 0U;
        sock->net_reset = 1U;
        sock->state = MICROS_VFS_SOCK_CLOSED_PEER;
        sock->so_error = MICROS_VFS_RESULT_CONN_RESET;
        sock->net_poll_mask = MICROS_NET_POLL_ERR | MICROS_NET_POLL_HUP | MICROS_NET_POLL_IN;
        sock->net_ns = 0U;
        while (sock->tx_waiter_first != 0U) {
            enum micros_vfs_core_error werr = vnet_fail_waiter_reset(
                state, (size_t)(sock->tx_waiter_first - 1U), io
            );

            if (werr != MICROS_VFS_CORE_OK) {
                return werr;
            }
        }
        while (sock->rx_waiter_first != 0U) {
            enum micros_vfs_core_error werr = vnet_fail_waiter_reset(
                state, (size_t)(sock->rx_waiter_first - 1U), io
            );

            if (werr != MICROS_VFS_CORE_OK) {
                return werr;
            }
        }
    }
    for (uint8_t ns = 1U; ns < MICROS_NET_NS_CAPACITY; ++ns) {
        uint8_t bit = (uint8_t)(UINT8_C(1) << ns);

        if ((released_ns_mask & bit) == 0U || (state->net_ns_used_mask & bit) == 0U) {
            continue;
        }
        bool still_used = false;

        for (size_t p = 0U; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
            if (state->processes[p].state == MICROS_VFS_PROCESS_ACTIVE
                && state->container[p].net_ns == ns) {
                still_used = true;
                break;
            }
        }
        if (!still_used) {
            state->net_ns_used_mask &= (uint8_t)~bit;
        }
    }
    if (io != NULL && io->reply_application != NULL) {
        return vfs_poll_wake(state, io);
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error micros_vfs_handle_net_endpoint_rotated(
    struct micros_vfs_state *state,
    micros_endpoint_t new_endpoint,
    const struct micros_vfs_io *io
)
{
    if (state == NULL || !vfs_endpoint_is_canonical(new_endpoint)) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    if (state->net_endpoint == new_endpoint) {
        return MICROS_VFS_CORE_OK;
    }
    state->net_endpoint = new_endpoint;
    return micros_vfs_reset_net_sockets(state, io);
}

enum micros_vfs_core_error micros_vfs_handle_net_notification(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    return vfs_net_on_notification(state, io);
}
