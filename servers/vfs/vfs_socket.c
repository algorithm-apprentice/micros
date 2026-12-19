#include "servers/vfs/vfs_internal.h"

#define VFS_INET_EPHEMERAL_MIN UINT16_C(49152)
#define VFS_INET_EPHEMERAL_MAX UINT16_C(65535)

static uint16_t sock_be16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t sock_be32(uint32_t v)
{
    return ((v & UINT32_C(0x000000ff)) << 24)
        | ((v & UINT32_C(0x0000ff00)) << 8)
        | ((v & UINT32_C(0x00ff0000)) >> 8)
        | ((v & UINT32_C(0xff000000)) >> 24);
}

static uint32_t sock_loopback_ipv4_nbo(void)
{
    return sock_be32(UINT32_C(0x7f000001));
}

static bool sock_ipv4_is_bindable(uint32_t ipv4_nbo)
{
    return ipv4_nbo == 0 || ipv4_nbo == sock_loopback_ipv4_nbo();
}

static bool sock_ipv4_is_routable(uint32_t ipv4_nbo)
{
    return ipv4_nbo == 0 || ipv4_nbo == sock_loopback_ipv4_nbo();
}

static uint32_t sock_ipv4_resolve_dest(uint32_t ipv4_nbo)
{
    return ipv4_nbo == 0 ? sock_loopback_ipv4_nbo() : ipv4_nbo;
}

static void sock_copy_bytes(void *dst, const void *src, size_t n)
{
    vfs_copy_bytes(dst, src, n);
}

static bool sock_find_free(const struct micros_vfs_state *state, size_t *slot_out)
{
    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
        if (state->sockets[i].state == MICROS_VFS_SOCK_FREE) {
            *slot_out = i;
            return true;
        }
    }
    return false;
}

static bool sock_find_two_free(const struct micros_vfs_state *state, size_t slots[2])
{
    size_t found = 0;

    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY && found < 2; ++i) {
        if (state->sockets[i].state == MICROS_VFS_SOCK_FREE) {
            slots[found++] = i;
        }
    }
    return found == 2;
}

static void sock_init_slot(
    struct micros_vfs_socket *sock,
    uint8_t domain,
    uint8_t sock_type,
    uint8_t protocol
)
{
    vfs_zero_bytes(sock, sizeof(*sock));
    sock->state = MICROS_VFS_SOCK_UNBOUND;
    sock->domain = domain;
    sock->sock_type = sock_type;
    sock->protocol = protocol;
    sock->sndbuf = MICROS_VFS_SOCKET_BUF_SIZE;
    sock->rcvbuf = MICROS_VFS_SOCKET_BUF_SIZE;
}

static bool sock_validate_domain_type_proto(
    uint32_t domain,
    uint32_t sock_type,
    uint32_t protocol,
    uint8_t *resolved_proto,
    enum micros_vfs_result *result
)
{
    if (domain != MICROS_VFS_AF_UNIX && domain != MICROS_VFS_AF_INET) {
        *result = MICROS_VFS_RESULT_AF_NO_SUPPORT;
        return false;
    }
    if (sock_type != MICROS_VFS_SOCK_STREAM && sock_type != MICROS_VFS_SOCK_DGRAM) {
        *result = MICROS_VFS_RESULT_SOCKT_NO_SUPPORT;
        return false;
    }
    if (domain == MICROS_VFS_AF_UNIX) {
        if (protocol != 0) {
            *result = MICROS_VFS_RESULT_PROTO_NO_SUPPORT;
            return false;
        }
        *resolved_proto = 0;
        return true;
    }
    if (sock_type == MICROS_VFS_SOCK_STREAM) {
        if (protocol != 0 && protocol != MICROS_VFS_IPPROTO_TCP) {
            *result = MICROS_VFS_RESULT_PROTO_NO_SUPPORT;
            return false;
        }
        *resolved_proto = MICROS_VFS_IPPROTO_TCP;
        return true;
    }
    if (protocol != 0 && protocol != MICROS_VFS_IPPROTO_UDP) {
        *result = MICROS_VFS_RESULT_PROTO_NO_SUPPORT;
        return false;
    }
    *resolved_proto = MICROS_VFS_IPPROTO_UDP;
    return true;
}

static bool sock_port_in_use(
    const struct micros_vfs_state *state,
    uint8_t sock_type,
    uint32_t ipv4_nbo,
    uint16_t port_nbo,
    bool allow_reuseaddr,
    size_t ignore_slot
)
{
    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
        const struct micros_vfs_socket *other = &state->sockets[i];

        if (i == ignore_slot || other->state == MICROS_VFS_SOCK_FREE
            || other->domain != MICROS_VFS_AF_INET || other->sock_type != sock_type
            || other->local_port != port_nbo) {
            continue;
        }
        if (ipv4_nbo != 0 && other->local_ipv4 != 0 && ipv4_nbo != other->local_ipv4) {
            continue;
        }
        if (allow_reuseaddr
            && (other->state == MICROS_VFS_SOCK_CONNECTED
                || other->state == MICROS_VFS_SOCK_CLOSED_PEER)) {
            continue;
        }
        return true;
    }
    return false;
}

static bool sock_alloc_ephemeral_port(
    struct micros_vfs_state *state,
    uint8_t sock_type,
    uint32_t ipv4_nbo,
    uint16_t *port_nbo_out
)
{
    uint32_t start = state->next_ephemeral_port;

    if (start < VFS_INET_EPHEMERAL_MIN || start > VFS_INET_EPHEMERAL_MAX) {
        start = VFS_INET_EPHEMERAL_MIN;
    }
    uint32_t span = (uint32_t)(VFS_INET_EPHEMERAL_MAX - VFS_INET_EPHEMERAL_MIN + 1U);

    for (uint32_t step = 0; step < span; ++step) {
        uint16_t host_port = (uint16_t)(
            VFS_INET_EPHEMERAL_MIN + ((start - VFS_INET_EPHEMERAL_MIN + step) % span)
        );
        uint16_t nbo = sock_be16(host_port);

        if (!sock_port_in_use(state, sock_type, ipv4_nbo, nbo, false, MICROS_VFS_SOCKET_CAPACITY)) {
            uint16_t next = host_port == VFS_INET_EPHEMERAL_MAX
                ? VFS_INET_EPHEMERAL_MIN : (uint16_t)(host_port + 1U);
            state->next_ephemeral_port = next;
            *port_nbo_out = nbo;
            return true;
        }
    }
    return false;
}

bool vfs_socket_find_unix_bound(
    const struct micros_vfs_state *state,
    uint64_t node,
    uint16_t *socket_ref
)
{
    if (node == 0) {
        return false;
    }
    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
        const struct micros_vfs_socket *s = &state->sockets[i];

        if (s->state != MICROS_VFS_SOCK_FREE && s->domain == MICROS_VFS_AF_UNIX
            && s->bound_node == node
            && (s->state == MICROS_VFS_SOCK_LISTENING
                || (s->sock_type == MICROS_VFS_SOCK_DGRAM
                    && (s->state == MICROS_VFS_SOCK_BOUND
                        || s->state == MICROS_VFS_SOCK_CONNECTED)))) {
            *socket_ref = (uint16_t)(i + 1U);
            return true;
        }
    }
    return false;
}

static bool sock_find_inet_listener(
    const struct micros_vfs_state *state,
    uint32_t dst_ipv4_nbo,
    uint16_t dst_port_nbo,
    uint16_t *socket_ref
)
{
    uint16_t wildcard = 0;

    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
        const struct micros_vfs_socket *s = &state->sockets[i];

        if (s->state == MICROS_VFS_SOCK_LISTENING && s->domain == MICROS_VFS_AF_INET
            && s->sock_type == MICROS_VFS_SOCK_STREAM && s->local_port == dst_port_nbo) {
            if (s->local_ipv4 == dst_ipv4_nbo) {
                *socket_ref = (uint16_t)(i + 1U);
                return true;
            }
            if (s->local_ipv4 == 0 && wildcard == 0) {
                wildcard = (uint16_t)(i + 1U);
            }
        }
    }
    if (wildcard != 0) {
        *socket_ref = wildcard;
        return true;
    }
    return false;
}

void vfs_socket_fill_addr_wire(
    const struct micros_vfs_socket *sock,
    bool peer_addr,
    struct micros_vfs_socket_addr_wire *out
)
{
    vfs_zero_bytes(out, sizeof(*out));
    out->family = sock->domain;
    if (sock->domain == MICROS_VFS_AF_INET) {
        if (peer_addr) {
            out->ipv4 = sock->peer_ipv4;
            out->port = sock->peer_port;
        } else {
            out->ipv4 = sock->local_ipv4;
            out->port = sock->local_port;
        }
    } else if (sock->domain == MICROS_VFS_AF_UNIX) {
        uint16_t len = peer_addr ? sock->peer_path_len : sock->local_path_len;
        const uint8_t *src = peer_addr ? sock->peer_path : sock->local_path;

        if (len > 0 && len < MICROS_VFS_SOCKET_UNIX_PATH_MAX) {
            out->path_len = len;
            sock_copy_bytes(out->path, src, len);
        }
    }
}

void vfs_socket_enqueue_waiter(
    struct micros_vfs_state *state,
    size_t process_slot,
    uint16_t socket_ref,
    bool is_tx,
    const struct micros_vfs_socket_waiter *waiter
)
{
    struct micros_vfs_socket *sock = &state->sockets[socket_ref - 1];
    uint16_t *first = is_tx ? &sock->tx_waiter_first : &sock->rx_waiter_first;
    uint16_t *last = is_tx ? &sock->tx_waiter_last : &sock->rx_waiter_last;
    uint16_t self = (uint16_t)(process_slot + 1U);
    struct micros_vfs_socket_waiter stored;

    vfs_copy_bytes(&stored, waiter, sizeof(stored));
    stored.socket = socket_ref;
    stored.previous = *last;
    stored.next = 0;
    if (*last != 0) {
        state->waiters[*last - 1].socket.next = self;
    } else {
        *first = self;
    }
    *last = self;
    vfs_copy_bytes(&state->waiters[process_slot].socket, &stored, sizeof(stored));
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_SOCKET;
}

void vfs_socket_unlink_waiter(struct micros_vfs_state *state, size_t process_slot)
{
    struct micros_vfs_socket_waiter w = state->waiters[process_slot].socket;
    struct micros_vfs_socket *sock = &state->sockets[w.socket - 1];
    bool is_tx = w.op == MICROS_VFS_SOCK_WAIT_SEND || w.op == MICROS_VFS_SOCK_WAIT_CONNECT;
    uint16_t *first = is_tx ? &sock->tx_waiter_first : &sock->rx_waiter_first;
    uint16_t *last = is_tx ? &sock->tx_waiter_last : &sock->rx_waiter_last;

    if (w.previous != 0) {
        state->waiters[w.previous - 1].socket.next = w.next;
    } else {
        *first = w.next;
    }
    if (w.next != 0) {
        state->waiters[w.next - 1].socket.previous = w.previous;
    } else {
        *last = w.previous;
    }
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_NONE;
}

enum micros_vfs_core_error vfs_socket_cancel_waiter(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io,
    bool notify_interrupted
)
{
    if (state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_SOCKET) {
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_socket_waiter w = state->waiters[process_slot].socket;
    uint16_t sock_ref = w.socket;

    vfs_socket_unlink_waiter(state, process_slot);
    if (notify_interrupted) {
        struct micros_vfs_result_action reply = {
            .active = true,
            .reply_token = w.reply_token,
            .request_type = w.req_type,
            .result = MICROS_VFS_RESULT_INTERRUPTED,
        };

        if (io == NULL || io->reply_application == NULL
            || io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (sock_ref != 0 && state->sockets[sock_ref - 1].state != MICROS_VFS_SOCK_FREE) {
        return vfs_socket_wake(state, sock_ref, io);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error sock_drain_rights(
    struct micros_vfs_state *state,
    struct micros_vfs_socket *sock,
    const struct micros_vfs_io *io
)
{
    uint16_t saved[MICROS_VFS_SOCKET_RIGHTS_MAX];
    uint16_t count = sock->rights_count;

    for (uint16_t i = 0; i < count; ++i) {
        uint16_t idx = (uint16_t)((sock->rights_head + i) % MICROS_VFS_SOCKET_RIGHTS_MAX);

        saved[i] = sock->rights_files[idx];
        sock->rights_files[idx] = 0;
    }
    sock->rights_head = 0;
    sock->rights_count = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (saved[i] != 0
            && vfs_release_open_file_reference(state, (size_t)(saved[i] - 1U), io)
                != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error sock_detach_peer_on_close(
    struct micros_vfs_state *state,
    struct micros_vfs_socket *closing,
    bool force_reset,
    const struct micros_vfs_io *io
)
{
    uint16_t peer_ref = closing->peer;

    if (peer_ref == 0) {
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_socket *peer = &state->sockets[peer_ref - 1];

    closing->peer = 0;
    if (closing->sock_type == MICROS_VFS_SOCK_STREAM) {
        bool had_unread = closing->rx_count > 0 && !closing->shut_rd;

        if (peer->peer == 0 || &state->sockets[peer->peer - 1] != closing) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        peer->peer = 0;
        peer->peer_shut_wr = 1;
        if (force_reset || had_unread) {
            peer->peer_reset = 1;
        }
        if (peer->state == MICROS_VFS_SOCK_CONNECTING && peer->so_error == 0) {
            peer->so_error = MICROS_VFS_RESULT_CONN_RESET;
        }
        if (peer->state == MICROS_VFS_SOCK_CONNECTED
            || peer->state == MICROS_VFS_SOCK_CONNECTING) {
            peer->state = MICROS_VFS_SOCK_CLOSED_PEER;
        }
        if (vfs_socket_wake(state, peer_ref, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (peer->peer != 0 && &state->sockets[peer->peer - 1] == closing) {
        /* Connected AF_UNIX SOCK_DGRAM socketpair: detach peer cleanly. */
        peer->peer = 0;
        peer->peer_shut_wr = 1;
        if (peer->state == MICROS_VFS_SOCK_CONNECTED) {
            peer->state = MICROS_VFS_SOCK_CLOSED_PEER;
        }
        if (vfs_socket_wake(state, peer_ref, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_socket_release(
    struct micros_vfs_state *state,
    size_t socket_slot,
    const struct micros_vfs_io *io
)
{
    if (socket_slot >= MICROS_VFS_SOCKET_CAPACITY) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_socket *sock = &state->sockets[socket_slot];

    if (sock->state == MICROS_VFS_SOCK_FREE || sock->open_refs == 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    --sock->open_refs;
    if (sock->open_refs != 0) {
        return MICROS_VFS_CORE_OK;
    }
    if (sock->net_handle != 0U || sock->net_reset != 0U) {
        vfs_net_release_socket(state, sock, io);
        vfs_zero_bytes(sock, sizeof(*sock));
        return vfs_poll_wake(state, io);
    }
    /* Release any unaccepted children queued on a listening socket. */
    while (sock->accept_count > 0) {
        uint16_t child_ref = sock->accept_queue[sock->accept_head];

        sock->accept_queue[sock->accept_head] = 0;
        sock->accept_head = (uint16_t)((sock->accept_head + 1U) % MICROS_VFS_SOCKET_BACKLOG_MAX);
        --sock->accept_count;
        if (!vfs_reference_is_valid(child_ref, MICROS_VFS_SOCKET_CAPACITY)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        struct micros_vfs_socket *child = &state->sockets[child_ref - 1];

        child->listener = 0;
        if (sock_detach_peer_on_close(state, child, true, io) != MICROS_VFS_CORE_OK
            || sock_drain_rights(state, child, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_zero_bytes(child, sizeof(*child));
    }
    if (sock_detach_peer_on_close(state, sock, false, io) != MICROS_VFS_CORE_OK
        || sock_drain_rights(state, sock, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    /* Detach any unconnected DGRAM sockets that had connect()'d to this socket. */
    uint16_t self_ref = (uint16_t)(socket_slot + 1U);

    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
        if (i != socket_slot && state->sockets[i].state != MICROS_VFS_SOCK_FREE
            && state->sockets[i].peer == self_ref) {
            state->sockets[i].peer = 0;
        }
    }
    vfs_zero_bytes(sock, sizeof(*sock));
    return vfs_poll_wake(state, io);
}

void vfs_socket_poll_masks(
    const struct micros_vfs_state *state,
    uint16_t socket_ref,
    bool want_in,
    bool want_out,
    bool *got_in,
    bool *got_out,
    bool *got_hup,
    bool *got_err
)
{
    const struct micros_vfs_socket *sock = &state->sockets[socket_ref - 1];

    *got_in = false;
    *got_out = false;
    *got_hup = false;
    *got_err = false;
    if (sock->net_handle != 0U || sock->net_reset != 0U) {
        vfs_net_poll_masks(sock, want_in, want_out, got_in, got_out, got_hup, got_err);
        return;
    }
    if (sock->so_error != 0 || sock->peer_reset) {
        *got_err = true;
    }
    switch ((enum micros_vfs_socket_state)sock->state) {
    case MICROS_VFS_SOCK_LISTENING:
        if (want_in && sock->accept_count > 0) {
            *got_in = true;
        }
        break;
    case MICROS_VFS_SOCK_CONNECTING:
        if (want_out) {
            *got_out = true;
        }
        break;
    case MICROS_VFS_SOCK_CONNECTED:
        if (want_in && (sock->rx_count > 0 || sock->dgram_count > 0
                        || sock->peer_shut_wr || sock->shut_rd || sock->peer_reset)) {
            *got_in = true;
        }
        if (sock->sock_type == MICROS_VFS_SOCK_STREAM) {
            if (sock->peer != 0) {
                const struct micros_vfs_socket *peer = &state->sockets[sock->peer - 1];

                if (peer->shut_rd && !sock->shut_wr) {
                    *got_err = true;
                }
                if (want_out && !sock->shut_wr && !peer->shut_rd
                    && peer->rx_count < MICROS_VFS_SOCKET_BUF_SIZE) {
                    *got_out = true;
                }
            }
            if (sock->peer_shut_wr && sock->shut_wr) {
                *got_hup = true;
            }
        } else {
            if (want_out && !sock->shut_wr) {
                if (sock->peer == 0) {
                    *got_out = true;
                } else {
                    const struct micros_vfs_socket *peer = &state->sockets[sock->peer - 1];

                    if (peer->rx_count < MICROS_VFS_SOCKET_BUF_SIZE
                        && peer->dgram_count < MICROS_VFS_SOCKET_DGRAM_MAX) {
                        *got_out = true;
                    }
                }
            }
        }
        break;
    case MICROS_VFS_SOCK_CLOSED_PEER:
        *got_hup = true;
        if (want_in
            && (sock->sock_type == MICROS_VFS_SOCK_STREAM
                || sock->dgram_count > 0 || sock->shut_rd)) {
            *got_in = true;
        }
        break;
    case MICROS_VFS_SOCK_UNBOUND:
    case MICROS_VFS_SOCK_BOUND:
        if (sock->sock_type == MICROS_VFS_SOCK_DGRAM) {
            if (want_in && sock->dgram_count > 0) {
                *got_in = true;
            }
            if (want_out && !sock->shut_wr) {
                *got_out = true;
            }
        } else {
            *got_hup = true;
        }
        break;
    case MICROS_VFS_SOCK_FREE:
        break;
    }
}

static enum micros_vfs_core_error copy_wire_from_app(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_socket_wire *wire,
    enum micros_vfs_result *result
)
{
    if (request->grant == 0 || request->grant == MICROS_GRANT_NONE
        || request->count != sizeof(*wire)) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset,
        (uint8_t *)wire, sizeof(*wire)
    );

    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        *result = MICROS_VFS_RESULT_GRANT;
        return MICROS_VFS_CORE_OK;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error copy_wire_to_app(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    const struct micros_vfs_socket_wire *wire,
    enum micros_vfs_result *result
)
{
    if (request->grant == 0 || request->grant == MICROS_GRANT_NONE
        || request->count != sizeof(*wire)) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source, request->grant, request->grant_offset,
        (uint8_t *)wire, sizeof(*wire)
    );

    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        *result = MICROS_VFS_RESULT_GRANT;
        return MICROS_VFS_CORE_OK;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

static uint8_t sock_flags_to_fd_flags(uint32_t flags)
{
    return (uint8_t)(
        ((flags & MICROS_VFS_SOCK_FLAG_CLOEXEC) != 0 ? MICROS_VFS_FD_CLOEXEC : 0U)
        | ((flags & MICROS_VFS_SOCK_FLAG_CLOFORK) != 0 ? MICROS_VFS_FD_CLOFORK : 0U)
    );
}

static uint16_t sock_flags_to_open_flags(uint32_t flags)
{
    return (uint16_t)(
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
        | ((flags & MICROS_VFS_SOCK_FLAG_NONBLOCK) != 0 ? MICROS_VFS_OPEN_NONBLOCK : 0U)
    );
}

static enum micros_vfs_core_error handle_create(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint32_t domain = request->descriptor;
    uint32_t sock_type = request->argument & MICROS_VFS_SOCK_TYPE_MASK;
    uint32_t flags = request->argument & MICROS_VFS_SOCK_FLAGS_MASK;
    uint32_t proto = (request->argument >> 16) & UINT32_C(0xffff);
    uint8_t resolved_proto = 0;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    size_t fd;
    size_t file_slot;
    size_t sock_slot;

    if (request->grant != 0 || request->grant_offset != 0 || request->count != 0
        || (request->argument & ~(MICROS_VFS_SOCK_TYPE_MASK | MICROS_VFS_SOCK_FLAGS_MASK
                                  | UINT32_C(0xffff0000))) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!sock_validate_domain_type_proto(domain, sock_type, proto, &resolved_proto, &res)) {
        vfs_prepare_result(request, res, action);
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
    if (!sock_find_free(state, &sock_slot)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_BUFS, action);
        return MICROS_VFS_CORE_OK;
    }
    sock_init_slot(&state->sockets[sock_slot], (uint8_t)domain, (uint8_t)sock_type, resolved_proto);
    state->sockets[sock_slot].open_refs = 1;
    state->open_files[file_slot] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE,
        .kind = MICROS_VFS_OBJECT_SOCKET,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = sock_flags_to_open_flags(flags),
        .reference_count = 1,
        .socket = (uint16_t)(sock_slot + 1U),
    };
    proc->descriptors[fd] = (uint16_t)(file_slot + 1U);
    proc->descriptor_flags[fd] = sock_flags_to_fd_flags(flags);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)fd;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_pair(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint32_t domain = request->descriptor;
    uint32_t sock_type = request->argument & MICROS_VFS_SOCK_TYPE_MASK;
    uint32_t flags = request->argument & MICROS_VFS_SOCK_FLAGS_MASK;
    uint32_t proto = (request->argument >> 16) & UINT32_C(0xffff);
    uint8_t resolved_proto = 0;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    size_t fds[2];
    size_t files[2];
    size_t socks[2];

    if (request->grant != 0 || request->grant_offset != 0 || request->count != 0
        || (request->argument & ~(MICROS_VFS_SOCK_TYPE_MASK | MICROS_VFS_SOCK_FLAGS_MASK
                                  | UINT32_C(0xffff0000))) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (domain != MICROS_VFS_AF_UNIX) {
        vfs_prepare_result(
            request,
            domain == MICROS_VFS_AF_INET
                ? MICROS_VFS_RESULT_NOT_SUPPORTED : MICROS_VFS_RESULT_AF_NO_SUPPORT,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (!sock_validate_domain_type_proto(domain, sock_type, proto, &resolved_proto, &res)) {
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_descriptor(state, process_slot, 0, &fds[0])
        || !vfs_find_free_descriptor(state, process_slot, fds[0] + 1, &fds[1])) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_open_files(state, 2, files)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OPEN_FILE_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!sock_find_two_free(state, socks)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_BUFS, action);
        return MICROS_VFS_CORE_OK;
    }
    for (size_t i = 0; i < 2; ++i) {
        struct micros_vfs_socket *s = &state->sockets[socks[i]];

        sock_init_slot(s, MICROS_VFS_AF_UNIX, (uint8_t)sock_type, resolved_proto);
        s->state = MICROS_VFS_SOCK_CONNECTED;
        s->open_refs = 1;
        s->peer = (uint16_t)(socks[1 - i] + 1U);
        s->peer_pid = proc->semantic_pid;
        s->peer_uid = proc->euid;
        s->peer_gid = proc->egid;
        state->open_files[files[i]] = (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_SOCKET,
            .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
            .open_flags = sock_flags_to_open_flags(flags),
            .reference_count = 1,
            .socket = (uint16_t)(socks[i] + 1U),
        };
        proc->descriptors[fds[i]] = (uint16_t)(files[i] + 1U);
        proc->descriptor_flags[fds[i]] = sock_flags_to_fd_flags(flags);
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)fds[0];
    action->mode = (uint32_t)fds[1];
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_bind(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *sock,
    size_t sock_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error err;

    vfs_zero_bytes(&wire, sizeof(wire));

    if (request->argument != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    err = copy_wire_from_app(request, io, &wire, &res);
    if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, res, action);
        }
        return err;
    }
    if (sock->state != MICROS_VFS_SOCK_UNBOUND) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (wire.addr.family != sock->domain) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_AF_NO_SUPPORT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->domain == MICROS_VFS_AF_UNIX) {
        uint64_t node = 0;

        if (wire.addr.path_len == 0 || wire.addr.path_len >= MICROS_VFS_SOCKET_UNIX_PATH_MAX) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        err = vfs_namespace_create_socket_node(
            state, process_slot, wire.addr.path, wire.addr.path_len, io, &node, &res
        );
        if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
            if (err == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, res, action);
            }
            return err;
        }
        sock->bound_node = node;
        sock->local_path_len = (uint16_t)wire.addr.path_len;
        sock_copy_bytes(sock->local_path, wire.addr.path, wire.addr.path_len);
        sock->state = MICROS_VFS_SOCK_BOUND;
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    /* AF_INET loopback bind */
    if (!sock_ipv4_is_bindable(wire.addr.ipv4)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ADDR_NOT_AVAIL, action);
        return MICROS_VFS_CORE_OK;
    }
    uint16_t chosen_port = wire.addr.port;

    if (chosen_port == 0) {
        if (!sock_alloc_ephemeral_port(state, sock->sock_type, wire.addr.ipv4, &chosen_port)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ADDR_IN_USE, action);
            return MICROS_VFS_CORE_OK;
        }
    } else if (sock_port_in_use(
        state, sock->sock_type, wire.addr.ipv4, chosen_port, sock->reuseaddr != 0, sock_slot
    )) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ADDR_IN_USE, action);
        return MICROS_VFS_CORE_OK;
    }
    sock->local_ipv4 = wire.addr.ipv4;
    sock->local_port = chosen_port;
    sock->state = MICROS_VFS_SOCK_BOUND;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_listen(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *sock,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint32_t backlog = request->argument;

    if (request->grant != 0 || request->grant_offset != 0 || request->count != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->sock_type != MICROS_VFS_SOCK_STREAM) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->state == MICROS_VFS_SOCK_CONNECTED || sock->state == MICROS_VFS_SOCK_CONNECTING
        || sock->state == MICROS_VFS_SOCK_CLOSED_PEER) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->state == MICROS_VFS_SOCK_UNBOUND) {
        if (sock->domain == MICROS_VFS_AF_UNIX) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        uint16_t port = 0;

        if (!sock_alloc_ephemeral_port(state, MICROS_VFS_SOCK_STREAM, 0, &port)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ADDR_IN_USE, action);
            return MICROS_VFS_CORE_OK;
        }
        sock->local_ipv4 = 0;
        sock->local_port = port;
    }
    if (backlog == 0) {
        backlog = 1;
    }
    if (backlog > MICROS_VFS_SOCKET_BACKLOG_MAX) {
        backlog = MICROS_VFS_SOCKET_BACKLOG_MAX;
    }
    sock->backlog_limit = (uint16_t)backlog;
    if (sock->domain == MICROS_VFS_AF_UNIX) {
        sock->peer_pid = proc->semantic_pid;
        sock->peer_uid = proc->euid;
        sock->peer_gid = proc->egid;
    }
    sock->state = MICROS_VFS_SOCK_LISTENING;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error complete_accept_now(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *listener,
    uint32_t accept_flags,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    size_t new_fd = 0;
    size_t new_file = 0;
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;

    vfs_zero_bytes(&wire, sizeof(wire));

    if (!vfs_find_free_descriptor(state, process_slot, 0, &new_fd)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_open_files(state, 1, &new_file)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OPEN_FILE_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    uint16_t child_ref = listener->accept_queue[listener->accept_head];
    struct micros_vfs_socket *child = &state->sockets[child_ref - 1];

    vfs_socket_fill_addr_wire(child, true, &wire.addr);
    if (request->grant != 0) {
        enum micros_vfs_core_error err = copy_wire_to_app(request, io, &wire, &res);

        if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
            if (err == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, res, action);
            }
            return err;
        }
    }
    listener->accept_queue[listener->accept_head] = 0;
    listener->accept_head = (uint16_t)(
        (listener->accept_head + 1U) % MICROS_VFS_SOCKET_BACKLOG_MAX
    );
    --listener->accept_count;
    child->listener = 0;
    child->open_refs = 1;
    state->open_files[new_file] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE,
        .kind = MICROS_VFS_OBJECT_SOCKET,
        .access = MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE,
        .open_flags = sock_flags_to_open_flags(accept_flags),
        .reference_count = 1,
        .socket = child_ref,
    };
    proc->descriptors[new_fd] = (uint16_t)(new_file + 1U);
    proc->descriptor_flags[new_fd] = sock_flags_to_fd_flags(accept_flags);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)new_fd;
    return vfs_poll_wake(state, io);
}

static enum micros_vfs_core_error handle_accept(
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
    uint32_t accept_flags = request->argument;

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
    if (sock->sock_type != MICROS_VFS_SOCK_STREAM) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->state != MICROS_VFS_SOCK_LISTENING) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->accept_count > 0) {
        return complete_accept_now(state, process_slot, sock, accept_flags, request, io, action);
    }
    if ((open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_AGAIN, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.endpoint == request->source) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->reply_application == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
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
        .fd_flags = sock_flags_to_fd_flags(accept_flags),
    };

    vfs_socket_enqueue_waiter(state, process_slot, sock_ref, false, &waiter);
    vfs_zero_bytes(action, sizeof(*action));
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_connect(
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
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error err;

    vfs_zero_bytes(&wire, sizeof(wire));

    if (request->argument != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    err = copy_wire_from_app(request, io, &wire, &res);
    if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, res, action);
        }
        return err;
    }
    if (sock->sock_type == MICROS_VFS_SOCK_DGRAM && wire.addr.family == MICROS_VFS_AF_UNSPEC) {
        /* POSIX: connect(AF_UNSPEC) dissolves a datagram socket association. */
        sock->peer = 0;
        sock->peer_ipv4 = 0;
        sock->peer_port = 0;
        sock->peer_path_len = 0;
        vfs_zero_bytes(sock->peer_path, sizeof(sock->peer_path));
        if (sock->state == MICROS_VFS_SOCK_CONNECTED || sock->state == MICROS_VFS_SOCK_CLOSED_PEER) {
            sock->state = (sock->local_port != 0 || sock->bound_node != 0)
                ? MICROS_VFS_SOCK_BOUND : MICROS_VFS_SOCK_UNBOUND;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (wire.addr.family != sock->domain) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_AF_NO_SUPPORT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->sock_type == MICROS_VFS_SOCK_STREAM) {
        if (sock->state == MICROS_VFS_SOCK_CONNECTING) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ALREADY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (sock->state == MICROS_VFS_SOCK_CONNECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_IS_CONN, action);
            return MICROS_VFS_CORE_OK;
        }
        if (sock->state == MICROS_VFS_SOCK_LISTENING || sock->state == MICROS_VFS_SOCK_CLOSED_PEER) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
    }

    if (sock->domain == MICROS_VFS_AF_UNIX) {
        uint64_t target_node = 0;
        uint16_t target_ref = 0;

        err = vfs_namespace_lookup_socket_node(
            state, process_slot, wire.addr.path, wire.addr.path_len, io, &target_node, &res
        );
        if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
            if (err == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, res, action);
            }
            return err;
        }
        if (!vfs_socket_find_unix_bound(state, target_node, &target_ref)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_CONN_REFUSED, action);
            return MICROS_VFS_CORE_OK;
        }
        struct micros_vfs_socket *target = &state->sockets[target_ref - 1];

        if (target->sock_type != sock->sock_type) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_PROTO_TYPE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (sock->sock_type == MICROS_VFS_SOCK_DGRAM) {
            sock->peer = target_ref;
            sock->peer_path_len = (uint16_t)wire.addr.path_len;
            sock_copy_bytes(sock->peer_path, wire.addr.path, wire.addr.path_len);
            sock->state = MICROS_VFS_SOCK_CONNECTED;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        /* AF_UNIX SOCK_STREAM connect -> enqueue server child onto listener */
        if (target->state != MICROS_VFS_SOCK_LISTENING
            || target->accept_count >= target->backlog_limit) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_CONN_REFUSED, action);
            return MICROS_VFS_CORE_OK;
        }
        size_t child_slot = 0;

        if (!sock_find_free(state, &child_slot)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_BUFS, action);
            return MICROS_VFS_CORE_OK;
        }
        uint16_t child_ref = (uint16_t)(child_slot + 1U);
        struct micros_vfs_socket *child = &state->sockets[child_slot];

        sock_init_slot(child, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_STREAM, 0);
        child->state = MICROS_VFS_SOCK_CONNECTED;
        child->open_refs = 0;
        child->listener = target_ref;
        child->peer = sock_ref;
        child->local_path_len = target->local_path_len;
        sock_copy_bytes(child->local_path, target->local_path, target->local_path_len);
        child->peer_path_len = sock->local_path_len;
        sock_copy_bytes(child->peer_path, sock->local_path, sock->local_path_len);
        child->peer_pid = proc->semantic_pid;
        child->peer_uid = proc->euid;
        child->peer_gid = proc->egid;

        sock->peer = child_ref;
        sock->peer_path_len = target->local_path_len;
        sock_copy_bytes(sock->peer_path, target->local_path, target->local_path_len);
        sock->peer_pid = target->peer_pid;
        sock->peer_uid = target->peer_uid;
        sock->peer_gid = target->peer_gid;
        sock->state = MICROS_VFS_SOCK_CONNECTED;

        uint16_t tail = (uint16_t)(
            (target->accept_head + target->accept_count) % MICROS_VFS_SOCKET_BACKLOG_MAX
        );
        target->accept_queue[tail] = child_ref;
        ++target->accept_count;
        if (vfs_socket_wake(state, target_ref, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return vfs_poll_wake(state, io);
    }

    /* AF_INET loopback connect */
    if (!sock_ipv4_is_routable(wire.addr.ipv4)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NET_UNREACH, action);
        return MICROS_VFS_CORE_OK;
    }
    if (wire.addr.port == 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ADDR_NOT_AVAIL, action);
        return MICROS_VFS_CORE_OK;
    }
    uint32_t dst_ip = sock_ipv4_resolve_dest(wire.addr.ipv4);

    if (sock->sock_type == MICROS_VFS_SOCK_DGRAM) {
        if (sock->local_port == 0) {
            uint16_t port = 0;

            if (!sock_alloc_ephemeral_port(
                    state, sock->sock_type, sock_loopback_ipv4_nbo(), &port
                )) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_ADDR_IN_USE, action);
                return MICROS_VFS_CORE_OK;
            }
            sock->local_ipv4 = sock_loopback_ipv4_nbo();
            sock->local_port = port;
        } else if (sock->local_ipv4 == 0) {
            sock->local_ipv4 = sock_loopback_ipv4_nbo();
        }
        sock->peer = 0;
        sock->peer_ipv4 = dst_ip;
        sock->peer_port = wire.addr.port;
        sock->state = MICROS_VFS_SOCK_CONNECTED;
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    /* AF_INET TCP connect: validate listener, backlog, and slot before allocating ephemeral port. */
    uint16_t listener_ref = 0;

    if (!sock_find_inet_listener(state, dst_ip, wire.addr.port, &listener_ref)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_CONN_REFUSED, action);
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_socket *listener = &state->sockets[listener_ref - 1];

    if (listener->accept_count >= listener->backlog_limit) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_CONN_REFUSED, action);
        return MICROS_VFS_CORE_OK;
    }
    size_t child_slot = 0;

    if (!sock_find_free(state, &child_slot)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_BUFS, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->local_port == 0) {
        uint16_t port = 0;

        if (!sock_alloc_ephemeral_port(state, sock->sock_type, sock_loopback_ipv4_nbo(), &port)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ADDR_IN_USE, action);
            return MICROS_VFS_CORE_OK;
        }
        sock->local_ipv4 = sock_loopback_ipv4_nbo();
        sock->local_port = port;
    } else if (sock->local_ipv4 == 0) {
        sock->local_ipv4 = sock_loopback_ipv4_nbo();
    }
    uint16_t child_ref = (uint16_t)(child_slot + 1U);
    struct micros_vfs_socket *child = &state->sockets[child_slot];

    sock_init_slot(child, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, MICROS_VFS_IPPROTO_TCP);
    child->state = MICROS_VFS_SOCK_CONNECTED;
    child->open_refs = 0;
    child->listener = listener_ref;
    child->peer = sock_ref;
    child->local_ipv4 = dst_ip;
    child->local_port = wire.addr.port;
    child->peer_ipv4 = sock->local_ipv4;
    child->peer_port = sock->local_port;
    child->reuseaddr = listener->reuseaddr;
    child->tcp_nodelay = listener->tcp_nodelay;

    sock->peer = child_ref;
    sock->peer_ipv4 = dst_ip;
    sock->peer_port = wire.addr.port;
    sock->so_error = 0;
    bool nonblock = (open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0;

    sock->state = nonblock ? MICROS_VFS_SOCK_CONNECTING : MICROS_VFS_SOCK_CONNECTED;

    uint16_t tail = (uint16_t)(
        (listener->accept_head + listener->accept_count) % MICROS_VFS_SOCKET_BACKLOG_MAX
    );
    listener->accept_queue[tail] = child_ref;
    ++listener->accept_count;
    if (vfs_socket_wake(state, listener_ref, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(
        request,
        nonblock ? MICROS_VFS_RESULT_IN_PROGRESS : MICROS_VFS_RESULT_OK,
        action
    );
    return vfs_poll_wake(state, io);
}

static enum micros_vfs_core_error handle_shutdown(
    struct micros_vfs_state *state,
    struct micros_vfs_socket *sock,
    uint16_t sock_ref,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint32_t how = request->argument;

    if (request->grant != 0 || request->grant_offset != 0 || request->count != 0
        || how > MICROS_VFS_SHUT_RDWR) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->state != MICROS_VFS_SOCK_CONNECTED && sock->state != MICROS_VFS_SOCK_CONNECTING
        && sock->state != MICROS_VFS_SOCK_CLOSED_PEER) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_CONN, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sock->state == MICROS_VFS_SOCK_CONNECTING) {
        sock->state = MICROS_VFS_SOCK_CONNECTED;
    }
    if (how == MICROS_VFS_SHUT_RD || how == MICROS_VFS_SHUT_RDWR) {
        sock->shut_rd = 1;
    }
    if (how == MICROS_VFS_SHUT_WR || how == MICROS_VFS_SHUT_RDWR) {
        sock->shut_wr = 1;
        if (sock->peer != 0 && sock->sock_type == MICROS_VFS_SOCK_STREAM) {
            state->sockets[sock->peer - 1].peer_shut_wr = 1;
        }
    }
    if (vfs_socket_wake(state, sock_ref, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (sock->peer != 0 && vfs_socket_wake(state, sock->peer, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return vfs_poll_wake(state, io);
}

static enum micros_vfs_core_error handle_getname(
    struct micros_vfs_socket *sock,
    bool peer_addr,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error err;

    vfs_zero_bytes(&wire, sizeof(wire));
    bool finish_connecting = false;

    if (request->argument != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (peer_addr) {
        if (sock->state == MICROS_VFS_SOCK_CONNECTING) {
            finish_connecting = true;
        } else if (sock->state != MICROS_VFS_SOCK_CONNECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_CONN, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    vfs_socket_fill_addr_wire(sock, peer_addr, &wire.addr);
    err = copy_wire_to_app(request, io, &wire, &res);
    if (err != MICROS_VFS_CORE_OK) {
        return err;
    }
    if (res == MICROS_VFS_RESULT_OK && finish_connecting) {
        sock->state = sock->peer != 0 ? MICROS_VFS_SOCK_CONNECTED : MICROS_VFS_SOCK_CLOSED_PEER;
    }
    vfs_prepare_result(request, res, action);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_getsockopt(
    struct micros_vfs_socket *sock,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint32_t level = request->argument >> 16;
    uint32_t opt = request->argument & UINT32_C(0xffff);
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error err;

    vfs_zero_bytes(&wire, sizeof(wire));
    bool clear_so_error = false;

    if (level == MICROS_VFS_SOL_SOCKET) {
        switch (opt) {
        case MICROS_VFS_SO_REUSEADDR:
            wire.opt_val[0] = sock->reuseaddr;
            break;
        case MICROS_VFS_SO_TYPE:
            wire.opt_val[0] = sock->sock_type;
            break;
        case MICROS_VFS_SO_DOMAIN:
            wire.opt_val[0] = sock->domain;
            break;
        case MICROS_VFS_SO_PROTOCOL:
            wire.opt_val[0] = sock->protocol;
            break;
        case MICROS_VFS_SO_ACCEPTCONN:
            wire.opt_val[0] = sock->state == MICROS_VFS_SOCK_LISTENING ? 1U : 0U;
            break;
        case MICROS_VFS_SO_ERROR:
            wire.opt_val[0] = (uint32_t)sock->so_error;
            clear_so_error = true;
            break;
        case MICROS_VFS_SO_BROADCAST:
            wire.opt_val[0] = sock->broadcast;
            break;
        case MICROS_VFS_SO_KEEPALIVE:
            wire.opt_val[0] = sock->keepalive;
            break;
        case MICROS_VFS_SO_SNDBUF:
            wire.opt_val[0] = sock->sndbuf;
            break;
        case MICROS_VFS_SO_RCVBUF:
            wire.opt_val[0] = sock->rcvbuf;
            break;
        case MICROS_VFS_SO_LINGER:
            wire.opt_val[0] = sock->linger_onoff;
            wire.opt_val[1] = sock->linger_sec;
            break;
        case MICROS_VFS_SO_RCVTIMEO:
            wire.opt_val[0] = (uint32_t)sock->rcvtimeo_sec;
            wire.opt_val[1] = (uint32_t)(sock->rcvtimeo_sec >> 32);
            wire.opt_val[2] = (uint32_t)sock->rcvtimeo_usec;
            wire.opt_val[3] = (uint32_t)(sock->rcvtimeo_usec >> 32);
            break;
        case MICROS_VFS_SO_SNDTIMEO:
            wire.opt_val[0] = (uint32_t)sock->sndtimeo_sec;
            wire.opt_val[1] = (uint32_t)(sock->sndtimeo_sec >> 32);
            wire.opt_val[2] = (uint32_t)sock->sndtimeo_usec;
            wire.opt_val[3] = (uint32_t)(sock->sndtimeo_usec >> 32);
            break;
        case MICROS_VFS_SO_PEERCRED:
            if (sock->domain != MICROS_VFS_AF_UNIX) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_NO_PROTO_OPT, action);
                return MICROS_VFS_CORE_OK;
            }
            wire.opt_val[0] = (uint32_t)sock->peer_pid;
            wire.opt_val[1] = (uint32_t)(sock->peer_pid >> 32);
            wire.opt_val[2] = sock->peer_uid;
            wire.opt_val[3] = sock->peer_gid;
            break;
        default:
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_PROTO_OPT, action);
            return MICROS_VFS_CORE_OK;
        }
    } else if (level == MICROS_VFS_IPPROTO_TCP && opt == MICROS_VFS_TCP_NODELAY) {
        if (sock->domain != MICROS_VFS_AF_INET || sock->sock_type != MICROS_VFS_SOCK_STREAM) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_PROTO_OPT, action);
            return MICROS_VFS_CORE_OK;
        }
        wire.opt_val[0] = sock->tcp_nodelay;
    } else {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_PROTO_OPT, action);
        return MICROS_VFS_CORE_OK;
    }
    err = copy_wire_to_app(request, io, &wire, &res);
    if (err != MICROS_VFS_CORE_OK) {
        return err;
    }
    if (res == MICROS_VFS_RESULT_OK && clear_so_error) {
        if (sock->state == MICROS_VFS_SOCK_CONNECTING) {
            sock->state = sock->peer != 0
                ? MICROS_VFS_SOCK_CONNECTED : MICROS_VFS_SOCK_CLOSED_PEER;
        }
        sock->so_error = 0;
    }
    vfs_prepare_result(request, res, action);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error handle_setsockopt(
    struct micros_vfs_socket *sock,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint32_t level = request->argument >> 16;
    uint32_t opt = request->argument & UINT32_C(0xffff);
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error err;

    vfs_zero_bytes(&wire, sizeof(wire));

    err = copy_wire_from_app(request, io, &wire, &res);
    if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, res, action);
        }
        return err;
    }
    if (level == MICROS_VFS_SOL_SOCKET) {
        switch (opt) {
        case MICROS_VFS_SO_REUSEADDR:
            sock->reuseaddr = wire.opt_val[0] != 0 ? 1U : 0U;
            break;
        case MICROS_VFS_SO_BROADCAST:
            sock->broadcast = wire.opt_val[0] != 0 ? 1U : 0U;
            break;
        case MICROS_VFS_SO_KEEPALIVE:
            sock->keepalive = wire.opt_val[0] != 0 ? 1U : 0U;
            break;
        case MICROS_VFS_SO_SNDBUF:
            sock->sndbuf = wire.opt_val[0] < 256U ? 256U
                : (wire.opt_val[0] > MICROS_VFS_SOCKET_BUF_SIZE
                    ? MICROS_VFS_SOCKET_BUF_SIZE : wire.opt_val[0]);
            break;
        case MICROS_VFS_SO_RCVBUF:
            sock->rcvbuf = wire.opt_val[0] < 256U ? 256U
                : (wire.opt_val[0] > MICROS_VFS_SOCKET_BUF_SIZE
                    ? MICROS_VFS_SOCKET_BUF_SIZE : wire.opt_val[0]);
            break;
        case MICROS_VFS_SO_LINGER:
            sock->linger_onoff = wire.opt_val[0] != 0 ? 1U : 0U;
            sock->linger_sec = wire.opt_val[1];
            break;
        case MICROS_VFS_SO_RCVTIMEO: {
            uint64_t sec = (uint64_t)wire.opt_val[0] | ((uint64_t)wire.opt_val[1] << 32);
            uint64_t usec = (uint64_t)wire.opt_val[2] | ((uint64_t)wire.opt_val[3] << 32);

            if ((int64_t)sec < 0 || usec >= UINT64_C(1000000)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
                return MICROS_VFS_CORE_OK;
            }
            sock->rcvtimeo_sec = sec;
            sock->rcvtimeo_usec = usec;
            break;
        }
        case MICROS_VFS_SO_SNDTIMEO: {
            uint64_t sec = (uint64_t)wire.opt_val[0] | ((uint64_t)wire.opt_val[1] << 32);
            uint64_t usec = (uint64_t)wire.opt_val[2] | ((uint64_t)wire.opt_val[3] << 32);

            if ((int64_t)sec < 0 || usec >= UINT64_C(1000000)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
                return MICROS_VFS_CORE_OK;
            }
            sock->sndtimeo_sec = sec;
            sock->sndtimeo_usec = usec;
            break;
        }
        default:
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_PROTO_OPT, action);
            return MICROS_VFS_CORE_OK;
        }
    } else if (level == MICROS_VFS_IPPROTO_TCP && opt == MICROS_VFS_TCP_NODELAY) {
        if (sock->domain != MICROS_VFS_AF_INET || sock->sock_type != MICROS_VFS_SOCK_STREAM) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_PROTO_OPT, action);
            return MICROS_VFS_CORE_OK;
        }
        sock->tcp_nodelay = wire.opt_val[0] != 0 ? 1U : 0U;
    } else {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_PROTO_OPT, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_socket_handle(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_open_file *open_file = NULL;
    size_t open_slot = 0;
    enum micros_vfs_result res;

    if (request->path_length != 0 || request->open_flags != 0 || request->mode != 0
        || request->target_descriptor != 0 || request->seek_offset != 0
        || request->lock_length != 0 || request->flags != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->command == MICROS_VFS_SOCKET_CREATE) {
        if (
            vfs_net_is_active(state, io)
            && (request->descriptor == MICROS_VFS_AF_INET
                || request->descriptor == MICROS_VFS_AF_INET6)
        ) {
            return vfs_net_handle_create(state, process_slot, request, io, action);
        }
        return handle_create(state, process_slot, request, action);
    }
    if (request->command == MICROS_VFS_SOCKET_PAIR) {
        return handle_pair(state, process_slot, request, action);
    }
    res = vfs_resolve_descriptor(state, process_slot, request->descriptor, &open_slot, &open_file);
    if (res != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    if (open_file->kind != MICROS_VFS_OBJECT_SOCKET) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SOCK, action);
        return MICROS_VFS_CORE_OK;
    }
    uint16_t sock_ref = open_file->socket;
    struct micros_vfs_socket *sock = &state->sockets[sock_ref - 1];

    if (sock->net_handle != 0U || sock->net_reset != 0U) {
        return vfs_net_handle_socket(
            state, process_slot, open_file, sock, sock_ref, request, io, action
        );
    }

    switch ((enum micros_vfs_socket_command)request->command) {
    case MICROS_VFS_SOCKET_BIND:
        return handle_bind(state, process_slot, sock, (size_t)(sock_ref - 1U), request, io, action);
    case MICROS_VFS_SOCKET_LISTEN:
        return handle_listen(state, process_slot, sock, request, action);
    case MICROS_VFS_SOCKET_ACCEPT:
        return handle_accept(state, process_slot, open_file, sock, sock_ref, request, io, action);
    case MICROS_VFS_SOCKET_CONNECT:
        return handle_connect(state, process_slot, open_file, sock, sock_ref, request, io, action);
    case MICROS_VFS_SOCKET_SEND:
        return vfs_socket_handle_send(state, process_slot, open_file, request, io, action);
    case MICROS_VFS_SOCKET_RECV:
        return vfs_socket_handle_recv(state, process_slot, open_file, request, io, action);
    case MICROS_VFS_SOCKET_SHUTDOWN:
        return handle_shutdown(state, sock, sock_ref, request, io, action);
    case MICROS_VFS_SOCKET_GETSOCKNAME:
        return handle_getname(sock, false, request, io, action);
    case MICROS_VFS_SOCKET_GETPEERNAME:
        return handle_getname(sock, true, request, io, action);
    case MICROS_VFS_SOCKET_GETSOCKOPT:
        return handle_getsockopt(sock, request, io, action);
    case MICROS_VFS_SOCKET_SETSOCKOPT:
        return handle_setsockopt(sock, request, io, action);
    case MICROS_VFS_SOCKET_CREATE:
    case MICROS_VFS_SOCKET_PAIR:
    default:
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
}

static bool validate_waiter_chain(
    const struct micros_vfs_state *state,
    uint16_t sock_ref,
    bool is_tx,
    size_t *total_waiters
)
{
    const struct micros_vfs_socket *sock = &state->sockets[sock_ref - 1];
    uint16_t head = is_tx ? sock->tx_waiter_first : sock->rx_waiter_first;
    uint16_t tail = is_tx ? sock->tx_waiter_last : sock->rx_waiter_last;
    uint16_t prev = 0;
    uint16_t cur = head;
    size_t steps = 0;

    if ((head == 0) != (tail == 0)) {
        return false;
    }
    while (cur != 0) {
        if (++steps > MICROS_VFS_PROCESS_CAPACITY
            || !vfs_reference_is_valid(cur, MICROS_VFS_PROCESS_CAPACITY)) {
            return false;
        }
        size_t pslot = (size_t)(cur - 1U);
        const struct micros_vfs_process_record *proc = &state->processes[pslot];
        const struct micros_vfs_socket_waiter *w = &state->waiters[pslot].socket;

        if (proc->state != MICROS_VFS_PROCESS_ACTIVE
            || proc->waiter_kind != MICROS_VFS_WAITER_SOCKET
            || w->socket != sock_ref || w->previous != prev
            || w->endpoint != proc->endpoint || w->reply_token == 0
            || w->reserved != 0
            || (is_tx ? (w->op != MICROS_VFS_SOCK_WAIT_SEND
                         && w->op != MICROS_VFS_SOCK_WAIT_CONNECT)
                      : (w->op != MICROS_VFS_SOCK_WAIT_ACCEPT
                         && w->op != MICROS_VFS_SOCK_WAIT_RECV))) {
            return false;
        }
        ++(*total_waiters);
        prev = cur;
        cur = w->next;
    }
    return prev == tail;
}

bool vfs_socket_state_is_valid(const struct micros_vfs_state *state)
{
    size_t counted_waiters = 0;
    size_t active_waiters = 0;

    for (size_t s = 0; s < MICROS_VFS_SOCKET_CAPACITY; ++s) {
        const struct micros_vfs_socket *sock = &state->sockets[s];
        uint16_t self_ref = (uint16_t)(s + 1U);

        if (sock->state == MICROS_VFS_SOCK_FREE) {
            if (!vfs_bytes_are_zero(sock, sizeof(*sock))) {
                return false;
            }
            continue;
        }
        if (sock->state > MICROS_VFS_SOCK_CLOSED_PEER
            || (sock->domain != MICROS_VFS_AF_UNIX && sock->domain != MICROS_VFS_AF_INET
                && !((sock->net_handle != 0U || sock->net_reset != 0U)
                     && sock->domain == MICROS_VFS_AF_INET6))
            || (sock->sock_type != MICROS_VFS_SOCK_STREAM
                && sock->sock_type != MICROS_VFS_SOCK_DGRAM
                && !((sock->net_handle != 0U || sock->net_reset != 0U)
                     && sock->sock_type == MICROS_VFS_SOCK_RAW))
            || sock->rx_head >= MICROS_VFS_SOCKET_BUF_SIZE
            || sock->rx_count > MICROS_VFS_SOCKET_BUF_SIZE
            || sock->dgram_head >= MICROS_VFS_SOCKET_DGRAM_MAX
            || sock->dgram_count > MICROS_VFS_SOCKET_DGRAM_MAX
            || sock->rights_head >= MICROS_VFS_SOCKET_RIGHTS_MAX
            || sock->rights_count > MICROS_VFS_SOCKET_RIGHTS_MAX
            || sock->accept_head >= MICROS_VFS_SOCKET_BACKLOG_MAX
            || sock->accept_count > MICROS_VFS_SOCKET_BACKLOG_MAX
            || sock->local_path_len >= MICROS_VFS_SOCKET_UNIX_PATH_MAX
            || sock->peer_path_len >= MICROS_VFS_SOCKET_UNIX_PATH_MAX) {
            return false;
        }
        /* Exact open_file ref count check */
        size_t frefs = 0;

        for (size_t f = 0; f < MICROS_VFS_OPEN_FILE_CAPACITY; ++f) {
            const struct micros_vfs_open_file *of = &state->open_files[f];

            if (of->state == MICROS_VFS_OPEN_FILE_ACTIVE
                && of->kind == MICROS_VFS_OBJECT_SOCKET && of->socket == self_ref) {
                ++frefs;
            }
        }
        if (frefs != sock->open_refs) {
            return false;
        }
        if (sock->open_refs == 0) {
            if (!vfs_reference_is_valid(sock->listener, MICROS_VFS_SOCKET_CAPACITY)) {
                return false;
            }
            const struct micros_vfs_socket *l = &state->sockets[sock->listener - 1];
            bool found = false;

            for (uint16_t k = 0; k < l->accept_count; ++k) {
                uint16_t idx = (uint16_t)((l->accept_head + k) % MICROS_VFS_SOCKET_BACKLOG_MAX);

                if (l->accept_queue[idx] == self_ref) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return false;
            }
        } else if (sock->listener != 0) {
            return false;
        }
        /* Symmetric stream peer check (SOCK_DGRAM may self-connect to own path) */
        if (sock->peer != 0) {
            if (!vfs_reference_is_valid(sock->peer, MICROS_VFS_SOCKET_CAPACITY)
                || (sock->sock_type == MICROS_VFS_SOCK_STREAM && sock->peer == self_ref)) {
                return false;
            }
            const struct micros_vfs_socket *peer = &state->sockets[sock->peer - 1];

            if (peer->state == MICROS_VFS_SOCK_FREE) {
                return false;
            }
            if (sock->sock_type == MICROS_VFS_SOCK_STREAM && peer->peer != self_ref) {
                return false;
            }
        }
        /* Datagram & rights accounting */
        if (sock->sock_type == MICROS_VFS_SOCK_DGRAM) {
            size_t dbytes = 0;
            size_t drights = 0;

            for (uint16_t k = 0; k < sock->dgram_count; ++k) {
                uint16_t idx = (uint16_t)((sock->dgram_head + k) % MICROS_VFS_SOCKET_DGRAM_MAX);

                dbytes += sock->dgrams[idx].length;
                drights += sock->dgrams[idx].rights_count;
            }
            if (dbytes != sock->rx_count || drights != sock->rights_count) {
                return false;
            }
        } else {
            size_t drights = 0;

            for (uint16_t k = 0; k < sock->dgram_count; ++k) {
                uint16_t idx = (uint16_t)((sock->dgram_head + k) % MICROS_VFS_SOCKET_DGRAM_MAX);

                drights += sock->dgrams[idx].rights_count;
            }
            if (drights != sock->rights_count) {
                return false;
            }
        }
        for (uint16_t k = 0; k < sock->rights_count; ++k) {
            uint16_t idx = (uint16_t)((sock->rights_head + k) % MICROS_VFS_SOCKET_RIGHTS_MAX);
            uint16_t fref = sock->rights_files[idx];

            if (!vfs_reference_is_valid(fref, MICROS_VFS_OPEN_FILE_CAPACITY)
                || state->open_files[fref - 1].state != MICROS_VFS_OPEN_FILE_ACTIVE) {
                return false;
            }
        }
        if (!validate_waiter_chain(state, self_ref, false, &counted_waiters)
            || !validate_waiter_chain(state, self_ref, true, &counted_waiters)) {
            return false;
        }
    }
    for (size_t p = 0; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
        if (state->processes[p].state == MICROS_VFS_PROCESS_ACTIVE
            && state->processes[p].waiter_kind == MICROS_VFS_WAITER_SOCKET) {
            ++active_waiters;
        }
    }
    return counted_waiters == active_waiters;
}
