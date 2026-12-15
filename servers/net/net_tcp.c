#include "servers/net/net_internal.h"

static uint64_t tcp_now(const struct micros_net_io *io)
{
    return (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
}

static uint32_t tcp_next_isn(struct micros_net_state *state, uint64_t now_ms)
{
    state->tcp_isn_seq += UINT32_C(64000) + (uint32_t)(now_ms * 250U);
    return state->tcp_isn_seq;
}

static bool tcp_is_v6_wire(const struct micros_net_socket *s)
{
    if (s->domain == MICROS_VFS_AF_INET) {
        return false;
    }
    if (s->domain == MICROS_VFS_AF_INET6 && net_ipv6_is_v4mapped(s->peer.ip)) {
        return false;
    }
    return true;
}

static size_t tcp_mss_for(
    const struct micros_net_state *state,
    const struct micros_net_socket *s
)
{
    uint32_t mtu = MICROS_NET_MTU_DEFAULT;

    if (state != NULL && s != NULL) {
        if (tcp_is_v6_wire(s)) {
            uint8_t vslot = 0U;

            if (net_veth_find_v6_egress(state, s->net_ns, s->peer.ip, &vslot)) {
                if (state->veth[vslot].mtu != 0U) {
                    mtu = state->veth[vslot].mtu;
                }
            } else if (s->net_ns == 0U && state->wg.link_up && net_wg_is_v6_routed(state, s->peer.ip)) {
                mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
            } else if (s->net_ns == 0U && !net_ipv6_is_local(state, 0U, s->peer.ip) && state->cfg.mtu != 0U) {
                mtu = state->cfg.mtu;
            }
        } else {
            uint32_t peer_v4 = (s->domain == MICROS_VFS_AF_INET6 && net_ipv6_is_v4mapped(s->peer.ip))
                ? net_extract_v4mapped(s->peer.ip)
                : net_ipv4_from_bytes(s->peer.ip);

            if (peer_v4 != 0U && !net_ipv4_is_local(state, s->net_ns, peer_v4)) {
                uint8_t pif = net_route_peek_iface_v4(state, s->net_ns, peer_v4);

                if (MICROS_NET_IFACE_IS_VETH(pif)) {
                    uint8_t vslot = MICROS_NET_IFACE_VETH_SLOT(pif);

                    if (state->veth[vslot].mtu != 0U) {
                        mtu = state->veth[vslot].mtu;
                    }
                } else if (s->net_ns == 0U && pif == MICROS_NET_IFACE_WG0 && state->wg.link_up) {
                    mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
                } else if (s->net_ns == 0U && state->cfg.mtu != 0U) {
                    mtu = state->cfg.mtu;
                }
            }
        }
    }
    size_t hdr = tcp_is_v6_wire(s) ? 60U : 40U;
    size_t max_mss = tcp_is_v6_wire(s) ? MICROS_NET_TCP_MSS_V6 : MICROS_NET_TCP_MSS_V4;
    size_t mss = mtu > hdr ? (size_t)(mtu - hdr) : 536U;

    if (mss > max_mss) {
        mss = max_mss;
    }
    if (mss < 516U) {
        mss = 516U;
    }
    return mss;
}

static uint16_t tcp_rcv_wnd(const struct micros_net_socket *s)
{
    return (uint16_t)(MICROS_NET_TCP_BUF_SIZE - s->rx_len);
}

static void tcp_send_raw_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint16_t src_port,
    uint32_t dst_be,
    uint16_t dst_port,
    uint32_t seq,
    uint32_t ack,
    uint8_t flags,
    uint16_t wnd,
    uint16_t mss_opt,
    uint8_t ttl,
    const uint8_t *payload,
    size_t payload_len
)
{
    size_t hdr_len = mss_opt != 0U ? 24U : 20U;
    size_t seg_len = hdr_len + payload_len;
    uint8_t *tcp = state->l4_tx_buf;

    if (seg_len > MICROS_NET_MTU_DEFAULT - 20U) {
        return;
    }
    net_wr16(&tcp[0], src_port);
    net_wr16(&tcp[2], dst_port);
    net_wr32(&tcp[4], seq);
    net_wr32(&tcp[8], ack);
    tcp[12] = (uint8_t)((hdr_len / 4U) << 4);
    tcp[13] = flags;
    net_wr16(&tcp[14], wnd);
    net_wr16(&tcp[16], 0U);
    net_wr16(&tcp[18], 0U);
    if (mss_opt != 0U) {
        tcp[20] = 2U; /* MSS option */
        tcp[21] = 4U;
        net_wr16(&tcp[22], mss_opt);
    }
    if (payload_len > 0U) {
        net_copy(&tcp[hdr_len], payload, payload_len);
    }
    uint16_t ck = net_ipv4_l4_checksum(src_be, dst_be, MICROS_VFS_IPPROTO_TCP, tcp, seg_len);
    net_wr16(&tcp[16], ck);
    (void)net_ipv4_tx(state, io, ns, src_be, dst_be, MICROS_VFS_IPPROTO_TCP, ttl, tcp, seg_len);
}

static void tcp_send_raw_v6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t src[16],
    uint16_t src_port,
    const uint8_t dst[16],
    uint16_t dst_port,
    uint32_t seq,
    uint32_t ack,
    uint8_t flags,
    uint16_t wnd,
    uint16_t mss_opt,
    uint8_t ttl,
    const uint8_t *payload,
    size_t payload_len
)
{
    size_t hdr_len = mss_opt != 0U ? 24U : 20U;
    size_t seg_len = hdr_len + payload_len;
    uint8_t *tcp = state->l4_tx_buf;

    if (seg_len > MICROS_NET_MTU_DEFAULT - 40U) {
        return;
    }
    net_wr16(&tcp[0], src_port);
    net_wr16(&tcp[2], dst_port);
    net_wr32(&tcp[4], seq);
    net_wr32(&tcp[8], ack);
    tcp[12] = (uint8_t)((hdr_len / 4U) << 4);
    tcp[13] = flags;
    net_wr16(&tcp[14], wnd);
    net_wr16(&tcp[16], 0U);
    net_wr16(&tcp[18], 0U);
    if (mss_opt != 0U) {
        tcp[20] = 2U;
        tcp[21] = 4U;
        net_wr16(&tcp[22], mss_opt);
    }
    if (payload_len > 0U) {
        net_copy(&tcp[hdr_len], payload, payload_len);
    }
    uint16_t ck = net_ipv6_l4_checksum(src, dst, MICROS_VFS_IPPROTO_TCP, tcp, seg_len);
    net_wr16(&tcp[16], ck);
    (void)net_ipv6_tx(state, io, ns, src, dst, MICROS_VFS_IPPROTO_TCP, ttl, tcp, seg_len);
}

static void tcp_send_segment(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_socket *s,
    uint32_t seq,
    uint32_t ack,
    uint8_t flags,
    uint16_t mss_opt,
    const uint8_t *payload,
    size_t payload_len
)
{
    if (tcp_is_v6_wire(s)) {
        tcp_send_raw_v6(
            state,
            io,
            s->net_ns,
            s->local.ip,
            s->local.port,
            s->peer.ip,
            s->peer.port,
            seq,
            ack,
            flags,
            tcp_rcv_wnd(s),
            mss_opt,
            s->ttl,
            payload,
            payload_len
        );
    } else {
        uint32_t src_be = s->domain == MICROS_VFS_AF_INET6
            ? net_extract_v4mapped(s->local.ip)
            : net_ipv4_from_bytes(s->local.ip);
        uint32_t dst_be = s->domain == MICROS_VFS_AF_INET6
            ? net_extract_v4mapped(s->peer.ip)
            : net_ipv4_from_bytes(s->peer.ip);

        tcp_send_raw_v4(
            state,
            io,
            s->net_ns,
            src_be,
            s->local.port,
            dst_be,
            s->peer.port,
            seq,
            ack,
            flags,
            tcp_rcv_wnd(s),
            mss_opt,
            s->ttl,
            payload,
            payload_len
        );
    }
}

static void tcp_arm_retrans(struct micros_net_socket *s, uint64_t now_ms)
{
    if (s->rto_ms == 0U) {
        s->rto_ms = MICROS_NET_TCP_RTO_INITIAL_MS;
    }
    if (s->retrans_deadline_ms == 0U) {
        s->retrans_deadline_ms = now_ms + s->rto_ms;
    }
}

static void tcp_enter_time_wait(
    struct micros_net_state *state,
    struct micros_net_socket *s,
    uint64_t now_ms
)
{
    s->tcp_state = MICROS_TCP_TIME_WAIT;
    s->retrans_deadline_ms = 0U;
    s->timewait_deadline_ms = now_ms + MICROS_NET_TCP_TIMEWAIT_MS;
    state->readiness_dirty = true;
}

static void tcp_flush_tx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s
)
{
    uint64_t now_ms = tcp_now(io);
    size_t mss = tcp_mss_for(state, s);

    if (
        s->tcp_state != MICROS_TCP_ESTABLISHED
        && s->tcp_state != MICROS_TCP_CLOSE_WAIT
        && s->tcp_state != MICROS_TCP_FIN_WAIT_1
        && s->tcp_state != MICROS_TCP_LAST_ACK
    ) {
        return;
    }
    for (;;) {
        uint32_t in_flight = s->snd_nxt - s->snd_una;

        if (in_flight >= s->tx_len) {
            break;
        }
        if (s->snd_wnd == 0U) {
            /* Zero window: defer emission until window update or persist probe. */
            tcp_arm_retrans(s, now_ms);
            break;
        }
        if (in_flight >= s->snd_wnd) {
            break;
        }
        size_t avail = (size_t)s->tx_len - (size_t)in_flight;
        size_t allowed = (size_t)(s->snd_wnd - in_flight);
        size_t take = avail < allowed ? avail : allowed;

        if (take > mss) {
            take = mss;
        }
        net_ring_peek_at(
            s->tx_buf, s->tx_head, MICROS_NET_TCP_BUF_SIZE, in_flight, state->tcp_chunk_buf, take
        );
        uint32_t seg_seq = s->snd_nxt;
        uint8_t flags = NET_TCP_ACK | NET_TCP_PSH;

        s->snd_nxt += (uint32_t)take;
        if (s->fin_queued && s->snd_nxt == s->fin_seq) {
            flags |= NET_TCP_FIN;
            ++s->snd_nxt;
        }
        tcp_send_segment(state, io, s, seg_seq, s->rcv_nxt, flags, 0U, state->tcp_chunk_buf, take);
        tcp_arm_retrans(s, now_ms);
    }
    /* Send standalone FIN once all queued data bytes are emitted. */
    if (s->fin_queued && s->snd_nxt == s->fin_seq) {
        uint32_t seg_seq = s->snd_nxt;

        ++s->snd_nxt;
        tcp_send_segment(state, io, s, seg_seq, s->rcv_nxt, NET_TCP_FIN | NET_TCP_ACK, 0U, NULL, 0U);
        tcp_arm_retrans(s, now_ms);
    }
}

static bool tcp_addr_matches_v4(
    const struct micros_net_socket *s,
    uint32_t src_be,
    uint16_t src_port,
    uint32_t dst_be,
    uint16_t dst_port,
    bool listener
)
{
    if (!s->in_use || s->sock_type != MICROS_VFS_SOCK_STREAM || !s->bound) {
        return false;
    }
    if (s->local.port != dst_port) {
        return false;
    }
    if (listener) {
        if (s->tcp_state != MICROS_TCP_LISTEN) {
            return false;
        }
        if (s->domain == MICROS_VFS_AF_INET) {
            uint32_t lip = net_ipv4_from_bytes(s->local.ip);

            return lip == 0U || lip == dst_be;
        }
        if (s->domain == MICROS_VFS_AF_INET6 && !s->v6only) {
            return net_ipv6_is_zero(s->local.ip)
                || (net_ipv6_is_v4mapped(s->local.ip)
                    && net_extract_v4mapped(s->local.ip) == dst_be);
        }
        return false;
    }
    if (s->tcp_state == MICROS_TCP_LISTEN || s->tcp_state == MICROS_TCP_CLOSED) {
        return false;
    }
    if (s->peer.port != src_port) {
        return false;
    }
    if (s->domain == MICROS_VFS_AF_INET) {
        uint32_t lip = net_ipv4_from_bytes(s->local.ip);
        uint32_t pip = net_ipv4_from_bytes(s->peer.ip);

        return (lip == 0U || lip == dst_be) && pip == src_be;
    }
    if (s->domain == MICROS_VFS_AF_INET6 && net_ipv6_is_v4mapped(s->peer.ip)) {
        uint32_t pip = net_extract_v4mapped(s->peer.ip);
        uint32_t lip = net_ipv6_is_v4mapped(s->local.ip) ? net_extract_v4mapped(s->local.ip) : 0U;

        return (lip == 0U || lip == dst_be) && pip == src_be;
    }
    return false;
}

static bool tcp_addr_matches_v6(
    const struct micros_net_socket *s,
    const uint8_t src[16],
    uint16_t src_port,
    const uint8_t dst[16],
    uint16_t dst_port,
    bool listener
)
{
    if (
        !s->in_use
        || s->sock_type != MICROS_VFS_SOCK_STREAM
        || s->domain != MICROS_VFS_AF_INET6
        || !s->bound
        || s->local.port != dst_port
    ) {
        return false;
    }
    if (listener) {
        if (s->tcp_state != MICROS_TCP_LISTEN) {
            return false;
        }
        return net_ipv6_is_zero(s->local.ip) || net_eq(s->local.ip, dst, 16U);
    }
    if (s->tcp_state == MICROS_TCP_LISTEN || s->tcp_state == MICROS_TCP_CLOSED) {
        return false;
    }
    return s->peer.port == src_port
        && (net_ipv6_is_zero(s->local.ip) || net_eq(s->local.ip, dst, 16U))
        && net_eq(s->peer.ip, src, 16U);
}

static void tcp_handle_listener_syn(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint16_t listen_slot,
    bool is_v6_pkt,
    const uint8_t src_ip[16],
    uint16_t src_port,
    const uint8_t dst_ip[16],
    uint16_t dst_port,
    uint32_t seq,
    uint16_t wnd
)
{
    struct micros_net_socket *ls = &state->sockets[listen_slot];
    uint64_t now_ms = tcp_now(io);
    uint8_t max_q = ls->backlog > 0U ? ls->backlog : 1U;

    if (max_q > MICROS_NET_ACCEPT_BACKLOG_MAX) {
        max_q = MICROS_NET_ACCEPT_BACKLOG_MAX;
    }
    /* Count both queued + half-open children for this listener. */
    uint8_t pending = ls->accept_count;

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        if (
            state->sockets[i].in_use
            && state->sockets[i].parent_slot == (int16_t)listen_slot
            && !state->sockets[i].accepted_ready
        ) {
            ++pending;
        }
    }
    if (pending >= max_q) {
        return;
    }
    int16_t child_slot = net_alloc_socket_slot(state);

    if (child_slot < 0) {
        return;
    }
    struct micros_net_socket *c = &state->sockets[child_slot];

    c->domain = ls->domain;
    c->sock_type = MICROS_VFS_SOCK_STREAM;
    c->protocol = MICROS_VFS_IPPROTO_TCP;
    c->net_ns = ls->net_ns;
    c->bound = true;
    c->connected = true;
    c->v6only = ls->v6only;
    c->reuseaddr = ls->reuseaddr;
    c->nodelay = ls->nodelay;
    c->ttl = ls->ttl;
    c->parent_slot = (int16_t)listen_slot;
    c->accepted_ready = false;
    c->local.family = c->domain;
    c->local.port = dst_port;
    c->peer.family = c->domain;
    c->peer.port = src_port;
    if (c->domain == MICROS_VFS_AF_INET) {
        net_copy(c->local.ip, dst_ip, 4U);
        net_copy(c->peer.ip, src_ip, 4U);
    } else if (is_v6_pkt) {
        net_copy(c->local.ip, dst_ip, 16U);
        net_copy(c->peer.ip, src_ip, 16U);
    } else {
        net_make_v4mapped(net_ipv4_from_bytes(dst_ip), c->local.ip);
        net_make_v4mapped(net_ipv4_from_bytes(src_ip), c->peer.ip);
    }

    c->tcp_state = MICROS_TCP_SYN_RCVD;
    c->irs = seq;
    c->rcv_nxt = seq + 1U;
    c->iss = tcp_next_isn(state, now_ms);
    c->snd_una = c->iss;
    c->snd_nxt = c->iss + 1U;
    c->snd_wnd = wnd > 0U ? wnd : (uint32_t)tcp_mss_for(state, c);
    c->rto_ms = MICROS_NET_TCP_RTO_INITIAL_MS;

    tcp_send_segment(
        state,
        io,
        c,
        c->iss,
        c->rcv_nxt,
        NET_TCP_SYN | NET_TCP_ACK,
        (uint16_t)tcp_mss_for(state, c),
        NULL,
        0U
    );
    tcp_arm_retrans(c, now_ms);
}

static void tcp_process_segment(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint16_t slot,
    uint32_t seq,
    uint32_t ack,
    uint8_t flags,
    uint16_t wnd,
    const uint8_t *payload,
    size_t payload_len
)
{
    struct micros_net_socket *s = &state->sockets[slot];
    uint64_t now_ms = tcp_now(io);
    bool has_syn = (flags & NET_TCP_SYN) != 0U;
    bool has_ack = (flags & NET_TCP_ACK) != 0U;
    bool has_fin = (flags & NET_TCP_FIN) != 0U;
    bool has_rst = (flags & NET_TCP_RST) != 0U;

    if (s->tcp_state == MICROS_TCP_SYN_SENT) {
        if (has_rst) {
            if (has_ack && ack == s->snd_nxt) {
                s->tcp_state = MICROS_TCP_CLOSED;
                s->connected = false;
                s->so_error = MICROS_VFS_RESULT_CONN_REFUSED;
                s->retrans_deadline_ms = 0U;
                state->readiness_dirty = true;
                if (s->owner_closed) {
                    net_release_socket_slot(state, slot);
                }
            }
            return;
        }
        if (has_syn && has_ack && ack == s->snd_nxt) {
            s->irs = seq;
            s->rcv_nxt = seq + 1U;
            s->snd_una = ack;
            s->snd_wnd = wnd > 0U ? wnd : (uint32_t)tcp_mss_for(state, s);
            s->syn_acked = true;
            s->tcp_state = MICROS_TCP_ESTABLISHED;
            s->connected = true;
            s->so_error = 0;
            s->retrans_deadline_ms = 0U;
            s->retrans_count = 0U;
            s->rto_ms = MICROS_NET_TCP_RTO_INITIAL_MS;
            state->readiness_dirty = true;
            tcp_send_segment(state, io, s, s->snd_nxt, s->rcv_nxt, NET_TCP_ACK, 0U, NULL, 0U);
            tcp_flush_tx(state, io, s);
            return;
        }
        return;
    }

    if (has_rst) {
        uint32_t rcv_wnd = (uint32_t)(MICROS_NET_TCP_BUF_SIZE - s->rx_len);
        bool seq_in_wnd = net_seq_le(s->rcv_nxt, seq)
            && (rcv_wnd == 0U ? seq == s->rcv_nxt : net_seq_lt(seq, s->rcv_nxt + rcv_wnd));

        if (!seq_in_wnd) {
            return;
        }
        if (s->tcp_state == MICROS_TCP_SYN_RCVD && !s->accepted_ready) {
            net_release_socket_slot(state, slot);
            return;
        }
        s->tcp_state = MICROS_TCP_CLOSED;
        s->peer_reset = true;
        s->rx_eof = true;
        s->so_error = MICROS_VFS_RESULT_CONN_RESET;
        s->retrans_deadline_ms = 0U;
        s->timewait_deadline_ms = 0U;
        state->readiness_dirty = true;
        if (s->owner_closed) {
            net_release_socket_slot(state, slot);
        }
        return;
    }

    if (s->tcp_state == MICROS_TCP_SYN_RCVD) {
        if (has_syn && seq == s->irs) {
            /* Duplicate SYN -> re-send SYN+ACK */
            tcp_send_segment(
                state,
                io,
                s,
                s->iss,
                s->rcv_nxt,
                NET_TCP_SYN | NET_TCP_ACK,
                (uint16_t)tcp_mss_for(state, s),
                NULL,
                0U
            );
            return;
        }
        if (!has_ack || ack != s->snd_nxt) {
            return;
        }
        s->snd_una = ack;
        s->snd_wnd = wnd > 0U ? wnd : (uint32_t)tcp_mss_for(state, s);
        s->syn_acked = true;
        s->tcp_state = MICROS_TCP_ESTABLISHED;
        s->retrans_deadline_ms = 0U;
        s->retrans_count = 0U;
        s->rto_ms = MICROS_NET_TCP_RTO_INITIAL_MS;

        if (
            s->parent_slot >= 0
            && (uint16_t)s->parent_slot < MICROS_NET_SOCKET_CAPACITY
            && state->sockets[s->parent_slot].in_use
            && state->sockets[s->parent_slot].tcp_state == MICROS_TCP_LISTEN
            && state->sockets[s->parent_slot].accept_count < MICROS_NET_ACCEPT_BACKLOG_MAX
        ) {
            struct micros_net_socket *ls = &state->sockets[s->parent_slot];
            uint8_t idx = (uint8_t)((ls->accept_head + ls->accept_count)
                % MICROS_NET_ACCEPT_BACKLOG_MAX);

            ls->accept_queue[idx] = net_make_handle(s->generation, slot);
            ++ls->accept_count;
            s->accepted_ready = true;
            state->readiness_dirty = true;
        } else {
            tcp_send_segment(state, io, s, s->snd_nxt, s->rcv_nxt, NET_TCP_RST, 0U, NULL, 0U);
            net_release_socket_slot(state, slot);
            return;
        }
        /* Fall through to process any piggybacked payload/FIN on the 3rd handshake ACK! */
    }

    if (s->tcp_state == MICROS_TCP_TIME_WAIT) {
        if (has_fin || payload_len > 0U) {
            tcp_send_segment(state, io, s, s->snd_nxt, s->rcv_nxt, NET_TCP_ACK, 0U, NULL, 0U);
            s->timewait_deadline_ms = now_ms + MICROS_NET_TCP_TIMEWAIT_MS;
        }
        return;
    }

    /* Process ACK */
    if (has_ack && net_seq_le(s->snd_una, ack) && net_seq_le(ack, s->snd_nxt)) {
        uint32_t prev_wnd = s->snd_wnd;

        s->snd_wnd = wnd;
        if (net_seq_gt(ack, s->snd_una)) {
            uint32_t delta = ack - s->snd_una;
            uint32_t data_acked = delta < s->tx_len ? delta : s->tx_len;

            if (data_acked > 0U) {
                net_ring_drop(&s->tx_head, &s->tx_len, MICROS_NET_TCP_BUF_SIZE, data_acked);
                state->readiness_dirty = true;
            }
            s->snd_una = ack;
            s->retrans_count = 0U;
            s->rto_ms = MICROS_NET_TCP_RTO_INITIAL_MS;
            if (s->snd_una == s->snd_nxt) {
                s->retrans_deadline_ms = 0U;
            } else {
                s->retrans_deadline_ms = now_ms + s->rto_ms;
            }

            if (s->fin_queued && net_seq_gt(ack, s->fin_seq)) {
                if (s->tcp_state == MICROS_TCP_FIN_WAIT_1) {
                    s->tcp_state = MICROS_TCP_FIN_WAIT_2;
                    if (s->owner_closed) {
                        s->timewait_deadline_ms = now_ms + MICROS_NET_TCP_TIMEWAIT_MS;
                    }
                } else if (s->tcp_state == MICROS_TCP_CLOSING) {
                    tcp_enter_time_wait(state, s, now_ms);
                    return;
                } else if (s->tcp_state == MICROS_TCP_LAST_ACK) {
                    s->tcp_state = MICROS_TCP_CLOSED;
                    s->retrans_deadline_ms = 0U;
                    state->readiness_dirty = true;
                    if (s->owner_closed) {
                        net_release_socket_slot(state, slot);
                    }
                    return;
                }
            }
            tcp_flush_tx(state, io, s);
        } else if (wnd > prev_wnd) {
            /* Pure window-update ACK (ack == snd_una, expanded window): flush queued TX. */
            if (s->snd_una == s->snd_nxt) {
                s->retrans_deadline_ms = 0U;
            }
            tcp_flush_tx(state, io, s);
        }
    }

    /* Process incoming payload & FIN */
    bool need_ack = false;

    if (payload_len > 0U) {
        const uint8_t *data = payload;
        size_t rem = payload_len;
        uint32_t cur_seq = seq;

        if (net_seq_lt(cur_seq, s->rcv_nxt)) {
            uint32_t overlap = s->rcv_nxt - cur_seq;

            if (overlap >= rem) {
                rem = 0U;
                need_ack = true;
            } else {
                data += overlap;
                rem -= overlap;
                cur_seq += overlap;
            }
        }
        if (rem > 0U) {
            if (cur_seq == s->rcv_nxt) {
                size_t space = MICROS_NET_TCP_BUF_SIZE - s->rx_len;
                size_t take = rem < space ? rem : space;

                if (take > 0U) {
                    if (!s->shut_rd && !s->owner_closed) {
                        (void)net_ring_write(
                            s->rx_buf, &s->rx_head, &s->rx_len, MICROS_NET_TCP_BUF_SIZE, data, take
                        );
                    }
                    s->rcv_nxt += (uint32_t)take;
                    state->readiness_dirty = true;
                }
                if (take < rem) {
                    /* Window filled before FIN: defer FIN until remaining bytes arrive. */
                    has_fin = false;
                }
                need_ack = true;
            } else {
                /* Out-of-order segment -> emit duplicate ACK for rcv_nxt */
                has_fin = false;
                need_ack = true;
            }
        }
    }

    if (has_fin && (seq + (uint32_t)payload_len) == s->rcv_nxt) {
        ++s->rcv_nxt;
        s->rx_eof = true;
        need_ack = true;
        state->readiness_dirty = true;
        if (s->tcp_state == MICROS_TCP_ESTABLISHED) {
            s->tcp_state = MICROS_TCP_CLOSE_WAIT;
        } else if (s->tcp_state == MICROS_TCP_FIN_WAIT_1) {
            s->tcp_state = MICROS_TCP_CLOSING;
        } else if (s->tcp_state == MICROS_TCP_FIN_WAIT_2) {
            tcp_enter_time_wait(state, s, now_ms);
        }
    } else if (
        has_fin
        && payload_len == 0U
        && net_seq_lt(seq, s->rcv_nxt)
        && (s->tcp_state == MICROS_TCP_CLOSE_WAIT
            || s->tcp_state == MICROS_TCP_CLOSING
            || s->tcp_state == MICROS_TCP_LAST_ACK)
    ) {
        /* Duplicate FIN retransmission: re-acknowledge current rcv_nxt. */
        need_ack = true;
    }

    if (need_ack) {
        tcp_send_segment(state, io, s, s->snd_nxt, s->rcv_nxt, NET_TCP_ACK, 0U, NULL, 0U);
    }
    if (s->owner_closed && s->tcp_state == MICROS_TCP_CLOSE_WAIT) {
        net_tcp_shutdown_wr(state, io, s);
    }
}

void net_tcp_rx_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint32_t dst_be,
    const uint8_t *tcp,
    size_t len
)
{
    if (len < 20U) {
        ++state->stats_rx_drops;
        return;
    }
    size_t doff = (size_t)(tcp[12] >> 4) * 4U;

    if (doff < 20U || doff > len) {
        ++state->stats_rx_drops;
        return;
    }
    if (net_ipv4_l4_checksum(src_be, dst_be, MICROS_VFS_IPPROTO_TCP, tcp, len) != 0U) {
        ++state->stats_rx_drops;
        return;
    }
    uint16_t src_port = net_rd16(&tcp[0]);
    uint16_t dst_port = net_rd16(&tcp[2]);
    uint32_t seq = net_rd32(&tcp[4]);
    uint32_t ack = net_rd32(&tcp[8]);
    uint8_t flags = tcp[13];
    uint16_t wnd = net_rd16(&tcp[14]);
    const uint8_t *payload = tcp + doff;
    size_t payload_len = len - doff;

    /* 1. Exact 4-tuple active connection match within ns */
    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        if (state->sockets[i].net_ns == ns
            && tcp_addr_matches_v4(&state->sockets[i], src_be, src_port, dst_be, dst_port, false)) {
            tcp_process_segment(state, io, i, seq, ack, flags, wnd, payload, payload_len);
            return;
        }
    }
    /* 2. Listening socket match for SYN (not ACK/RST) within ns */
    if ((flags & (NET_TCP_SYN | NET_TCP_ACK | NET_TCP_RST)) == NET_TCP_SYN) {
        for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
            if (state->sockets[i].net_ns == ns
                && tcp_addr_matches_v4(&state->sockets[i], src_be, src_port, dst_be, dst_port, true)) {
                uint8_t src_bytes[16];
                uint8_t dst_bytes[16];

                net_zero(src_bytes, sizeof(src_bytes));
                net_zero(dst_bytes, sizeof(dst_bytes));
                net_ipv4_to_bytes(src_be, src_bytes);
                net_ipv4_to_bytes(dst_be, dst_bytes);
                tcp_handle_listener_syn(
                    state, io, i, false, src_bytes, src_port, dst_bytes, dst_port, seq, wnd
                );
                return;
            }
        }
    }
    /* 3. Unmatched non-RST segment -> reply with RST in ns */
    if ((flags & NET_TCP_RST) == 0U) {
        if ((flags & NET_TCP_ACK) != 0U) {
            tcp_send_raw_v4(
                state, io, ns, dst_be, dst_port, src_be, src_port, ack, 0U, NET_TCP_RST, 0U, 0U, 64U,
                NULL, 0U
            );
        } else {
            uint32_t r_ack = seq + (uint32_t)payload_len
                + ((flags & NET_TCP_SYN) != 0U ? 1U : 0U)
                + ((flags & NET_TCP_FIN) != 0U ? 1U : 0U);

            tcp_send_raw_v4(
                state, io, ns, dst_be, dst_port, src_be, src_port, 0U, r_ack,
                NET_TCP_RST | NET_TCP_ACK, 0U, 0U, 64U, NULL, 0U
            );
        }
    }
}

void net_tcp_rx_v6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    const uint8_t *tcp,
    size_t len
)
{
    if (len < 20U) {
        ++state->stats_rx_drops;
        return;
    }
    size_t doff = (size_t)(tcp[12] >> 4) * 4U;

    if (doff < 20U || doff > len) {
        ++state->stats_rx_drops;
        return;
    }
    if (net_ipv6_l4_checksum(src, dst, MICROS_VFS_IPPROTO_TCP, tcp, len) != 0U) {
        ++state->stats_rx_drops;
        return;
    }
    uint16_t src_port = net_rd16(&tcp[0]);
    uint16_t dst_port = net_rd16(&tcp[2]);
    uint32_t seq = net_rd32(&tcp[4]);
    uint32_t ack = net_rd32(&tcp[8]);
    uint8_t flags = tcp[13];
    uint16_t wnd = net_rd16(&tcp[14]);
    const uint8_t *payload = tcp + doff;
    size_t payload_len = len - doff;

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        if (state->sockets[i].net_ns == ns
            && tcp_addr_matches_v6(&state->sockets[i], src, src_port, dst, dst_port, false)) {
            tcp_process_segment(state, io, i, seq, ack, flags, wnd, payload, payload_len);
            return;
        }
    }
    if ((flags & (NET_TCP_SYN | NET_TCP_ACK | NET_TCP_RST)) == NET_TCP_SYN) {
        for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
            if (state->sockets[i].net_ns == ns
                && tcp_addr_matches_v6(&state->sockets[i], src, src_port, dst, dst_port, true)) {
                tcp_handle_listener_syn(
                    state, io, i, true, src, src_port, dst, dst_port, seq, wnd
                );
                return;
            }
        }
    }
    if ((flags & NET_TCP_RST) == 0U) {
        if ((flags & NET_TCP_ACK) != 0U) {
            tcp_send_raw_v6(
                state, io, ns, dst, dst_port, src, src_port, ack, 0U, NET_TCP_RST, 0U, 0U, 64U,
                NULL, 0U
            );
        } else {
            uint32_t r_ack = seq + (uint32_t)payload_len
                + ((flags & NET_TCP_SYN) != 0U ? 1U : 0U)
                + ((flags & NET_TCP_FIN) != 0U ? 1U : 0U);

            tcp_send_raw_v6(
                state, io, ns, dst, dst_port, src, src_port, 0U, r_ack,
                NET_TCP_RST | NET_TCP_ACK, 0U, 0U, 64U, NULL, 0U
            );
        }
    }
}

enum micros_vfs_result net_tcp_connect(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const struct micros_net_addr *dest,
    bool nonblock
)
{
    uint64_t now_ms = tcp_now(io);

    if (s->tcp_state == MICROS_TCP_ESTABLISHED) {
        return MICROS_VFS_RESULT_IS_CONN;
    }
    if (s->tcp_state == MICROS_TCP_SYN_SENT) {
        return MICROS_VFS_RESULT_ALREADY;
    }
    if (s->tcp_state == MICROS_TCP_LISTEN) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (dest->port == 0U) {
        return MICROS_VFS_RESULT_ADDR_NOT_AVAIL;
    }
    if (dest->family != s->domain) {
        return MICROS_VFS_RESULT_AF_NO_SUPPORT;
    }

    struct micros_net_addr resolved_peer = *dest;

    if (s->domain == MICROS_VFS_AF_INET) {
        uint32_t d4 = net_ipv4_from_bytes(resolved_peer.ip);

        if (d4 == 0U) {
            d4 = net_ipv4_make(127U, 0U, 0U, 1U);
            net_ipv4_to_bytes(d4, resolved_peer.ip);
        }
        if (!net_ipv4_is_local(state, s->net_ns, d4)
            && net_route_peek_iface_v4(state, s->net_ns, d4) == MICROS_NET_IFACE_ANY) {
            return MICROS_VFS_RESULT_NET_UNREACH;
        }
        if (!s->bound) {
            uint16_t port = net_alloc_ephemeral_port(state, s->net_ns, s->domain, s->sock_type, s->protocol);

            if (port == 0U) {
                return MICROS_VFS_RESULT_ADDR_IN_USE;
            }
            s->local.family = MICROS_VFS_AF_INET;
            s->local.port = port;
            s->bound = true;
        }
        if (net_ipv4_from_bytes(s->local.ip) == 0U) {
            uint32_t s4 = net_ipv4_select_src(state, s->net_ns, d4);
            net_ipv4_to_bytes(s4, s->local.ip);
        }
    } else {
        if (net_ipv6_is_v4mapped(resolved_peer.ip) && s->v6only) {
            return MICROS_VFS_RESULT_NET_UNREACH;
        }
        if (net_ipv6_is_zero(resolved_peer.ip)) {
            resolved_peer.ip[15] = 1U;
        }
        if (net_ipv6_is_v4mapped(resolved_peer.ip)) {
            uint32_t d4 = net_extract_v4mapped(resolved_peer.ip);

            if (!net_ipv4_is_local(state, s->net_ns, d4)
                && net_route_peek_iface_v4(state, s->net_ns, d4) == MICROS_NET_IFACE_ANY) {
                return MICROS_VFS_RESULT_NET_UNREACH;
            }
        } else if (s->net_ns != 0U && !net_ipv6_is_local(state, s->net_ns, resolved_peer.ip)) {
            uint8_t dummy_slot = 0U;

            if (!net_veth_find_v6_egress(state, s->net_ns, resolved_peer.ip, &dummy_slot)) {
                return MICROS_VFS_RESULT_NET_UNREACH;
            }
        }
        if (!s->bound) {
            uint16_t port = net_alloc_ephemeral_port(state, s->net_ns, s->domain, s->sock_type, s->protocol);

            if (port == 0U) {
                return MICROS_VFS_RESULT_ADDR_IN_USE;
            }
            s->local.family = MICROS_VFS_AF_INET6;
            s->local.port = port;
            s->bound = true;
        }
        if (net_ipv6_is_zero(s->local.ip)) {
            if (net_ipv6_is_v4mapped(resolved_peer.ip)) {
                uint32_t d4 = net_extract_v4mapped(resolved_peer.ip);
                uint32_t s4 = net_ipv4_select_src(state, s->net_ns, d4);
                net_make_v4mapped(s4, s->local.ip);
            } else {
                net_ipv6_select_src(state, s->net_ns, resolved_peer.ip, s->local.ip);
            }
        }
    }

    s->peer = resolved_peer;
    s->iss = tcp_next_isn(state, now_ms);
    s->snd_una = s->iss;
    s->snd_nxt = s->iss + 1U;
    s->rcv_nxt = 0U;
    s->snd_wnd = (uint32_t)tcp_mss_for(state, s);
    s->syn_acked = false;
    s->so_error = 0;
    s->peer_reset = false;
    s->rx_eof = false;
    s->fin_queued = false;
    s->rto_ms = MICROS_NET_TCP_RTO_INITIAL_MS;
    s->retrans_count = 0U;
    s->retrans_deadline_ms = 0U;
    s->tcp_state = MICROS_TCP_SYN_SENT;

    tcp_send_segment(
        state, io, s, s->iss, 0U, NET_TCP_SYN, (uint16_t)tcp_mss_for(state, s), NULL, 0U
    );
    /* For loopback connections, SYN -> SYN+ACK -> ACK already completed synchronously! */
    if (s->tcp_state == MICROS_TCP_ESTABLISHED) {
        return MICROS_VFS_RESULT_OK;
    }
    if (s->tcp_state == MICROS_TCP_CLOSED) {
        int32_t err = s->so_error;

        s->so_error = 0;
        return err != 0 ? (enum micros_vfs_result)err : MICROS_VFS_RESULT_CONN_REFUSED;
    }
    tcp_arm_retrans(s, now_ms);
    return nonblock ? MICROS_VFS_RESULT_IN_PROGRESS : MICROS_VFS_RESULT_AGAIN;
}

enum micros_vfs_result net_tcp_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    size_t *sent_out
)
{
    if (s->shut_wr || s->fin_queued) {
        return MICROS_VFS_RESULT_BROKEN_PIPE;
    }
    if (s->peer_reset) {
        return MICROS_VFS_RESULT_CONN_RESET;
    }
    if (s->tcp_state != MICROS_TCP_ESTABLISHED && s->tcp_state != MICROS_TCP_CLOSE_WAIT) {
        return s->tcp_state == MICROS_TCP_SYN_SENT
            ? MICROS_VFS_RESULT_AGAIN
            : MICROS_VFS_RESULT_NOT_CONN;
    }
    if (len == 0U) {
        *sent_out = 0U;
        return MICROS_VFS_RESULT_OK;
    }
    size_t space = MICROS_NET_TCP_BUF_SIZE - s->tx_len;

    if (space == 0U) {
        return MICROS_VFS_RESULT_AGAIN;
    }
    size_t written = net_ring_write(
        s->tx_buf, &s->tx_head, &s->tx_len, MICROS_NET_TCP_BUF_SIZE, data, len
    );

    tcp_flush_tx(state, io, s);
    *sent_out = written;
    return MICROS_VFS_RESULT_OK;
}

void net_tcp_shutdown_wr(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s
)
{
    s->shut_wr = true;
    if (
        s->fin_queued
        || (s->tcp_state != MICROS_TCP_ESTABLISHED && s->tcp_state != MICROS_TCP_CLOSE_WAIT)
    ) {
        return;
    }
    s->fin_queued = true;
    s->fin_seq = s->snd_una + s->tx_len;
    s->tcp_state = (s->tcp_state == MICROS_TCP_CLOSE_WAIT)
        ? MICROS_TCP_LAST_ACK
        : MICROS_TCP_FIN_WAIT_1;
    tcp_flush_tx(state, io, s);
}

void net_tcp_close(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint16_t slot
)
{
    struct micros_net_socket *s = &state->sockets[slot];

    if (s->tcp_state == MICROS_TCP_LISTEN) {
        /* Abort any unaccepted or half-open child sockets owned by this listener. */
        for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
            if (state->sockets[i].in_use && state->sockets[i].parent_slot == (int16_t)slot) {
                tcp_send_segment(
                    state, io, &state->sockets[i],
                    state->sockets[i].snd_nxt, state->sockets[i].rcv_nxt,
                    NET_TCP_RST, 0U, NULL, 0U
                );
                net_release_socket_slot(state, i);
            }
        }
        net_release_socket_slot(state, slot);
        return;
    }
    if (s->tcp_state == MICROS_TCP_CLOSED || s->tcp_state == MICROS_TCP_SYN_SENT) {
        net_release_socket_slot(state, slot);
        return;
    }
    if (s->rx_len > 0U && !s->shut_rd) {
        /* RFC 1122 / POSIX: closing with unread data sends RST. */
        tcp_send_segment(state, io, s, s->snd_nxt, s->rcv_nxt, NET_TCP_RST, 0U, NULL, 0U);
        net_release_socket_slot(state, slot);
        return;
    }
    s->owner_closed = true;
    s->shut_rd = true;
    if (s->tcp_state == MICROS_TCP_ESTABLISHED || s->tcp_state == MICROS_TCP_CLOSE_WAIT) {
        net_tcp_shutdown_wr(state, io, s);
        /* Loopback FIN/ACK may have already released the slot during shutdown_wr. */
        if (!state->sockets[slot].in_use) {
            return;
        }
    }
    if (s->tcp_state == MICROS_TCP_FIN_WAIT_2 && s->timewait_deadline_ms == 0U) {
        s->timewait_deadline_ms = tcp_now(io) + MICROS_NET_TCP_TIMEWAIT_MS;
    }
    if (s->tcp_state == MICROS_TCP_CLOSED) {
        net_release_socket_slot(state, slot);
    }
}

void net_tcp_on_recv_consumed(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s
)
{
    if (
        s->tcp_state == MICROS_TCP_ESTABLISHED
        || s->tcp_state == MICROS_TCP_FIN_WAIT_1
        || s->tcp_state == MICROS_TCP_FIN_WAIT_2
    ) {
        tcp_send_segment(state, io, s, s->snd_nxt, s->rcv_nxt, NET_TCP_ACK, 0U, NULL, 0U);
    }
}

void net_tcp_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
)
{
    uint64_t now_ms = tcp_now(io);

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        struct micros_net_socket *s = &state->sockets[i];

        if (!s->in_use || s->sock_type != MICROS_VFS_SOCK_STREAM) {
            continue;
        }
        if (s->tcp_state == MICROS_TCP_TIME_WAIT) {
            if (now_ms >= s->timewait_deadline_ms) {
                if (s->owner_closed) {
                    net_release_socket_slot(state, i);
                } else {
                    s->tcp_state = MICROS_TCP_CLOSED;
                    s->timewait_deadline_ms = 0U;
                    state->readiness_dirty = true;
                }
            }
            continue;
        }
        if (
            s->tcp_state == MICROS_TCP_FIN_WAIT_2
            && s->owner_closed
            && s->timewait_deadline_ms != 0U
            && now_ms >= s->timewait_deadline_ms
        ) {
            net_release_socket_slot(state, i);
            continue;
        }
        if (s->retrans_deadline_ms == 0U || now_ms < s->retrans_deadline_ms) {
            continue;
        }
        if (s->retrans_count >= MICROS_NET_TCP_MAX_RETRIES) {
            s->tcp_state = MICROS_TCP_CLOSED;
            s->retrans_deadline_ms = 0U;
            s->peer_reset = true;
            s->rx_eof = true;
            s->so_error = MICROS_VFS_RESULT_CONN_RESET;
            state->readiness_dirty = true;
            if (s->owner_closed || (s->parent_slot >= 0 && !s->accepted_ready)) {
                net_release_socket_slot(state, i);
            }
            continue;
        }
        ++s->retrans_count;
        s->rto_ms = s->rto_ms * 2U;
        if (s->rto_ms > MICROS_NET_TCP_RTO_MAX_MS) {
            s->rto_ms = MICROS_NET_TCP_RTO_MAX_MS;
        }
        s->retrans_deadline_ms = now_ms + s->rto_ms;

        if (s->tcp_state == MICROS_TCP_SYN_SENT) {
            tcp_send_segment(
                state, io, s, s->iss, 0U, NET_TCP_SYN, (uint16_t)tcp_mss_for(state, s), NULL, 0U
            );
        } else if (s->tcp_state == MICROS_TCP_SYN_RCVD) {
            tcp_send_segment(
                state, io, s, s->iss, s->rcv_nxt, NET_TCP_SYN | NET_TCP_ACK,
                (uint16_t)tcp_mss_for(state, s), NULL, 0U
            );
        } else if (s->tx_len > 0U) {
            size_t mss = tcp_mss_for(state, s);
            uint32_t in_flight = s->snd_nxt - s->snd_una;

            if (in_flight == 0U && s->snd_wnd == 0U) {
                /* RFC 9293 zero-window persist probe: emit 1 byte and advance snd_nxt. */
                net_ring_peek_at(
                    s->tx_buf, s->tx_head, MICROS_NET_TCP_BUF_SIZE, 0U, state->tcp_chunk_buf, 1U
                );
                s->snd_nxt = s->snd_una + 1U;
                tcp_send_segment(
                    state, io, s, s->snd_una, s->rcv_nxt, NET_TCP_ACK, 0U, state->tcp_chunk_buf, 1U
                );
            } else if (in_flight > 0U) {
                size_t take = s->tx_len < in_flight ? s->tx_len : (size_t)in_flight;

                if (take > mss) {
                    take = mss;
                }
                uint8_t flags = NET_TCP_ACK | NET_TCP_PSH;

                net_ring_peek_at(
                    s->tx_buf, s->tx_head, MICROS_NET_TCP_BUF_SIZE, 0U, state->tcp_chunk_buf, take
                );
                if (
                    s->fin_queued
                    && net_seq_gt(s->snd_nxt, s->fin_seq)
                    && (s->snd_una + (uint32_t)take) == s->fin_seq
                ) {
                    flags |= NET_TCP_FIN;
                }
                tcp_send_segment(
                    state, io, s, s->snd_una, s->rcv_nxt, flags, 0U, state->tcp_chunk_buf, take
                );
            }
        } else if (s->fin_queued && net_seq_le(s->snd_una, s->fin_seq) && net_seq_gt(s->snd_nxt, s->fin_seq)) {
            tcp_send_segment(
                state, io, s, s->fin_seq, s->rcv_nxt, NET_TCP_FIN | NET_TCP_ACK, 0U, NULL, 0U
            );
        }
    }
}
