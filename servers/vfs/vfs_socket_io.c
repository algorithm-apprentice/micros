#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

static uint32_t sock_be32_io(uint32_t v)
{
    return ((v & UINT32_C(0x000000ff)) << 24)
        | ((v & UINT32_C(0x0000ff00)) << 8)
        | ((v & UINT32_C(0x00ff0000)) >> 8)
        | ((v & UINT32_C(0xff000000)) >> 24);
}

static uint16_t sock_be16_io(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t sock_loopback_nbo(void)
{
    return sock_be32_io(UINT32_C(0x7f000001));
}

static void ring_push(struct micros_vfs_socket *dst, const uint8_t *src, size_t len)
{
    size_t tail = ((size_t)dst->rx_head + (size_t)dst->rx_count) % MICROS_VFS_SOCKET_BUF_SIZE;
    size_t first = MICROS_VFS_SOCKET_BUF_SIZE - tail;

    if (first > len) {
        first = len;
    }
    vfs_copy_bytes(&dst->rx_buf[tail], src, first);
    if (len > first) {
        vfs_copy_bytes(dst->rx_buf, src + first, len - first);
    }
    dst->rx_count = (uint16_t)((size_t)dst->rx_count + len);
}

static void ring_peek(const struct micros_vfs_socket *src, uint8_t *dst, size_t len)
{
    size_t head = src->rx_head;
    size_t first = MICROS_VFS_SOCKET_BUF_SIZE - head;

    if (first > len) {
        first = len;
    }
    vfs_copy_bytes(dst, &src->rx_buf[head], first);
    if (len > first) {
        vfs_copy_bytes(dst + first, src->rx_buf, len - first);
    }
}

static void ring_drop(struct micros_vfs_socket *sock, size_t len)
{
    if (len >= sock->rx_count) {
        sock->rx_head = 0;
        sock->rx_count = 0;
    } else {
        sock->rx_head = (uint16_t)(((size_t)sock->rx_head + len) % MICROS_VFS_SOCKET_BUF_SIZE);
        sock->rx_count = (uint16_t)(sock->rx_count - len);
    }
}

/* Prevent reference cycles when passing AF_UNIX socket fds via SCM_RIGHTS. */
static bool rights_would_cycle(
    const struct micros_vfs_state *state,
    uint16_t target_sock_ref,
    uint16_t open_file_ref
)
{
    const struct micros_vfs_open_file *of = &state->open_files[open_file_ref - 1];

    if (of->kind != MICROS_VFS_OBJECT_SOCKET) {
        return false;
    }
    uint8_t visited[MICROS_VFS_SOCKET_CAPACITY] = {0};
    uint16_t queue[MICROS_VFS_SOCKET_CAPACITY];
    size_t qh = 0;
    size_t qt = 0;

    if (of->socket == target_sock_ref) {
        return true;
    }
    visited[of->socket - 1] = 1;
    queue[qt++] = of->socket;
    while (qh < qt) {
        const struct micros_vfs_socket *cur = &state->sockets[queue[qh++] - 1];

        for (uint16_t k = 0; k < cur->rights_count; ++k) {
            uint16_t idx = (uint16_t)((cur->rights_head + k) % MICROS_VFS_SOCKET_RIGHTS_MAX);
            uint16_t fref = cur->rights_files[idx];
            const struct micros_vfs_open_file *f = &state->open_files[fref - 1];

            if (f->kind != MICROS_VFS_OBJECT_SOCKET) {
                continue;
            }
            if (f->socket == target_sock_ref) {
                return true;
            }
            if (!visited[f->socket - 1]) {
                visited[f->socket - 1] = 1;
                queue[qt++] = f->socket;
            }
        }
        for (uint16_t k = 0; k < cur->accept_count; ++k) {
            uint16_t idx = (uint16_t)((cur->accept_head + k) % MICROS_VFS_SOCKET_BACKLOG_MAX);
            uint16_t cref = cur->accept_queue[idx];

            if (cref == target_sock_ref) {
                return true;
            }
            if (!visited[cref - 1]) {
                visited[cref - 1] = 1;
                queue[qt++] = cref;
            }
        }
    }
    return false;
}

static bool find_inet_dgram_target(
    const struct micros_vfs_state *state,
    uint32_t dst_ipv4_nbo,
    uint16_t dst_port_nbo,
    uint16_t *socket_ref
)
{
    uint16_t wildcard = 0;

    for (size_t i = 0; i < MICROS_VFS_SOCKET_CAPACITY; ++i) {
        const struct micros_vfs_socket *s = &state->sockets[i];

        if (s->state != MICROS_VFS_SOCK_FREE && s->domain == MICROS_VFS_AF_INET
            && s->sock_type == MICROS_VFS_SOCK_DGRAM && s->local_port == dst_port_nbo) {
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

static bool alloc_ephemeral_udp_port(struct micros_vfs_state *state, uint16_t *port_nbo_out)
{
    uint32_t start = state->next_ephemeral_port;

    if (start < 49152U || start > 65535U) {
        start = 49152U;
    }
    uint32_t span = 65535U - 49152U + 1U;

    for (uint32_t step = 0; step < span; ++step) {
        uint16_t host_port = (uint16_t)(49152U + ((start - 49152U + step) % span));
        uint16_t nbo = sock_be16_io(host_port);
        uint16_t dummy = 0;

        if (!find_inet_dgram_target(state, sock_loopback_nbo(), nbo, &dummy)) {
            state->next_ephemeral_port = host_port == 65535U ? 49152U : (uint16_t)(host_port + 1U);
            *port_nbo_out = nbo;
            return true;
        }
    }
    return false;
}

static size_t stream_tracked_bytes(const struct micros_vfs_socket *sock)
{
    size_t sum = 0;

    for (uint16_t k = 0; k < sock->dgram_count; ++k) {
        uint16_t idx = (uint16_t)((sock->dgram_head + k) % MICROS_VFS_SOCKET_DGRAM_MAX);

        sum += (size_t)sock->dgrams[idx].port + (size_t)sock->dgrams[idx].length;
    }
    return sum;
}

struct socket_recv_plan {
    bool is_stream;
    bool peek;
    bool cloexec;
    bool clofork;
    bool transition_connecting;
    bool pop_dgram;
    bool wake_poll;
    uint8_t rights_count;
    uint8_t delivered_count;
    uint16_t dec_head_port;
    uint16_t leftover_to_next;
    uint16_t wake_peer;
    uint16_t chosen_fds[MICROS_VFS_SOCKET_SCM_RIGHTS_MAX];
    uint32_t drop_bytes;
    uint32_t ret_len;
    uint32_t copy_len;
};

static void plan_rights_delivery(
    const struct micros_vfs_state *state,
    size_t process_slot,
    uint8_t rights_count,
    uint8_t max_fds,
    struct micros_vfs_socket_wire *wire_out,
    struct socket_recv_plan *plan
)
{
    uint8_t limit = rights_count < max_fds ? rights_count : max_fds;
    uint8_t delivered = 0;
    size_t next_fd = 0;

    plan->rights_count = rights_count;
    for (uint8_t i = 0; i < limit; ++i) {
        size_t fd = 0;

        if (!vfs_find_free_descriptor(state, process_slot, next_fd, &fd)) {
            break;
        }
        plan->chosen_fds[delivered] = (uint16_t)fd;
        if (wire_out != NULL) {
            wire_out->fds[delivered] = (int32_t)fd;
        }
        ++delivered;
        next_fd = fd + 1U;
    }
    plan->delivered_count = delivered;
    if (wire_out != NULL) {
        wire_out->fd_count = delivered;
        if (delivered < rights_count) {
            wire_out->flags |= MICROS_VFS_MSG_CTRUNC;
        }
    }
}

static enum micros_vfs_core_error commit_recv_plan(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *sock,
    const struct socket_recv_plan *plan,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];

    if (plan->transition_connecting) {
        sock->state = sock->peer != 0 ? MICROS_VFS_SOCK_CONNECTED : MICROS_VFS_SOCK_CLOSED_PEER;
    }
    if (plan->peek) {
        return MICROS_VFS_CORE_OK;
    }
    if (plan->drop_bytes > 0) {
        ring_drop(sock, plan->drop_bytes);
    }
    if (plan->is_stream) {
        if (plan->dec_head_port > 0) {
            sock->dgrams[sock->dgram_head].port = (uint16_t)(
                sock->dgrams[sock->dgram_head].port - plan->dec_head_port
            );
        } else if (plan->pop_dgram) {
            vfs_zero_bytes(&sock->dgrams[sock->dgram_head], sizeof(sock->dgrams[sock->dgram_head]));
            sock->dgram_head = (uint16_t)(
                (sock->dgram_head + 1U) % MICROS_VFS_SOCKET_DGRAM_MAX
            );
            --sock->dgram_count;
            if (plan->leftover_to_next > 0 && sock->dgram_count > 0) {
                sock->dgrams[sock->dgram_head].port = (uint16_t)(
                    sock->dgrams[sock->dgram_head].port + plan->leftover_to_next
                );
            }
        }
    } else if (plan->pop_dgram) {
        vfs_zero_bytes(&sock->dgrams[sock->dgram_head], sizeof(sock->dgrams[sock->dgram_head]));
        sock->dgram_head = (uint16_t)((sock->dgram_head + 1U) % MICROS_VFS_SOCKET_DGRAM_MAX);
        --sock->dgram_count;
    }
    if (plan->rights_count > 0) {
        uint16_t popped[MICROS_VFS_SOCKET_SCM_RIGHTS_MAX] = {0};

        for (uint8_t i = 0; i < plan->rights_count; ++i) {
            uint16_t idx = (uint16_t)((sock->rights_head + i) % MICROS_VFS_SOCKET_RIGHTS_MAX);

            popped[i] = sock->rights_files[idx];
            sock->rights_files[idx] = 0;
        }
        sock->rights_head = (uint16_t)(
            (sock->rights_head + plan->rights_count) % MICROS_VFS_SOCKET_RIGHTS_MAX
        );
        sock->rights_count = (uint16_t)(sock->rights_count - plan->rights_count);
        for (uint8_t i = 0; i < plan->rights_count; ++i) {
            if (i < plan->delivered_count) {
                uint16_t fd = plan->chosen_fds[i];

                if (fd >= MICROS_VFS_DESCRIPTOR_CAPACITY || proc->descriptors[fd] != 0) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                proc->descriptors[fd] = popped[i];
                proc->descriptor_flags[fd] = (uint8_t)(
                    (plan->cloexec ? MICROS_VFS_FD_CLOEXEC : 0U)
                    | (plan->clofork ? MICROS_VFS_FD_CLOFORK : 0U)
                );
            } else if (vfs_release_open_file_reference(state, (size_t)(popped[i] - 1U), io)
                       != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error perform_stream_send(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *sock,
    const uint8_t *payload,
    uint32_t payload_len,
    const int32_t *send_fds,
    uint32_t fd_count,
    bool nonblock,
    enum micros_vfs_result *res_out,
    uint32_t *sent_out,
    bool *would_block,
    uint16_t *wake_ref_out
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint16_t frefs[MICROS_VFS_SOCKET_SCM_RIGHTS_MAX] = {0};

    *res_out = MICROS_VFS_RESULT_OK;
    *sent_out = 0;
    *would_block = false;
    *wake_ref_out = 0;
    if (sock->state == MICROS_VFS_SOCK_CONNECTING) {
        sock->state = sock->peer != 0 ? MICROS_VFS_SOCK_CONNECTED : MICROS_VFS_SOCK_CLOSED_PEER;
    }
    if (sock->state != MICROS_VFS_SOCK_CONNECTED && sock->state != MICROS_VFS_SOCK_CLOSED_PEER) {
        *res_out = MICROS_VFS_RESULT_NOT_CONN;
        return MICROS_VFS_CORE_OK;
    }
    if (fd_count > 0 && sock->domain != MICROS_VFS_AF_UNIX) {
        *res_out = MICROS_VFS_RESULT_NOT_SUPPORTED;
        return MICROS_VFS_CORE_OK;
    }
    if (sock->shut_wr) {
        *res_out = MICROS_VFS_RESULT_BROKEN_PIPE;
        return MICROS_VFS_CORE_OK;
    }
    if (sock->peer == 0 || sock->state == MICROS_VFS_SOCK_CLOSED_PEER) {
        *res_out = sock->peer_reset ? MICROS_VFS_RESULT_CONN_RESET : MICROS_VFS_RESULT_BROKEN_PIPE;
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_socket *peer = &state->sockets[sock->peer - 1];

    if (peer->shut_rd) {
        *res_out = MICROS_VFS_RESULT_BROKEN_PIPE;
        return MICROS_VFS_CORE_OK;
    }
    for (uint32_t i = 0; i < fd_count; ++i) {
        int32_t fd = send_fds[i];

        if (fd < 0 || fd >= MICROS_VFS_DESCRIPTOR_CAPACITY || proc->descriptors[fd] == 0) {
            *res_out = MICROS_VFS_RESULT_DESCRIPTOR;
            return MICROS_VFS_CORE_OK;
        }
        uint16_t fref = proc->descriptors[fd];

        if (state->open_files[fref - 1].reference_count == UINT32_MAX) {
            *res_out = MICROS_VFS_RESULT_OPEN_FILE_LIMIT;
            return MICROS_VFS_CORE_OK;
        }
        if (rights_would_cycle(state, sock->peer, fref)) {
            *res_out = MICROS_VFS_RESULT_LOOP;
            return MICROS_VFS_CORE_OK;
        }
        frefs[i] = fref;
    }
    if (payload_len == 0 && fd_count == 0) {
        return MICROS_VFS_CORE_OK;
    }
    uint32_t avail = (uint32_t)(MICROS_VFS_SOCKET_BUF_SIZE - peer->rx_count);
    bool rights_space_ok = fd_count == 0
        || ((uint32_t)peer->rights_count + fd_count <= MICROS_VFS_SOCKET_RIGHTS_MAX
            && peer->dgram_count < MICROS_VFS_SOCKET_DGRAM_MAX);
    bool data_space_ok = payload_len == 0 || avail > 0;

    if (!data_space_ok || !rights_space_ok) {
        if (nonblock) {
            *res_out = MICROS_VFS_RESULT_AGAIN;
        } else {
            *would_block = true;
        }
        return MICROS_VFS_CORE_OK;
    }
    uint32_t to_write = payload_len < avail ? payload_len : avail;

    if (fd_count > 0) {
        size_t tracked = stream_tracked_bytes(peer);
        uint16_t pre_bytes = (uint16_t)(peer->rx_count - tracked);
        uint16_t dslot = (uint16_t)(
            (peer->dgram_head + peer->dgram_count) % MICROS_VFS_SOCKET_DGRAM_MAX
        );

        vfs_zero_bytes(&peer->dgrams[dslot], sizeof(peer->dgrams[dslot]));
        peer->dgrams[dslot].port = pre_bytes;
        peer->dgrams[dslot].length = (uint16_t)to_write;
        peer->dgrams[dslot].rights_count = (uint8_t)fd_count;
        ++peer->dgram_count;
        for (uint32_t i = 0; i < fd_count; ++i) {
            uint16_t rslot = (uint16_t)(
                (peer->rights_head + peer->rights_count) % MICROS_VFS_SOCKET_RIGHTS_MAX
            );
            peer->rights_files[rslot] = frefs[i];
            ++peer->rights_count;
            ++state->open_files[frefs[i] - 1].reference_count;
        }
    }
    if (to_write > 0) {
        ring_push(peer, payload, to_write);
    }
    *sent_out = to_write;
    *wake_ref_out = sock->peer;
    return MICROS_VFS_CORE_OK;
}

/* Resolve DGRAM destination BEFORE claiming client_page so AF_UNIX path lookup works cleanly. */
static enum micros_vfs_core_error resolve_dgram_destination(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *sock,
    const struct micros_vfs_socket_addr_wire *dest_addr,
    const struct micros_vfs_io *io,
    uint16_t *dst_ref_out,
    bool *drop_quietly_out,
    enum micros_vfs_result *res_out
)
{
    bool has_dest = dest_addr != NULL && dest_addr->family != MICROS_VFS_AF_UNSPEC;

    *dst_ref_out = 0;
    *drop_quietly_out = false;
    *res_out = MICROS_VFS_RESULT_OK;
    if (!vfs_sandbox_check_sendto(
            state, process_slot, sock->domain, sock->sock_type,
            has_dest ? dest_addr->family : MICROS_VFS_AF_UNSPEC, io, res_out
        )) {
        return MICROS_VFS_CORE_OK;
    }
    if (sock->domain == MICROS_VFS_AF_UNIX) {
        if (has_dest) {
            if (dest_addr->family != MICROS_VFS_AF_UNIX) {
                *res_out = MICROS_VFS_RESULT_AF_NO_SUPPORT;
                return MICROS_VFS_CORE_OK;
            }
            if (sock->state == MICROS_VFS_SOCK_CONNECTED && sock->peer != 0) {
                *res_out = MICROS_VFS_RESULT_IS_CONN;
                return MICROS_VFS_CORE_OK;
            }
            uint64_t node = 0;
            enum micros_vfs_core_error err = vfs_namespace_lookup_socket_node(
                state, process_slot, dest_addr->path, dest_addr->path_len, io, &node, res_out
            );

            if (err != MICROS_VFS_CORE_OK || *res_out != MICROS_VFS_RESULT_OK) {
                return err;
            }
            if (!vfs_socket_find_unix_bound(state, node, dst_ref_out)) {
                *res_out = MICROS_VFS_RESULT_CONN_REFUSED;
                return MICROS_VFS_CORE_OK;
            }
            if (state->sockets[*dst_ref_out - 1].sock_type != MICROS_VFS_SOCK_DGRAM) {
                *res_out = MICROS_VFS_RESULT_PROTO_TYPE;
                return MICROS_VFS_CORE_OK;
            }
            return MICROS_VFS_CORE_OK;
        }
        if (sock->state != MICROS_VFS_SOCK_CONNECTED
            && sock->state != MICROS_VFS_SOCK_CLOSED_PEER) {
            *res_out = MICROS_VFS_RESULT_DEST_ADDR_REQ;
            return MICROS_VFS_CORE_OK;
        }
        if (sock->peer == 0) {
            *res_out = MICROS_VFS_RESULT_CONN_REFUSED;
            return MICROS_VFS_CORE_OK;
        }
        *dst_ref_out = sock->peer;
        return MICROS_VFS_CORE_OK;
    }

    /* AF_INET UDP */
    uint32_t dst_ip = 0;
    uint16_t dst_port = 0;

    if (has_dest) {
        if (dest_addr->family != MICROS_VFS_AF_INET) {
            *res_out = MICROS_VFS_RESULT_AF_NO_SUPPORT;
            return MICROS_VFS_CORE_OK;
        }
        if (dest_addr->ipv4 != 0 && dest_addr->ipv4 != sock_loopback_nbo()) {
            *res_out = MICROS_VFS_RESULT_NET_UNREACH;
            return MICROS_VFS_CORE_OK;
        }
        if (dest_addr->port == 0) {
            *res_out = MICROS_VFS_RESULT_ADDR_NOT_AVAIL;
            return MICROS_VFS_CORE_OK;
        }
        dst_ip = dest_addr->ipv4 == 0 ? sock_loopback_nbo() : dest_addr->ipv4;
        dst_port = dest_addr->port;
    } else {
        if (sock->state != MICROS_VFS_SOCK_CONNECTED || sock->peer_port == 0) {
            *res_out = MICROS_VFS_RESULT_DEST_ADDR_REQ;
            return MICROS_VFS_CORE_OK;
        }
        dst_ip = sock->peer_ipv4;
        dst_port = sock->peer_port;
    }
    if (sock->local_port == 0) {
        uint16_t port = 0;

        if (!alloc_ephemeral_udp_port(state, &port)) {
            *res_out = MICROS_VFS_RESULT_ADDR_IN_USE;
            return MICROS_VFS_CORE_OK;
        }
        sock->local_ipv4 = sock_loopback_nbo();
        sock->local_port = port;
        if (sock->state == MICROS_VFS_SOCK_UNBOUND) {
            sock->state = MICROS_VFS_SOCK_BOUND;
        }
    }
    if (!find_inet_dgram_target(state, dst_ip, dst_port, dst_ref_out)) {
        if (!has_dest) {
            *res_out = MICROS_VFS_RESULT_CONN_REFUSED;
            return MICROS_VFS_CORE_OK;
        }
        *drop_quietly_out = true;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error deliver_dgram_payload(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_socket *sock,
    uint16_t dst_ref,
    const uint8_t *payload,
    uint32_t payload_len,
    const int32_t *send_fds,
    uint32_t fd_count,
    enum micros_vfs_result *res_out,
    uint32_t *sent_out,
    uint16_t *wake_ref_out
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    struct micros_vfs_socket *dst = &state->sockets[dst_ref - 1];
    uint16_t frefs[MICROS_VFS_SOCKET_SCM_RIGHTS_MAX] = {0};

    *res_out = MICROS_VFS_RESULT_OK;
    *sent_out = 0;
    *wake_ref_out = 0;
    if (dst->shut_rd) {
        *res_out = MICROS_VFS_RESULT_CONN_REFUSED;
        return MICROS_VFS_CORE_OK;
    }
    for (uint32_t i = 0; i < fd_count; ++i) {
        int32_t fd = send_fds[i];

        if (fd < 0 || fd >= MICROS_VFS_DESCRIPTOR_CAPACITY || proc->descriptors[fd] == 0) {
            *res_out = MICROS_VFS_RESULT_DESCRIPTOR;
            return MICROS_VFS_CORE_OK;
        }
        uint16_t fref = proc->descriptors[fd];

        if (state->open_files[fref - 1].reference_count == UINT32_MAX) {
            *res_out = MICROS_VFS_RESULT_OPEN_FILE_LIMIT;
            return MICROS_VFS_CORE_OK;
        }
        if (rights_would_cycle(state, dst_ref, fref)) {
            *res_out = MICROS_VFS_RESULT_LOOP;
            return MICROS_VFS_CORE_OK;
        }
        frefs[i] = fref;
    }
    if (dst->dgram_count >= MICROS_VFS_SOCKET_DGRAM_MAX
        || (uint32_t)dst->rx_count + payload_len > MICROS_VFS_SOCKET_BUF_SIZE
        || (uint32_t)dst->rights_count + fd_count > MICROS_VFS_SOCKET_RIGHTS_MAX) {
        *res_out = MICROS_VFS_RESULT_AGAIN;
        return MICROS_VFS_CORE_OK;
    }
    if (dst->domain == MICROS_VFS_AF_INET && dst->state == MICROS_VFS_SOCK_CONNECTED
        && dst->peer_port != 0) {
        uint32_t src_ip = sock->local_ipv4 == 0 ? sock_loopback_nbo() : sock->local_ipv4;

        if (dst->peer_port != sock->local_port || dst->peer_ipv4 != src_ip) {
            *sent_out = payload_len;
            return MICROS_VFS_CORE_OK;
        }
    }
    uint16_t dslot = (uint16_t)(
        (dst->dgram_head + dst->dgram_count) % MICROS_VFS_SOCKET_DGRAM_MAX
    );
    struct micros_vfs_socket_dgram *dg = &dst->dgrams[dslot];

    vfs_zero_bytes(dg, sizeof(*dg));
    dg->length = (uint16_t)payload_len;
    dg->rights_count = (uint8_t)fd_count;
    dg->family = sock->domain;
    if (sock->domain == MICROS_VFS_AF_INET) {
        dg->ipv4 = sock->local_ipv4 == 0 ? sock_loopback_nbo() : sock->local_ipv4;
        dg->port = sock->local_port;
    } else {
        dg->path_len = sock->local_path_len;
        vfs_copy_bytes(dg->path, sock->local_path, sock->local_path_len);
    }
    ++dst->dgram_count;
    if (payload_len > 0) {
        ring_push(dst, payload, payload_len);
    }
    for (uint32_t i = 0; i < fd_count; ++i) {
        uint16_t rslot = (uint16_t)(
            (dst->rights_head + dst->rights_count) % MICROS_VFS_SOCKET_RIGHTS_MAX
        );
        dst->rights_files[rslot] = frefs[i];
        ++dst->rights_count;
        ++state->open_files[frefs[i] - 1].reference_count;
    }
    *sent_out = payload_len;
    *wake_ref_out = dst_ref;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error plan_recv_now(
    const struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_socket *sock,
    uint32_t max_payload,
    uint32_t msg_flags,
    uint8_t max_fds,
    bool nonblock,
    struct micros_vfs_socket_wire *wire_out,
    uint8_t *payload_out,
    enum micros_vfs_result *res_out,
    bool *would_block,
    struct socket_recv_plan *plan
)
{
    bool peek = (msg_flags & MICROS_VFS_MSG_PEEK) != 0;
    enum micros_vfs_socket_state eff_state = (enum micros_vfs_socket_state)sock->state;

    *res_out = MICROS_VFS_RESULT_OK;
    *would_block = false;
    vfs_zero_bytes(plan, sizeof(*plan));
    plan->is_stream = sock->sock_type == MICROS_VFS_SOCK_STREAM;
    plan->peek = peek;
    plan->cloexec = (msg_flags & MICROS_VFS_MSG_CMSG_CLOEXEC) != 0;
    plan->clofork = (msg_flags & MICROS_VFS_MSG_CMSG_CLOFORK) != 0;
    if (wire_out != NULL) {
        vfs_zero_bytes(wire_out, sizeof(*wire_out));
    }
    if (eff_state == MICROS_VFS_SOCK_CONNECTING) {
        plan->transition_connecting = true;
        eff_state = sock->peer != 0 ? MICROS_VFS_SOCK_CONNECTED : MICROS_VFS_SOCK_CLOSED_PEER;
    }
    if (plan->is_stream) {
        if (eff_state != MICROS_VFS_SOCK_CONNECTED && eff_state != MICROS_VFS_SOCK_CLOSED_PEER) {
            *res_out = MICROS_VFS_RESULT_NOT_CONN;
            return MICROS_VFS_CORE_OK;
        }
        if (wire_out != NULL) {
            vfs_socket_fill_addr_wire(sock, true, &wire_out->addr);
        }
        if (sock->rx_count == 0 && sock->dgram_count == 0) {
            if (sock->peer_reset) {
                if (plan->transition_connecting) {
                    sock->state = eff_state;
                }
                if (!peek) {
                    sock->peer_reset = 0;
                }
                *res_out = MICROS_VFS_RESULT_CONN_RESET;
                return MICROS_VFS_CORE_OK;
            }
            if (sock->peer_shut_wr || sock->shut_rd || eff_state == MICROS_VFS_SOCK_CLOSED_PEER) {
                return MICROS_VFS_CORE_OK;
            }
            if (nonblock) {
                *res_out = MICROS_VFS_RESULT_AGAIN;
            } else {
                *would_block = true;
            }
            return MICROS_VFS_CORE_OK;
        }
        uint32_t to_read = sock->rx_count < max_payload ? sock->rx_count : max_payload;
        bool deliver_rights = false;
        uint8_t rights_n = 0;

        if (sock->dgram_count > 0) {
            const struct micros_vfs_socket_dgram *head = &sock->dgrams[sock->dgram_head];

            if (head->port > 0) {
                if (to_read > head->port) {
                    to_read = head->port;
                }
            } else {
                if (head->length > 0 && to_read > head->length) {
                    to_read = head->length;
                }
                if (!peek) {
                    deliver_rights = true;
                    rights_n = head->rights_count;
                }
            }
        }
        if (to_read > 0) {
            ring_peek(sock, payload_out, to_read);
        }
        if (!peek) {
            plan->drop_bytes = to_read;
            if (sock->dgram_count > 0) {
                const struct micros_vfs_socket_dgram *head = &sock->dgrams[sock->dgram_head];

                if (head->port > 0) {
                    plan->dec_head_port = (uint16_t)to_read;
                } else if (deliver_rights) {
                    plan->pop_dgram = true;
                    plan->leftover_to_next = head->length > to_read
                        ? (uint16_t)(head->length - to_read) : 0U;
                    plan_rights_delivery(state, process_slot, rights_n, max_fds, wire_out, plan);
                }
            }
            plan->wake_peer = sock->peer;
            plan->wake_poll = true;
        }
        if (wire_out != NULL) {
            wire_out->data_len = to_read;
        }
        plan->ret_len = to_read;
        plan->copy_len = to_read;
        return MICROS_VFS_CORE_OK;
    }

    /* SOCK_DGRAM receive */
    if (sock->dgram_count == 0) {
        if (sock->shut_rd) {
            return MICROS_VFS_CORE_OK;
        }
        if (nonblock) {
            *res_out = MICROS_VFS_RESULT_AGAIN;
        } else {
            *would_block = true;
        }
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_socket_dgram dg;
    uint32_t to_copy;
    bool truncated;

    vfs_copy_bytes(&dg, &sock->dgrams[sock->dgram_head], sizeof(dg));
    to_copy = dg.length < max_payload ? dg.length : max_payload;
    truncated = dg.length > max_payload;

    if (wire_out != NULL) {
        wire_out->addr.family = dg.family;
        if (dg.family == MICROS_VFS_AF_INET) {
            wire_out->addr.ipv4 = dg.ipv4;
            wire_out->addr.port = dg.port;
        } else if (dg.family == MICROS_VFS_AF_UNIX && dg.path_len > 0) {
            wire_out->addr.path_len = dg.path_len;
            vfs_copy_bytes(wire_out->addr.path, dg.path, dg.path_len);
        }
        if (truncated) {
            wire_out->flags |= MICROS_VFS_MSG_TRUNC;
        }
        wire_out->data_len = (msg_flags & MICROS_VFS_MSG_TRUNC) != 0 ? dg.length : to_copy;
    }
    if (to_copy > 0) {
        ring_peek(sock, payload_out, to_copy);
    }
    if (!peek) {
        plan->drop_bytes = dg.length;
        plan->pop_dgram = true;
        if (dg.rights_count > 0) {
            plan_rights_delivery(state, process_slot, dg.rights_count, max_fds, wire_out, plan);
        }
        plan->wake_poll = true;
    }
    plan->copy_len = to_copy;
    plan->ret_len = (msg_flags & MICROS_VFS_MSG_TRUNC) != 0 ? dg.length : to_copy;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_socket_handle_send(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint32_t msg_flags = request->argument;

    if ((msg_flags & ~MICROS_VFS_MSG_SEND_MASK) != 0
        || request->grant == 0 || request->grant == MICROS_GRANT_NONE
        || request->count < MICROS_VFS_SOCKET_WIRE_HEADER_SIZE
        || request->count > MICROS_VFS_TRANSFER_MAX) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL || state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    /* Copy only the fixed 192-byte header first so stack stays small and client_page stays free. */
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_client_result cr;

    vfs_zero_bytes(&wire, sizeof(wire));
    cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset,
        (uint8_t *)&wire, sizeof(wire)
    );

    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    uint32_t avail_payload = request->count - MICROS_VFS_SOCKET_WIRE_HEADER_SIZE;

    if (wire.data_len > avail_payload || wire.fd_count > MICROS_VFS_SOCKET_SCM_RIGHTS_MAX
        || wire.addr.path_len >= MICROS_VFS_SOCKET_UNIX_PATH_MAX) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    uint16_t sock_ref = open_file->socket;
    struct micros_vfs_socket *sock = &state->sockets[sock_ref - 1];
    bool nonblock = (open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0
        || (msg_flags & MICROS_VFS_MSG_DONTWAIT) != 0;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    uint32_t sent = 0;
    bool would_block = false;
    uint16_t wake_ref = 0;
    enum micros_vfs_core_error err = MICROS_VFS_CORE_OK;

    if (sock->sock_type == MICROS_VFS_SOCK_DGRAM) {
        uint16_t dst_ref = 0;
        bool drop_quietly = false;

        if (sock->shut_wr) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BROKEN_PIPE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (wire.fd_count > 0 && sock->domain != MICROS_VFS_AF_UNIX) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (wire.data_len > MICROS_VFS_SOCKET_BUF_SIZE) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MSG_SIZE, action);
            return MICROS_VFS_CORE_OK;
        }
        err = resolve_dgram_destination(
            state, process_slot, sock, &wire.addr, io, &dst_ref, &drop_quietly, &res
        );
        if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
            if (err == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, res, action);
            }
            return err;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        if (wire.data_len > 0) {
            cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
                request->source, request->grant,
                request->grant_offset + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE,
                state->client_page, wire.data_len
            );
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            if (cr != MICROS_VFS_CLIENT_OK) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (drop_quietly) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = wire.data_len;
            return MICROS_VFS_CORE_OK;
        }
        err = deliver_dgram_payload(
            state, process_slot, sock, dst_ref, state->client_page, wire.data_len,
            wire.fds, wire.fd_count, &res, &sent, &wake_ref
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
    } else {
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        if (wire.data_len > 0) {
            cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
                request->source, request->grant,
                request->grant_offset + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE,
                state->client_page, wire.data_len
            );
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            if (cr != MICROS_VFS_CLIENT_OK) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        err = perform_stream_send(
            state, process_slot, sock, state->client_page, wire.data_len,
            wire.fds, wire.fd_count, nonblock, &res, &sent, &would_block, &wake_ref
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
    }
    if (err != MICROS_VFS_CORE_OK) {
        return err;
    }
    if (would_block) {
        if (state->pending.endpoint == request->source) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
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
    if (wake_ref != 0) {
        if (vfs_socket_wake(state, wake_ref, io) != MICROS_VFS_CORE_OK
            || vfs_poll_wake(state, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    vfs_prepare_result(request, res, action);
    if (res == MICROS_VFS_RESULT_OK) {
        action->transferred_count = sent;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_socket_handle_recv(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint32_t msg_flags = request->argument & UINT32_C(0xffff);
    uint32_t max_fds = (request->argument >> 16) & UINT32_C(0xff);
    enum micros_vfs_result val_res = MICROS_VFS_RESULT_OK;

    if ((msg_flags & ~MICROS_VFS_MSG_RECV_MASK) != 0
        || (request->argument >> 24) != 0
        || max_fds > MICROS_VFS_SOCKET_SCM_RIGHTS_MAX
        || request->grant == 0 || request->grant == MICROS_GRANT_NONE
        || request->count < MICROS_VFS_SOCKET_WIRE_HEADER_SIZE
        || request->count > MICROS_VFS_TRANSFER_MAX) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL || state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_WRITE, &val_res)
        != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (val_res != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, val_res, action);
        return MICROS_VFS_CORE_OK;
    }
    uint16_t sock_ref = open_file->socket;
    struct micros_vfs_socket *sock = &state->sockets[sock_ref - 1];
    uint32_t max_payload = request->count - MICROS_VFS_SOCKET_WIRE_HEADER_SIZE;
    bool nonblock = (open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0
        || (msg_flags & MICROS_VFS_MSG_DONTWAIT) != 0;
    struct micros_vfs_socket_wire wire;
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    bool would_block = false;
    struct socket_recv_plan plan;

    vfs_zero_bytes(&wire, sizeof(wire));
    vfs_zero_bytes(&plan, sizeof(plan));

    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    enum micros_vfs_core_error err = plan_recv_now(
        state, process_slot, sock, max_payload, msg_flags, (uint8_t)max_fds, nonblock,
        &wire, state->client_page + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE,
        &res, &would_block, &plan
    );

    if (err != MICROS_VFS_CORE_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return err;
    }
    if (would_block) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (state->pending.endpoint == request->source) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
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
            .max_fds = (uint8_t)max_fds,
        };

        vfs_socket_enqueue_waiter(state, process_slot, sock_ref, false, &waiter);
        vfs_zero_bytes(action, sizeof(*action));
        return MICROS_VFS_CORE_OK;
    }
    if (res != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_copy_bytes(state->client_page, &wire, sizeof(wire));
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source, request->grant, request->grant_offset,
        state->client_page, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + plan.copy_len
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (cr != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (commit_recv_plan(state, process_slot, sock, &plan, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (plan.wake_peer != 0 && vfs_socket_wake(state, plan.wake_peer, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (plan.wake_poll && vfs_poll_wake(state, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = plan.ret_len;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_socket_handle_rw(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint16_t sock_ref = open_file->socket;
    struct micros_vfs_socket *sock = &state->sockets[sock_ref - 1];
    bool is_read = request->type == MICROS_VFS_MESSAGE_READ;
    bool nonblock = (open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0
        || (is_read && (request->flags & MICROS_VFS_READ_FLAG_NONBLOCK) != 0);

    if (sock->net_handle != 0U || sock->net_reset != 0U) {
        return vfs_net_handle_rw(state, process_slot, open_file, sock, sock_ref, request, io, action);
    }

    if (io == NULL || io->client_copy == NULL || state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (is_read) {
        enum micros_vfs_result val_res = MICROS_VFS_RESULT_OK;
        enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
        bool would_block = false;
        struct socket_recv_plan plan;

        vfs_zero_bytes(&plan, sizeof(plan));

        if (vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_WRITE, &val_res)
            != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (val_res != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, val_res, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_core_error err = plan_recv_now(
            state, process_slot, sock, request->count, 0U, 0U, nonblock,
            NULL, state->client_page, &res, &would_block, &plan
        );

        if (err != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return err;
        }
        if (would_block) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (state->pending.endpoint == request->source) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                return MICROS_VFS_CORE_OK;
            }
            if (io->reply_application == NULL) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            struct micros_vfs_socket_waiter waiter = {
                .reply_token = request->reply_token,
                .grant_offset = request->grant_offset,
                .endpoint = request->source,
                .grant = request->grant,
                .count = request->count,
                .req_type = MICROS_VFS_MESSAGE_READ,
                .socket = sock_ref,
                .descriptor = (uint16_t)request->descriptor,
                .op = MICROS_VFS_SOCK_WAIT_RECV,
            };

            vfs_socket_enqueue_waiter(state, process_slot, sock_ref, false, &waiter);
            vfs_zero_bytes(action, sizeof(*action));
            return MICROS_VFS_CORE_OK;
        }
        if (res != MICROS_VFS_RESULT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, res, action);
            return MICROS_VFS_CORE_OK;
        }
        if (plan.copy_len > 0) {
            enum micros_vfs_client_result cr = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                request->source, request->grant, request->grant_offset,
                state->client_page, plan.copy_len
            );
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (cr == MICROS_VFS_CLIENT_REJECTED) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
                return MICROS_VFS_CORE_OK;
            }
            if (cr != MICROS_VFS_CLIENT_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
        }
        if (commit_recv_plan(state, process_slot, sock, &plan, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (plan.wake_peer != 0
            && vfs_socket_wake(state, plan.wake_peer, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (plan.wake_poll && vfs_poll_wake(state, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->transferred_count = plan.ret_len;
        return MICROS_VFS_CORE_OK;
    }

    /* MICROS_VFS_MESSAGE_WRITE on socket */
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    uint32_t sent = 0;
    bool would_block = false;
    uint16_t wake_ref = 0;
    enum micros_vfs_core_error err = MICROS_VFS_CORE_OK;

    if (sock->sock_type == MICROS_VFS_SOCK_DGRAM) {
        uint16_t dst_ref = 0;
        bool drop_quietly = false;

        if (sock->shut_wr) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BROKEN_PIPE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (request->count > MICROS_VFS_SOCKET_BUF_SIZE) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MSG_SIZE, action);
            return MICROS_VFS_CORE_OK;
        }
        err = resolve_dgram_destination(
            state, process_slot, sock, NULL, io, &dst_ref, &drop_quietly, &res
        );
        if (err != MICROS_VFS_CORE_OK || res != MICROS_VFS_RESULT_OK) {
            if (err == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, res, action);
            }
            return err;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->client_page, request->count
        );

        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (drop_quietly) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->transferred_count = request->count;
            return MICROS_VFS_CORE_OK;
        }
        err = deliver_dgram_payload(
            state, process_slot, sock, dst_ref, state->client_page, request->count,
            NULL, 0U, &res, &sent, &wake_ref
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
    } else {
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->client_page, request->count
        );

        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        if (cr != MICROS_VFS_CLIENT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        err = perform_stream_send(
            state, process_slot, sock, state->client_page, request->count,
            NULL, 0U, nonblock, &res, &sent, &would_block, &wake_ref
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
    }
    if (err != MICROS_VFS_CORE_OK) {
        return err;
    }
    if (would_block) {
        if (state->pending.endpoint == request->source) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        struct micros_vfs_socket_waiter waiter = {
            .reply_token = request->reply_token,
            .grant_offset = request->grant_offset,
            .endpoint = request->source,
            .grant = request->grant,
            .count = request->count,
            .req_type = MICROS_VFS_MESSAGE_WRITE,
            .socket = sock_ref,
            .descriptor = (uint16_t)request->descriptor,
            .op = MICROS_VFS_SOCK_WAIT_SEND,
        };

        vfs_socket_enqueue_waiter(state, process_slot, sock_ref, true, &waiter);
        vfs_zero_bytes(action, sizeof(*action));
        return MICROS_VFS_CORE_OK;
    }
    if (wake_ref != 0) {
        if (vfs_socket_wake(state, wake_ref, io) != MICROS_VFS_CORE_OK
            || vfs_poll_wake(state, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    vfs_prepare_result(request, res, action);
    if (res == MICROS_VFS_RESULT_OK) {
        action->transferred_count = sent;
    }
    return MICROS_VFS_CORE_OK;
}

static bool socket_rx_waiter_ready(const struct micros_vfs_socket *sock, uint8_t op)
{
    if (op == MICROS_VFS_SOCK_WAIT_ACCEPT) {
        return sock->accept_count > 0 || sock->state != MICROS_VFS_SOCK_LISTENING;
    }
    if (sock->sock_type == MICROS_VFS_SOCK_DGRAM) {
        return sock->dgram_count > 0 || sock->shut_rd;
    }
    return sock->rx_count > 0 || sock->dgram_count > 0
        || sock->peer_shut_wr || sock->shut_rd || sock->peer_reset
        || sock->state == MICROS_VFS_SOCK_CLOSED_PEER;
}

static bool socket_tx_waiter_ready(
    const struct micros_vfs_state *state,
    const struct micros_vfs_socket *sock
)
{
    if (sock->shut_wr || sock->peer == 0 || sock->state == MICROS_VFS_SOCK_CLOSED_PEER) {
        return true;
    }
    const struct micros_vfs_socket *peer = &state->sockets[sock->peer - 1];

    return peer->shut_rd || peer->rx_count < MICROS_VFS_SOCKET_BUF_SIZE;
}

enum micros_vfs_core_error vfs_socket_wake(
    struct micros_vfs_state *state,
    uint16_t socket_ref,
    const struct micros_vfs_io *io
)
{
    if (!vfs_reference_is_valid(socket_ref, MICROS_VFS_SOCKET_CAPACITY)) {
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_socket *sock = &state->sockets[socket_ref - 1];

    if (sock->state == MICROS_VFS_SOCK_FREE || sock->net_handle != 0U || sock->net_reset != 0U) {
        return MICROS_VFS_CORE_OK;
    }
    if (sock->rx_waiter_first == 0 && sock->tx_waiter_first == 0) {
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->reply_application == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    size_t rx_budget = MICROS_VFS_PROCESS_CAPACITY;

    while (sock->rx_waiter_first != 0 && rx_budget-- > 0) {
        size_t pslot = (size_t)(sock->rx_waiter_first - 1U);
        struct micros_vfs_socket_waiter w = state->waiters[pslot].socket;

        if (!socket_rx_waiter_ready(sock, w.op)) {
            break;
        }
        vfs_socket_unlink_waiter(state, pslot);
        struct micros_vfs_request req = {
            .type = w.req_type,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = w.endpoint,
            .reply_token = w.reply_token,
            .descriptor = w.descriptor,
            .command = w.op == MICROS_VFS_SOCK_WAIT_ACCEPT
                ? MICROS_VFS_SOCKET_ACCEPT : MICROS_VFS_SOCKET_RECV,
            .argument = w.op == MICROS_VFS_SOCK_WAIT_ACCEPT
                ? w.msg_flags : (w.msg_flags | ((uint32_t)w.max_fds << 16)),
            .grant = w.grant,
            .grant_offset = w.grant_offset,
            .count = w.count,
        };
        struct micros_vfs_result_action reply;
        enum micros_vfs_core_error err;

        vfs_zero_bytes(&reply, sizeof(reply));

        if (w.req_type == MICROS_VFS_MESSAGE_READ) {
            struct micros_vfs_open_file *of = NULL;
            size_t oslot = 0;

            if (vfs_resolve_descriptor(state, pslot, w.descriptor, &oslot, &of)
                != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(&req, MICROS_VFS_RESULT_DESCRIPTOR, &reply);
                err = MICROS_VFS_CORE_OK;
            } else {
                err = vfs_socket_handle_rw(state, pslot, of, &req, io, &reply);
            }
        } else {
            err = vfs_socket_handle(state, pslot, &req, io, &reply);
        }
        if (err != MICROS_VFS_CORE_OK) {
            return err;
        }
        if (reply.active && io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (state->processes[pslot].waiter_kind == MICROS_VFS_WAITER_SOCKET) {
            break;
        }
    }
    size_t tx_budget = MICROS_VFS_PROCESS_CAPACITY;

    while (sock->tx_waiter_first != 0 && tx_budget-- > 0) {
        size_t pslot = (size_t)(sock->tx_waiter_first - 1U);
        struct micros_vfs_socket_waiter w = state->waiters[pslot].socket;

        if (!socket_tx_waiter_ready(state, sock)) {
            break;
        }
        vfs_socket_unlink_waiter(state, pslot);
        struct micros_vfs_request req = {
            .type = w.req_type,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = w.endpoint,
            .reply_token = w.reply_token,
            .descriptor = w.descriptor,
            .command = MICROS_VFS_SOCKET_SEND,
            .argument = w.msg_flags,
            .grant = w.grant,
            .grant_offset = w.grant_offset,
            .count = w.count,
        };
        struct micros_vfs_result_action reply;
        enum micros_vfs_core_error err;

        vfs_zero_bytes(&reply, sizeof(reply));

        if (w.req_type == MICROS_VFS_MESSAGE_WRITE) {
            struct micros_vfs_open_file *of = NULL;
            size_t oslot = 0;

            if (vfs_resolve_descriptor(state, pslot, w.descriptor, &oslot, &of)
                != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(&req, MICROS_VFS_RESULT_DESCRIPTOR, &reply);
                err = MICROS_VFS_CORE_OK;
            } else {
                err = vfs_socket_handle_rw(state, pslot, of, &req, io, &reply);
            }
        } else {
            err = vfs_socket_handle(state, pslot, &req, io, &reply);
        }
        if (err != MICROS_VFS_CORE_OK) {
            return err;
        }
        if (reply.active && io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (state->processes[pslot].waiter_kind == MICROS_VFS_WAITER_SOCKET) {
            break;
        }
    }
    return MICROS_VFS_CORE_OK;
}
