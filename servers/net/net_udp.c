#include "servers/net/net_internal.h"

static bool udp_socket_matches_v4(
    const struct micros_net_socket *s,
    uint8_t ns,
    uint32_t src_be,
    uint16_t src_port,
    uint32_t dst_be,
    uint16_t dst_port
)
{
    if (!s->in_use || s->owner_closed || s->net_ns != ns
        || s->sock_type != MICROS_VFS_SOCK_DGRAM || !s->bound) {
        return false;
    }
    if (s->local.port != dst_port) {
        return false;
    }
    if (s->domain == MICROS_VFS_AF_INET) {
        uint32_t lip = net_ipv4_from_bytes(s->local.ip);

        if (lip != 0U && lip != dst_be) {
            return false;
        }
        if (s->connected) {
            uint32_t pip = net_ipv4_from_bytes(s->peer.ip);

            if ((pip != 0U && pip != src_be) || (s->peer.port != 0U && s->peer.port != src_port)) {
                return false;
            }
        }
        return true;
    }
    if (s->domain == MICROS_VFS_AF_INET6 && !s->v6only) {
        if (!net_ipv6_is_zero(s->local.ip)) {
            if (!net_ipv6_is_v4mapped(s->local.ip)
                || net_extract_v4mapped(s->local.ip) != dst_be) {
                return false;
            }
        }
        if (s->connected) {
            if (!net_ipv6_is_v4mapped(s->peer.ip)
                || net_extract_v4mapped(s->peer.ip) != src_be
                || (s->peer.port != 0U && s->peer.port != src_port)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static bool udp_socket_matches_v6(
    const struct micros_net_socket *s,
    uint8_t ns,
    const uint8_t src[16],
    uint16_t src_port,
    const uint8_t dst[16],
    uint16_t dst_port
)
{
    if (
        !s->in_use
        || s->owner_closed
        || s->net_ns != ns
        || s->sock_type != MICROS_VFS_SOCK_DGRAM
        || s->domain != MICROS_VFS_AF_INET6
        || !s->bound
        || s->local.port != dst_port
    ) {
        return false;
    }
    if (!net_ipv6_is_zero(s->local.ip) && !net_eq(s->local.ip, dst, 16U)) {
        return false;
    }
    if (s->connected) {
        if (
            (!net_ipv6_is_zero(s->peer.ip) && !net_eq(s->peer.ip, src, 16U))
            || (s->peer.port != 0U && s->peer.port != src_port)
        ) {
            return false;
        }
    }
    return true;
}

void net_udp_rx_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint32_t dst_be,
    const uint8_t *udp,
    size_t len
)
{
    if (len < 8U) {
        ++state->stats_rx_drops;
        return;
    }
    uint16_t src_port = net_rd16(&udp[0]);
    uint16_t dst_port = net_rd16(&udp[2]);
    uint16_t ulen = net_rd16(&udp[4]);
    uint16_t cksum = net_rd16(&udp[6]);

    if (ulen < 8U || ulen > len) {
        ++state->stats_rx_drops;
        return;
    }
    if (cksum != 0U && net_ipv4_l4_checksum(src_be, dst_be, MICROS_VFS_IPPROTO_UDP, udp, ulen) != 0U) {
        ++state->stats_rx_drops;
        return;
    }
    const uint8_t *payload = udp + 8;
    size_t payload_len = (size_t)ulen - 8U;

    /* Intercept DHCPv4 responses (sport 67 -> dport 68) on host netns 0. */
    if (ns == 0U && dst_port == 68U && src_port == 67U && state->dhcp.phase != MICROS_DHCP_IDLE) {
        net_dhcp_rx(state, io, payload, payload_len);
    }

    /* Intercept WireGuard UDP packets on wg0 listen_port (host netns 0, non-nested). */
    if (
        ns == 0U
        && !state->wg.delivering
        && state->wg.link_up
        && state->wg.has_privkey
        && state->wg.listen_port != 0U
        && dst_port == state->wg.listen_port
    ) {
        uint8_t src_ip[16];

        net_zero(src_ip, sizeof(src_ip));
        net_ipv4_to_bytes(src_be, src_ip);
        if (net_wg_rx_udp(state, io, 4U, src_ip, src_port, payload, payload_len)) {
            return;
        }
    }

    int16_t best_slot = -1;

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        const struct micros_net_socket *s = &state->sockets[i];

        if (!udp_socket_matches_v4(s, ns, src_be, src_port, dst_be, dst_port)) {
            continue;
        }
        if (best_slot < 0 || s->connected) {
            best_slot = (int16_t)i;
            if (s->connected) {
                break;
            }
        }
    }
    if (best_slot < 0) {
        return;
    }
    struct micros_net_socket *target = &state->sockets[best_slot];

    if (target->shut_rd) {
        return;
    }
    struct micros_net_addr src_addr;

    net_zero(&src_addr, sizeof(src_addr));
    if (target->domain == MICROS_VFS_AF_INET6) {
        src_addr.family = MICROS_VFS_AF_INET6;
        src_addr.port = src_port;
        net_make_v4mapped(src_be, src_addr.ip);
    } else {
        src_addr.family = MICROS_VFS_AF_INET;
        src_addr.port = src_port;
        net_ipv4_to_bytes(src_be, src_addr.ip);
    }
    if (net_dgram_push(target, payload, payload_len, &src_addr)) {
        state->readiness_dirty = true;
    }
}

void net_udp_rx_v6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    const uint8_t *udp,
    size_t len
)
{
    if (len < 8U) {
        ++state->stats_rx_drops;
        return;
    }
    uint16_t src_port = net_rd16(&udp[0]);
    uint16_t dst_port = net_rd16(&udp[2]);
    uint16_t ulen = net_rd16(&udp[4]);
    uint16_t cksum = net_rd16(&udp[6]);

    /* RFC 8200: UDP checksum over IPv6 MUST NOT be zero. */
    if (
        ulen < 8U
        || ulen > len
        || cksum == 0U
        || net_ipv6_l4_checksum(src, dst, MICROS_VFS_IPPROTO_UDP, udp, ulen) != 0U
    ) {
        ++state->stats_rx_drops;
        return;
    }
    const uint8_t *payload = udp + 8;
    size_t payload_len = (size_t)ulen - 8U;

    /* Intercept WireGuard UDP packets over IPv6 on wg0 listen_port (host netns 0, non-nested). */
    if (
        ns == 0U
        && !state->wg.delivering
        && state->wg.link_up
        && state->wg.has_privkey
        && state->wg.listen_port != 0U
        && dst_port == state->wg.listen_port
    ) {
        if (net_wg_rx_udp(state, io, 6U, src, src_port, payload, payload_len)) {
            return;
        }
    }
    int16_t best_slot = -1;

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        const struct micros_net_socket *s = &state->sockets[i];

        if (!udp_socket_matches_v6(s, ns, src, src_port, dst, dst_port)) {
            continue;
        }
        if (best_slot < 0 || s->connected) {
            best_slot = (int16_t)i;
            if (s->connected) {
                break;
            }
        }
    }
    if (best_slot < 0) {
        return;
    }
    struct micros_net_socket *target = &state->sockets[best_slot];

    if (target->shut_rd) {
        return;
    }
    struct micros_net_addr src_addr;

    net_zero(&src_addr, sizeof(src_addr));
    src_addr.family = MICROS_VFS_AF_INET6;
    src_addr.port = src_port;
    net_copy(src_addr.ip, src, 16U);
    if (net_dgram_push(target, payload, payload_len, &src_addr)) {
        state->readiness_dirty = true;
    }
}

enum micros_vfs_result net_udp_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    const struct micros_net_addr *dest_or_null,
    size_t *sent_out
)
{
    const struct micros_net_addr *dst = dest_or_null != NULL ? dest_or_null : (s->connected ? &s->peer : NULL);

    if (dst == NULL || dst->family == MICROS_VFS_AF_UNSPEC) {
        return MICROS_VFS_RESULT_DEST_ADDR_REQ;
    }
    if (dst->port == 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (!s->bound) {
        uint16_t port = net_alloc_ephemeral_port(state, s->net_ns, s->domain, s->sock_type, s->protocol);

        if (port == 0U) {
            return MICROS_VFS_RESULT_ADDR_IN_USE;
        }
        s->local.family = s->domain;
        s->local.port = port;
        s->bound = true;
    }

    bool use_v4 = false;
    uint32_t dst_v4_be = 0U;

    if (s->domain == MICROS_VFS_AF_INET) {
        if (dst->family != MICROS_VFS_AF_INET) {
            return MICROS_VFS_RESULT_AF_NO_SUPPORT;
        }
        use_v4 = true;
        dst_v4_be = net_ipv4_from_bytes(dst->ip);
        if (dst_v4_be == 0U) {
            dst_v4_be = net_ipv4_make(127U, 0U, 0U, 1U);
        }
    } else if (s->domain == MICROS_VFS_AF_INET6) {
        if (dst->family != MICROS_VFS_AF_INET6) {
            return MICROS_VFS_RESULT_AF_NO_SUPPORT;
        }
        if (net_ipv6_is_v4mapped(dst->ip)) {
            if (s->v6only) {
                return MICROS_VFS_RESULT_NET_UNREACH;
            }
            use_v4 = true;
            dst_v4_be = net_extract_v4mapped(dst->ip);
        }
    } else {
        return MICROS_VFS_RESULT_AF_NO_SUPPORT;
    }

    if (use_v4) {
        uint32_t eff_mtu = MICROS_NET_MTU_DEFAULT;

        if (!net_ipv4_is_local(state, s->net_ns, dst_v4_be)) {
            uint8_t pif = net_route_peek_iface_v4(state, s->net_ns, dst_v4_be);

            if (pif == MICROS_NET_IFACE_WG0) {
                eff_mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
            } else if (MICROS_NET_IFACE_IS_VETH(pif)) {
                uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(pif);

                if (state->veth[vs].mtu != 0U) {
                    eff_mtu = state->veth[vs].mtu;
                }
            } else if (s->net_ns == 0U && state->cfg.mtu != 0U) {
                eff_mtu = state->cfg.mtu;
            }
        }

        if (8U + len > eff_mtu - 20U) {
            return MICROS_VFS_RESULT_MSG_SIZE;
        }
        uint32_t src_v4 = 0U;

        if (s->domain == MICROS_VFS_AF_INET) {
            src_v4 = net_ipv4_from_bytes(s->local.ip);
        } else if (s->bound && net_ipv6_is_v4mapped(s->local.ip)) {
            src_v4 = net_extract_v4mapped(s->local.ip);
        }

        if (src_v4 == 0U) {
            src_v4 = net_ipv4_select_src(state, s->net_ns, dst_v4_be);
        }
        uint8_t *udp = state->l4_tx_buf;

        net_wr16(&udp[0], s->local.port);
        net_wr16(&udp[2], dst->port);
        net_wr16(&udp[4], (uint16_t)(8U + len));
        net_wr16(&udp[6], 0U);
        if (len > 0U) {
            net_copy(&udp[8], data, len);
        }
        uint16_t ck = net_ipv4_l4_checksum(src_v4, dst_v4_be, MICROS_VFS_IPPROTO_UDP, udp, 8U + len);
        net_wr16(&udp[6], ck == 0U ? UINT16_C(0xffff) : ck);
        if (!net_ipv4_tx(state, io, s->net_ns, src_v4, dst_v4_be, MICROS_VFS_IPPROTO_UDP, s->ttl, udp, 8U + len)) {
            return MICROS_VFS_RESULT_NET_UNREACH;
        }
        *sent_out = len;
        return MICROS_VFS_RESULT_OK;
    }

    uint32_t eff_mtu_v6 = MICROS_NET_MTU_DEFAULT;

    if (!net_ipv6_is_local(state, s->net_ns, dst->ip)) {
        uint8_t vslot = 0U;

        if (net_veth_find_v6_egress(state, s->net_ns, dst->ip, &vslot)) {
            if (state->veth[vslot].mtu != 0U) {
                eff_mtu_v6 = state->veth[vslot].mtu;
            }
        } else if (s->net_ns == 0U && net_wg_is_v6_routed(state, dst->ip)) {
            eff_mtu_v6 = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
        } else if (s->net_ns == 0U && state->cfg.mtu != 0U) {
            eff_mtu_v6 = state->cfg.mtu;
        }
    }

    if (8U + len > eff_mtu_v6 - 40U) {
        return MICROS_VFS_RESULT_MSG_SIZE;
    }
    uint8_t dst_v6[16];
    uint8_t src_v6[16];

    net_copy(dst_v6, dst->ip, 16U);
    if (net_ipv6_is_zero(dst_v6)) {
        dst_v6[15] = 1U; /* :: -> ::1 */
    }
    if (net_ipv6_is_zero(s->local.ip)) {
        net_ipv6_select_src(state, s->net_ns, dst_v6, src_v6);
    } else if (net_ipv6_is_v4mapped(s->local.ip)) {
        return MICROS_VFS_RESULT_NET_UNREACH;
    } else {
        net_copy(src_v6, s->local.ip, 16U);
    }
    uint8_t *udp = state->l4_tx_buf;

    net_wr16(&udp[0], s->local.port);
    net_wr16(&udp[2], dst->port);
    net_wr16(&udp[4], (uint16_t)(8U + len));
    net_wr16(&udp[6], 0U);
    if (len > 0U) {
        net_copy(&udp[8], data, len);
    }
    uint16_t ck = net_ipv6_l4_checksum(src_v6, dst_v6, MICROS_VFS_IPPROTO_UDP, udp, 8U + len);
    net_wr16(&udp[6], ck == 0U ? UINT16_C(0xffff) : ck);
    if (!net_ipv6_tx(state, io, s->net_ns, src_v6, dst_v6, MICROS_VFS_IPPROTO_UDP, s->ttl, udp, 8U + len)) {
        return MICROS_VFS_RESULT_NET_UNREACH;
    }
    *sent_out = len;
    return MICROS_VFS_RESULT_OK;
}

void net_raw_rx_v4(
    struct micros_net_state *state,
    uint8_t ns,
    uint32_t src_be,
    uint8_t proto,
    const uint8_t *ip_pkt,
    size_t ip_len
)
{
    struct micros_net_addr src_addr;

    net_zero(&src_addr, sizeof(src_addr));
    src_addr.family = MICROS_VFS_AF_INET;
    net_ipv4_to_bytes(src_be, src_addr.ip);

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        struct micros_net_socket *s = &state->sockets[i];

        if (
            !s->in_use
            || s->owner_closed
            || s->net_ns != ns
            || s->sock_type != MICROS_VFS_SOCK_RAW
            || s->domain != MICROS_VFS_AF_INET
            || s->shut_rd
        ) {
            continue;
        }
        if (s->protocol != proto && s->protocol != MICROS_VFS_IPPROTO_RAW) {
            continue;
        }
        if (s->bound) {
            uint32_t lip = net_ipv4_from_bytes(s->local.ip);
            uint32_t dst_be = net_ipv4_from_bytes(&ip_pkt[16]);

            if (lip != 0U && lip != dst_be) {
                continue;
            }
        }
        if (s->connected) {
            uint32_t pip = net_ipv4_from_bytes(s->peer.ip);

            if (pip != 0U && pip != src_be) {
                continue;
            }
        }
        if (net_dgram_push(s, ip_pkt, ip_len, &src_addr)) {
            state->readiness_dirty = true;
        }
    }
}

void net_raw_rx_v6(
    struct micros_net_state *state,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    uint8_t next_hdr,
    const uint8_t *payload,
    size_t payload_len
)
{
    struct micros_net_addr src_addr;

    net_zero(&src_addr, sizeof(src_addr));
    src_addr.family = MICROS_VFS_AF_INET6;
    net_copy(src_addr.ip, src, 16U);

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        struct micros_net_socket *s = &state->sockets[i];

        if (
            !s->in_use
            || s->owner_closed
            || s->net_ns != ns
            || s->sock_type != MICROS_VFS_SOCK_RAW
            || s->domain != MICROS_VFS_AF_INET6
            || s->shut_rd
        ) {
            continue;
        }
        if (s->protocol != next_hdr && s->protocol != MICROS_VFS_IPPROTO_RAW) {
            continue;
        }
        if (s->bound && !net_ipv6_is_zero(s->local.ip) && !net_eq(s->local.ip, dst, 16U)) {
            continue;
        }
        if (s->connected && !net_ipv6_is_zero(s->peer.ip) && !net_eq(s->peer.ip, src, 16U)) {
            continue;
        }
        if (net_dgram_push(s, payload, payload_len, &src_addr)) {
            state->readiness_dirty = true;
        }
    }
}

enum micros_vfs_result net_raw_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    const struct micros_net_addr *dest_or_null,
    size_t *sent_out
)
{
    const struct micros_net_addr *dst = dest_or_null != NULL ? dest_or_null : (s->connected ? &s->peer : NULL);

    if (s->domain == MICROS_VFS_AF_INET) {
        if (s->hdrincl || s->protocol == MICROS_VFS_IPPROTO_RAW) {
            if (!net_ipv4_tx_raw_packet(state, io, s->net_ns, data, len)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
            *sent_out = len;
            return MICROS_VFS_RESULT_OK;
        }
        if (dst == NULL || dst->family != MICROS_VFS_AF_INET) {
            return dst == NULL ? MICROS_VFS_RESULT_DEST_ADDR_REQ : MICROS_VFS_RESULT_AF_NO_SUPPORT;
        }
        uint32_t dst_be = net_ipv4_from_bytes(dst->ip);
        uint32_t eff_mtu = MICROS_NET_MTU_DEFAULT;

        if (!net_ipv4_is_local(state, s->net_ns, dst_be)) {
            uint8_t pif = net_route_peek_iface_v4(state, s->net_ns, dst_be);

            if (pif == MICROS_NET_IFACE_WG0) {
                eff_mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
            } else if (MICROS_NET_IFACE_IS_VETH(pif)) {
                uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(pif);

                if (state->veth[vs].mtu != 0U) {
                    eff_mtu = state->veth[vs].mtu;
                }
            } else if (s->net_ns == 0U && state->cfg.mtu != 0U) {
                eff_mtu = state->cfg.mtu;
            }
        }

        if (len > eff_mtu - 20U) {
            return MICROS_VFS_RESULT_MSG_SIZE;
        }
        uint32_t src_be = s->bound ? net_ipv4_from_bytes(s->local.ip) : 0U;

        if (!net_ipv4_tx(state, io, s->net_ns, src_be, dst_be, s->protocol, s->ttl, data, len)) {
            return MICROS_VFS_RESULT_NET_UNREACH;
        }
        *sent_out = len;
        return MICROS_VFS_RESULT_OK;
    }
    if (s->domain == MICROS_VFS_AF_INET6) {
        if (dst == NULL || dst->family != MICROS_VFS_AF_INET6) {
            return dst == NULL ? MICROS_VFS_RESULT_DEST_ADDR_REQ : MICROS_VFS_RESULT_AF_NO_SUPPORT;
        }
        uint32_t eff_mtu_v6 = MICROS_NET_MTU_DEFAULT;

        if (!net_ipv6_is_local(state, s->net_ns, dst->ip)) {
            uint8_t vslot = 0U;

            if (net_veth_find_v6_egress(state, s->net_ns, dst->ip, &vslot)) {
                if (state->veth[vslot].mtu != 0U) {
                    eff_mtu_v6 = state->veth[vslot].mtu;
                }
            } else if (s->net_ns == 0U && net_wg_is_v6_routed(state, dst->ip)) {
                eff_mtu_v6 = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
            } else if (s->net_ns == 0U && state->cfg.mtu != 0U) {
                eff_mtu_v6 = state->cfg.mtu;
            }
        }

        if (len > eff_mtu_v6 - 40U) {
            return MICROS_VFS_RESULT_MSG_SIZE;
        }
        uint8_t src_v6[16];

        if (s->bound && !net_ipv6_is_zero(s->local.ip)) {
            net_copy(src_v6, s->local.ip, 16U);
        } else {
            net_ipv6_select_src(state, s->net_ns, dst->ip, src_v6);
        }
        /* RFC 3542: kernel/stack fills ICMPv6 checksum at offset 2 automatically. */
        if (s->protocol == MICROS_VFS_IPPROTO_ICMPV6 && len >= 4U) {
            net_copy(state->l4_tx_buf, data, len);
            state->l4_tx_buf[2] = 0U;
            state->l4_tx_buf[3] = 0U;
            uint16_t ck = net_ipv6_l4_checksum(
                src_v6, dst->ip, MICROS_VFS_IPPROTO_ICMPV6, state->l4_tx_buf, len
            );
            net_wr16(&state->l4_tx_buf[2], ck);
            if (!net_ipv6_tx(state, io, s->net_ns, src_v6, dst->ip, s->protocol, s->ttl, state->l4_tx_buf, len)) {
                return MICROS_VFS_RESULT_NET_UNREACH;
            }
        } else {
            if (!net_ipv6_tx(state, io, s->net_ns, src_v6, dst->ip, s->protocol, s->ttl, data, len)) {
                return MICROS_VFS_RESULT_NET_UNREACH;
            }
        }
        *sent_out = len;
        return MICROS_VFS_RESULT_OK;
    }
    return MICROS_VFS_RESULT_AF_NO_SUPPORT;
}
