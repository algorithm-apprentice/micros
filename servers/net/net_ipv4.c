#include "servers/net/net_internal.h"

static bool ipv4_on_link(const struct micros_net_state *state, uint32_t dst_be)
{
    if (state->cfg.ipv4_be == 0U || state->cfg.netmask_be == 0U) {
        return true;
    }
    return (dst_be & state->cfg.netmask_be) == (state->cfg.ipv4_be & state->cfg.netmask_be);
}

static void ipv4_handle_icmp(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint32_t dst_be,
    const uint8_t *icmp,
    size_t len
)
{
    if (len < 8U) {
        return;
    }
    if (net_ipv4_checksum(icmp, len) != 0U) {
        return;
    }
    uint8_t type = icmp[0];
    uint8_t code = icmp[1];

    if (type == NET_ICMP_ECHO_REQUEST && code == 0U) {
        if (len > MICROS_NET_MTU_DEFAULT - 20U) {
            return;
        }
        uint32_t reply_src = net_ipv4_is_local(state, ns, dst_be)
            ? dst_be : net_ipv4_select_src(state, ns, src_be);

        net_copy(state->l4_tx_buf, icmp, len);
        state->l4_tx_buf[0] = NET_ICMP_ECHO_REPLY;
        state->l4_tx_buf[1] = 0U;
        state->l4_tx_buf[2] = 0U;
        state->l4_tx_buf[3] = 0U;
        uint16_t ck = net_ipv4_checksum(state->l4_tx_buf, len);
        net_wr16(&state->l4_tx_buf[2], ck);
        (void)net_ipv4_tx(
            state, io, ns, reply_src, src_be, MICROS_VFS_IPPROTO_ICMP, 64U, state->l4_tx_buf, len
        );
    }
}

void net_ipv4_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
)
{
    if (len < 20U || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        ++state->stats_rx_drops;
        return;
    }
    uint8_t ver = (uint8_t)(pkt[0] >> 4);
    size_t ihl = (size_t)(pkt[0] & 0x0fU) * 4U;
    uint16_t total_len = net_rd16(&pkt[2]);
    uint16_t frag = net_rd16(&pkt[6]);

    if (ver != 4U || ihl < 20U || ihl > len || total_len < ihl || total_len > len) {
        ++state->stats_rx_drops;
        return;
    }
    /* Reject fragmented IPv4 packets (MF=0x2000 or non-zero fragment offset). */
    if ((frag & UINT16_C(0x3fff)) != 0U) {
        ++state->stats_rx_drops;
        return;
    }
    if (net_ipv4_checksum(pkt, ihl) != 0U) {
        ++state->stats_rx_drops;
        return;
    }
    uint8_t proto = pkt[9];
    uint32_t src_be = net_ipv4_from_bytes(&pkt[12]);
    uint32_t dst_be = net_ipv4_from_bytes(&pkt[16]);

    if (!net_fw_check_v4(state, io, ns, MICROS_NET_FW_DIR_IN, rx_iface, pkt, (size_t)total_len)) {
        return;
    }
    if (ns == 0U && net_nat_prerouting_v4(state, io, rx_iface, pkt, (size_t)total_len)) {
        return;
    }

    bool is_bcast = (ns == 0U && rx_iface == MICROS_NET_IFACE_ETH0)
        && ((dst_be == UINT32_C(0xffffffff))
            || (state->cfg.netmask_be != 0U
                && (dst_be | state->cfg.netmask_be) == UINT32_C(0xffffffff)
                && ipv4_on_link(state, dst_be)));

    if (!net_ipv4_is_local(state, ns, dst_be) && !is_bcast) {
        /* Allow DHCP replies only on host eth0 while DHCP client is actively negotiating a lease. */
        if (
            ns == 0U
            && rx_iface == MICROS_NET_IFACE_ETH0
            && (state->dhcp.phase == MICROS_DHCP_SELECTING
                || state->dhcp.phase == MICROS_DHCP_REQUESTING)
            && proto == MICROS_VFS_IPPROTO_UDP
        ) {
            /* Fall through to local UDP/DHCP delivery. */
        } else {
            if (state->netns[ns].ip_forward && rx_iface != MICROS_NET_IFACE_LO) {
                (void)net_nat_forward_v4(state, io, ns, rx_iface, pkt, (size_t)total_len);
            }
            return;
        }
    }

    const uint8_t *payload = pkt + ihl;
    size_t payload_len = (size_t)total_len - ihl;

    /* Deliver copy to matching raw IPv4 sockets (with full IPv4 header, POSIX/BSD convention). */
    net_raw_rx_v4(state, ns, src_be, proto, pkt, (size_t)total_len);

    switch (proto) {
    case MICROS_VFS_IPPROTO_ICMP:
        ipv4_handle_icmp(state, io, ns, src_be, dst_be, payload, payload_len);
        break;
    case MICROS_VFS_IPPROTO_UDP:
        net_udp_rx_v4(state, io, ns, src_be, dst_be, payload, payload_len);
        break;
    case MICROS_VFS_IPPROTO_TCP:
        net_tcp_rx_v4(state, io, ns, src_be, dst_be, payload, payload_len);
        break;
    default:
        break;
    }
}

bool net_ipv4_tx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint32_t dst_be,
    uint8_t proto,
    uint8_t ttl,
    const uint8_t *payload,
    size_t payload_len
)
{
    size_t total_len = 20U + payload_len;

    if (total_len > MICROS_NET_MTU_DEFAULT || (payload_len > 0U && payload == NULL)
        || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return false;
    }
    if (src_be == 0U) {
        src_be = net_ipv4_select_src(state, ns, dst_be);
    }
    if (ttl == 0U) {
        ttl = 64U;
    }
    uint8_t *hdr = state->ip_tx_buf;

    hdr[0] = 0x45U;
    hdr[1] = 0U;
    net_wr16(&hdr[2], (uint16_t)total_len);
    net_wr16(&hdr[4], ++state->ipv4_id_seq);
    net_wr16(&hdr[6], UINT16_C(0x4000)); /* DF */
    hdr[8] = ttl;
    hdr[9] = proto;
    hdr[10] = 0U;
    hdr[11] = 0U;
    net_ipv4_to_bytes(src_be, &hdr[12]);
    net_ipv4_to_bytes(dst_be, &hdr[16]);
    uint16_t ck = net_ipv4_checksum(hdr, 20U);
    net_wr16(&hdr[10], ck);
    if (payload_len > 0U) {
        net_copy(&hdr[20], payload, payload_len);
    }

    if (net_ipv4_is_local(state, ns, dst_be)) {
        if (!net_fw_check_v4(state, io, ns, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_LO, hdr, total_len)) {
            return false;
        }
        net_vqueue_deliver(state, io, ns, MICROS_NET_IFACE_LO, false, hdr, total_len);
        return true;
    }
    uint32_t nh = 0U;
    uint8_t rt_iface = MICROS_NET_IFACE_ANY;

    if (!net_route_lookup_v4(state, ns, dst_be, &nh, &rt_iface)) {
        return false;
    }
    if (rt_iface == MICROS_NET_IFACE_ETH0) {
        uint32_t mtu = state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT;

        if (total_len > mtu) {
            return false;
        }
    } else if (rt_iface == MICROS_NET_IFACE_WG0) {
        uint32_t mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;

        if (total_len > mtu) {
            return false;
        }
    } else if (MICROS_NET_IFACE_IS_VETH(rt_iface)) {
        uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(rt_iface);
        uint32_t mtu = state->veth[vs].mtu != 0U ? state->veth[vs].mtu : MICROS_NET_MTU_DEFAULT;

        if (total_len > mtu) {
            return false;
        }
    } else if (MICROS_NET_IFACE_IS_BRIDGE(rt_iface)) {
        uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(rt_iface);
        uint32_t mtu = state->bridges[bs].mtu != 0U ? state->bridges[bs].mtu : MICROS_NET_MTU_DEFAULT;

        if (total_len > mtu) {
            return false;
        }
    }
    if (!net_fw_check_v4(state, io, ns, MICROS_NET_FW_DIR_OUT, rt_iface, hdr, total_len)) {
        return false;
    }
    if (rt_iface == MICROS_NET_IFACE_LO) {
        net_vqueue_deliver(state, io, ns, MICROS_NET_IFACE_LO, false, hdr, total_len);
        return true;
    }
    if (MICROS_NET_IFACE_IS_VETH(rt_iface)) {
        return net_veth_tx_packet(state, io, MICROS_NET_IFACE_VETH_SLOT(rt_iface), hdr, total_len, false);
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(rt_iface)) {
        return net_bridge_tx_packet(state, io, MICROS_NET_IFACE_BRIDGE_SLOT(rt_iface), hdr, total_len, false);
    }
    if (rt_iface == MICROS_NET_IFACE_WG0) {
        return net_wg_tx_packet(state, io, hdr, total_len, false);
    }
    return net_arp_send_or_queue(state, io, nh, hdr, total_len);
}

bool net_ipv4_tx_raw_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t *raw_ip_pkt,
    size_t len
)
{
    if (raw_ip_pkt == NULL || len < 20U || len > MICROS_NET_MTU_DEFAULT
        || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return false;
    }
    uint8_t ver = (uint8_t)(raw_ip_pkt[0] >> 4);
    size_t ihl = (size_t)(raw_ip_pkt[0] & 0x0fU) * 4U;

    if (ver != 4U || ihl < 20U || ihl > len) {
        return false;
    }
    net_copy(state->ip_tx_buf, raw_ip_pkt, len);
    net_wr16(&state->ip_tx_buf[2], (uint16_t)len);
    if (net_rd16(&state->ip_tx_buf[4]) == 0U) {
        net_wr16(&state->ip_tx_buf[4], ++state->ipv4_id_seq);
    }
    uint32_t dst_be = net_ipv4_from_bytes(&state->ip_tx_buf[16]);

    if (net_ipv4_from_bytes(&state->ip_tx_buf[12]) == 0U) {
        net_ipv4_to_bytes(net_ipv4_select_src(state, ns, dst_be), &state->ip_tx_buf[12]);
    }
    state->ip_tx_buf[10] = 0U;
    state->ip_tx_buf[11] = 0U;
    uint16_t ck = net_ipv4_checksum(state->ip_tx_buf, ihl);
    net_wr16(&state->ip_tx_buf[10], ck);

    if (net_ipv4_is_local(state, ns, dst_be)) {
        if (!net_fw_check_v4(state, io, ns, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_LO, state->ip_tx_buf, len)) {
            return false;
        }
        net_vqueue_deliver(state, io, ns, MICROS_NET_IFACE_LO, false, state->ip_tx_buf, len);
        return true;
    }
    uint32_t nh = 0U;
    uint8_t rt_iface = MICROS_NET_IFACE_ANY;

    if (!net_route_lookup_v4(state, ns, dst_be, &nh, &rt_iface)) {
        return false;
    }
    if (rt_iface == MICROS_NET_IFACE_ETH0) {
        uint32_t mtu = state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT;

        if (len > mtu) {
            return false;
        }
    } else if (rt_iface == MICROS_NET_IFACE_WG0) {
        uint32_t mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;

        if (len > mtu) {
            return false;
        }
    } else if (MICROS_NET_IFACE_IS_VETH(rt_iface)) {
        uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(rt_iface);
        uint32_t mtu = state->veth[vs].mtu != 0U ? state->veth[vs].mtu : MICROS_NET_MTU_DEFAULT;

        if (len > mtu) {
            return false;
        }
    } else if (MICROS_NET_IFACE_IS_BRIDGE(rt_iface)) {
        uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(rt_iface);
        uint32_t mtu = state->bridges[bs].mtu != 0U ? state->bridges[bs].mtu : MICROS_NET_MTU_DEFAULT;

        if (len > mtu) {
            return false;
        }
    }
    if (!net_fw_check_v4(state, io, ns, MICROS_NET_FW_DIR_OUT, rt_iface, state->ip_tx_buf, len)) {
        return false;
    }
    if (rt_iface == MICROS_NET_IFACE_LO) {
        net_vqueue_deliver(state, io, ns, MICROS_NET_IFACE_LO, false, state->ip_tx_buf, len);
        return true;
    }
    if (MICROS_NET_IFACE_IS_VETH(rt_iface)) {
        return net_veth_tx_packet(state, io, MICROS_NET_IFACE_VETH_SLOT(rt_iface), state->ip_tx_buf, len, false);
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(rt_iface)) {
        return net_bridge_tx_packet(state, io, MICROS_NET_IFACE_BRIDGE_SLOT(rt_iface), state->ip_tx_buf, len, false);
    }
    if (rt_iface == MICROS_NET_IFACE_WG0) {
        return net_wg_tx_packet(state, io, state->ip_tx_buf, len, false);
    }
    return net_arp_send_or_queue(state, io, nh, state->ip_tx_buf, len);
}
