#include "servers/net/net_internal.h"

static bool ipv6_on_link(const struct micros_net_state *state, const uint8_t dst[16])
{
    if (net_ipv6_is_linklocal(dst) || net_ipv6_is_multicast(dst)) {
        return true;
    }
    if (!net_ipv6_is_zero(state->cfg.ipv6_global) && state->cfg.ipv6_prefix_len == 64U) {
        return net_eq(dst, state->cfg.ipv6_global, 8U);
    }
    return true;
}

static bool ipv6_is_our_solicited_mcast(
    const struct micros_net_state *state,
    const uint8_t dst[16]
)
{
    static const uint8_t all_nodes[16] = {
        0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    };
    static const uint8_t sn_prefix[13] = {
        0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xff,
    };

    if (net_eq(dst, all_nodes, 16U)) {
        return true;
    }
    if (net_eq(dst, sn_prefix, 13U)) {
        if (net_eq(&dst[13], &state->cfg.ipv6_ll[13], 3U)) {
            return true;
        }
        if (
            !net_ipv6_is_zero(state->cfg.ipv6_global)
            && net_eq(&dst[13], &state->cfg.ipv6_global[13], 3U)
        ) {
            return true;
        }
    }
    return false;
}

static void ipv6_handle_icmpv6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t src[16],
    const uint8_t dst[16],
    const uint8_t *icmp,
    size_t len
)
{
    if (len < 4U) {
        return;
    }
    if (net_ipv6_l4_checksum(src, dst, MICROS_VFS_IPPROTO_ICMPV6, icmp, len) != 0U) {
        return;
    }
    uint8_t type = icmp[0];

    if (
        type == NET_ICMPV6_NEIGHBOR_SOL
        || type == NET_ICMPV6_NEIGHBOR_ADV
        || type == NET_ICMPV6_ROUTER_ADV
    ) {
        if (ns == 0U && rx_iface == MICROS_NET_IFACE_ETH0 && !state->wg.delivering) {
            net_ndp_rx(state, io, src, dst, icmp, len);
        }
        return;
    }
    if (type == NET_ICMPV6_ECHO_REQUEST && icmp[1] == 0U && len >= 8U) {
        uint8_t reply_src[16];

        if (len > MICROS_NET_MTU_DEFAULT - 40U) {
            return;
        }
        if (net_ipv6_is_local(state, ns, dst)) {
            net_copy(reply_src, dst, 16U);
        } else {
            net_ipv6_select_src(state, ns, src, reply_src);
        }
        net_copy(state->l4_tx_buf, icmp, len);
        state->l4_tx_buf[0] = NET_ICMPV6_ECHO_REPLY;
        state->l4_tx_buf[1] = 0U;
        state->l4_tx_buf[2] = 0U;
        state->l4_tx_buf[3] = 0U;
        uint16_t ck = net_ipv6_l4_checksum(
            reply_src, src, MICROS_VFS_IPPROTO_ICMPV6, state->l4_tx_buf, len
        );
        net_wr16(&state->l4_tx_buf[2], ck);
        (void)net_ipv6_tx(
            state, io, ns, reply_src, src, MICROS_VFS_IPPROTO_ICMPV6, 64U, state->l4_tx_buf, len
        );
    }
}

void net_ipv6_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
)
{
    if (len < 40U || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        ++state->stats_rx_drops;
        return;
    }
    uint8_t ver = (uint8_t)(pkt[0] >> 4);
    uint16_t payload_len = net_rd16(&pkt[4]);
    uint8_t next_hdr = pkt[6];

    if (ver != 6U || (size_t)payload_len > len - 40U) {
        ++state->stats_rx_drops;
        return;
    }
    const uint8_t *src = &pkt[8];
    const uint8_t *dst = &pkt[24];

    if (!net_fw_check_v6(state, io, ns, MICROS_NET_FW_DIR_IN, rx_iface, pkt, 40U + (size_t)payload_len)) {
        return;
    }
    if (!net_ipv6_is_local(state, ns, dst)
        && !(ns == 0U && rx_iface == MICROS_NET_IFACE_ETH0 && ipv6_is_our_solicited_mcast(state, dst))) {
        if (state->netns[ns].ipv6_forward && rx_iface != MICROS_NET_IFACE_LO) {
            (void)net_ipv6_forward(state, io, ns, rx_iface, pkt, 40U + (size_t)payload_len);
        }
        return;
    }
    const uint8_t *payload = pkt + 40;

    net_raw_rx_v6(state, ns, src, dst, next_hdr, payload, payload_len);

    switch (next_hdr) {
    case MICROS_VFS_IPPROTO_ICMPV6:
        ipv6_handle_icmpv6(state, io, ns, rx_iface, src, dst, payload, payload_len);
        break;
    case MICROS_VFS_IPPROTO_UDP:
        net_udp_rx_v6(state, io, ns, src, dst, payload, payload_len);
        break;
    case MICROS_VFS_IPPROTO_TCP:
        net_tcp_rx_v6(state, io, ns, src, dst, payload, payload_len);
        break;
    default:
        break;
    }
}

bool net_ipv6_tx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    uint8_t next_hdr,
    uint8_t hop_limit,
    const uint8_t *payload,
    size_t payload_len
)
{
    size_t total_len = 40U + payload_len;
    uint8_t eff_src[16];
    const uint8_t *next_hop;

    if (total_len > MICROS_NET_MTU_DEFAULT || (payload_len > 0U && payload == NULL)
        || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return false;
    }
    if (src == NULL || net_ipv6_is_zero(src)) {
        net_ipv6_select_src(state, ns, dst, eff_src);
    } else {
        net_copy(eff_src, src, 16U);
    }
    if (hop_limit == 0U) {
        hop_limit = 64U;
    }
    uint8_t *hdr = state->ip_tx_buf;

    hdr[0] = 0x60U;
    hdr[1] = 0U;
    hdr[2] = 0U;
    hdr[3] = 0U;
    net_wr16(&hdr[4], (uint16_t)payload_len);
    hdr[6] = next_hdr;
    hdr[7] = hop_limit;
    net_copy(&hdr[8], eff_src, 16U);
    net_copy(&hdr[24], dst, 16U);
    if (payload_len > 0U) {
        net_copy(&hdr[40], payload, payload_len);
    }

    if (net_ipv6_is_local(state, ns, dst)) {
        if (!net_fw_check_v6(state, io, ns, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_LO, hdr, total_len)) {
            return false;
        }
        net_vqueue_deliver(state, io, ns, MICROS_NET_IFACE_LO, true, hdr, total_len);
        return true;
    }
    uint8_t nh_buf[16];
    uint8_t rt_iface = MICROS_NET_IFACE_ANY;

    if (net_route6_lookup(state, ns, dst, nh_buf, &rt_iface)) {
        if (rt_iface == MICROS_NET_IFACE_LO) {
            if (!net_fw_check_v6(state, io, ns, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_LO, hdr, total_len)) {
                return false;
            }
            net_vqueue_deliver(state, io, ns, MICROS_NET_IFACE_LO, true, hdr, total_len);
            return true;
        }
        if (MICROS_NET_IFACE_IS_VETH(rt_iface)) {
            uint8_t vslot = MICROS_NET_IFACE_VETH_SLOT(rt_iface);
            uint32_t vmtu = state->veth[vslot].mtu != 0U ? state->veth[vslot].mtu : MICROS_NET_MTU_DEFAULT;

            if (total_len > vmtu) {
                return false;
            }
            if (!net_fw_check_v6(state, io, ns, MICROS_NET_FW_DIR_OUT, rt_iface, hdr, total_len)) {
                return false;
            }
            return net_veth_tx_packet(state, io, vslot, hdr, total_len, true);
        }
        if (MICROS_NET_IFACE_IS_BRIDGE(rt_iface)) {
            uint8_t bslot = MICROS_NET_IFACE_BRIDGE_SLOT(rt_iface);
            uint32_t bmtu = state->bridges[bslot].mtu != 0U ? state->bridges[bslot].mtu : MICROS_NET_MTU_DEFAULT;

            if (total_len > bmtu) {
                return false;
            }
            if (!net_fw_check_v6(state, io, ns, MICROS_NET_FW_DIR_OUT, rt_iface, hdr, total_len)) {
                return false;
            }
            return net_bridge_tx_packet(state, io, bslot, hdr, total_len, true);
        }
        if (rt_iface == MICROS_NET_IFACE_WG0 && ns == 0U) {
            uint32_t wg_mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;

            if (total_len > wg_mtu) {
                return false;
            }
            if (!net_fw_check_v6(state, io, 0U, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_WG0, hdr, total_len)) {
                return false;
            }
            return net_wg_tx_packet(state, io, hdr, total_len, true);
        }
        if (rt_iface == MICROS_NET_IFACE_ETH0 && ns == 0U) {
            if (!state->cfg.link_up) {
                return false;
            }
            uint32_t mtu = state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT;

            if (total_len > mtu) {
                return false;
            }
            if (!net_fw_check_v6(state, io, 0U, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_ETH0, hdr, total_len)) {
                return false;
            }
            next_hop = !net_eq(nh_buf, dst, 16U)
                ? nh_buf
                : (ipv6_on_link(state, dst)
                    ? dst
                    : (!net_ipv6_is_zero(state->cfg.gateway_v6) ? state->cfg.gateway_v6 : dst));
            return net_ndp_send_or_queue(state, io, next_hop, hdr, total_len);
        }
    }
    if (ns != 0U || !state->cfg.link_up) {
        return false;
    }
    uint32_t mtu = state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT;

    if (total_len > mtu) {
        return false;
    }
    if (!net_fw_check_v6(state, io, 0U, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_ETH0, hdr, total_len)) {
        return false;
    }
    next_hop = ipv6_on_link(state, dst)
        ? dst
        : (!net_ipv6_is_zero(state->cfg.gateway_v6) ? state->cfg.gateway_v6 : dst);
    return net_ndp_send_or_queue(state, io, next_hop, hdr, total_len);
}
