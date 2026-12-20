#include "servers/net/net_internal.h"

static const uint8_t k_eth_broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

bool net_eth_send(
    struct net_state *state,
    const struct net_io *io,
    const uint8_t dst_mac[6],
    uint16_t ethertype,
    const uint8_t *payload,
    size_t payload_len
)
{
    uint32_t mtu = (state != NULL && state->cfg.mtu != 0U)
        ? state->cfg.mtu : NET_MTU_DEFAULT;

    if (
        state == NULL
        || !state->cfg.link_up
        || io == NULL
        || io->tx_frame == NULL
        || payload == NULL
        || payload_len > mtu
    ) {
        return false;
    }
    net_copy(&state->tx_frame_buf[0], dst_mac, 6U);
    net_copy(&state->tx_frame_buf[6], state->cfg.mac, 6U);
    net_wr16(&state->tx_frame_buf[12], ethertype);
    net_copy(&state->tx_frame_buf[14], payload, payload_len);
    size_t frame_len = NET_ETH_HEADER_SIZE + payload_len;

    if (frame_len < 60U) {
        net_zero(&state->tx_frame_buf[frame_len], 60U - frame_len);
        frame_len = 60U;
    }
    if (io->tx_frame(io->context, state->tx_frame_buf, frame_len)) {
        ++state->stats_tx_frames;
        state->stats_tx_bytes += (uint64_t)frame_len;
        return true;
    }
    return false;
}

static bool arp_lookup(
    const struct net_state *state,
    uint32_t ip_be,
    uint64_t now_ms,
    uint8_t mac_out[6]
)
{
    for (size_t i = 0; i < NET_ARP_CAPACITY; ++i) {
        const struct net_arp_entry *e = &state->arp[i];

        if (e->valid && e->ipv4_be == ip_be && (e->permanent || now_ms < e->expire_ms)) {
            net_copy(mac_out, e->mac, 6U);
            return true;
        }
    }
    return false;
}

static void arp_send_packet(
    struct net_state *state,
    const struct net_io *io,
    uint16_t opcode,
    const uint8_t target_mac[6],
    uint32_t target_ip_be,
    const uint8_t eth_dst[6]
)
{
    uint8_t pkt[28];

    net_wr16(&pkt[0], 1U);                 /* HTYPE = Ethernet */
    net_wr16(&pkt[2], NET_ETHERTYPE_IPV4); /* PTYPE = IPv4 */
    pkt[4] = 6U;                           /* HLEN */
    pkt[5] = 4U;                           /* PLEN */
    net_wr16(&pkt[6], opcode);
    net_copy(&pkt[8], state->cfg.mac, 6U);
    net_ipv4_to_bytes(state->cfg.ipv4_be, &pkt[14]);
    net_copy(&pkt[18], target_mac, 6U);
    net_ipv4_to_bytes(target_ip_be, &pkt[24]);
    (void)net_eth_send(state, io, eth_dst, NET_ETHERTYPE_ARP, pkt, sizeof(pkt));
}

void net_arp_update(
    struct net_state *state,
    const struct net_io *io,
    uint32_t ip_be,
    const uint8_t mac[6]
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
    size_t slot = NET_ARP_CAPACITY;

    if (ip_be == 0U || (mac[0] & 1U) != 0U) {
        return;
    }
    for (size_t i = 0; i < NET_ARP_CAPACITY; ++i) {
        if (state->arp[i].valid && state->arp[i].ipv4_be == ip_be) {
            if (state->arp[i].permanent) {
                /* Static administrator ARP entry cannot be overwritten by network ARP frames. */
                return;
            }
            slot = i;
            break;
        }
        if (!state->arp[i].valid && slot == NET_ARP_CAPACITY) {
            slot = i;
        }
    }
    if (slot == NET_ARP_CAPACITY) {
        for (size_t i = 0; i < NET_ARP_CAPACITY; ++i) {
            if (state->arp[i].permanent) {
                continue;
            }
            if (slot == NET_ARP_CAPACITY || state->arp[i].expire_ms < state->arp[slot].expire_ms) {
                slot = i;
            }
        }
        if (slot == NET_ARP_CAPACITY) {
            return;
        }
    }
    state->arp[slot].valid = true;
    state->arp[slot].permanent = false;
    state->arp[slot].ipv4_be = ip_be;
    net_copy(state->arp[slot].mac, mac, 6U);
    state->arp[slot].expire_ms = now_ms + NET_ARP_TTL_MS;

    /* Flush any pending IPv4 packets awaiting this next-hop MAC. */
    for (size_t i = 0; i < NET_PENDING_TX_CAPACITY; ++i) {
        struct net_pending_tx *p = &state->pending_tx[i];

        if (p->in_use && !p->is_ipv6 && p->next_hop_v4_be == ip_be) {
            p->in_use = false;
            (void)net_eth_send(state, io, mac, p->ethertype, p->payload, p->payload_len);
        }
    }
}

void net_arp_refresh(
    struct net_state *state,
    const struct net_io *io,
    uint32_t ip_be,
    const uint8_t mac[6]
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;

    if (ip_be == 0U || (mac[0] & 1U) != 0U) {
        return;
    }
    for (size_t i = 0; i < NET_ARP_CAPACITY; ++i) {
        struct net_arp_entry *e = &state->arp[i];

        if (e->valid && !e->permanent && e->ipv4_be == ip_be && now_ms < e->expire_ms
            && net_eq(e->mac, mac, 6U)) {
            e->expire_ms = now_ms + NET_ARP_TTL_MS;
            return;
        }
    }
}

void net_arp_rx(
    struct net_state *state,
    const struct net_io *io,
    const uint8_t *pkt,
    size_t len
)
{
    if (len < 28U) {
        return;
    }
    uint16_t htype = net_rd16(&pkt[0]);
    uint16_t ptype = net_rd16(&pkt[2]);
    uint8_t hlen = pkt[4];
    uint8_t plen = pkt[5];
    uint16_t op = net_rd16(&pkt[6]);

    if (htype != 1U || ptype != NET_ETHERTYPE_IPV4 || hlen != 6U || plen != 4U) {
        return;
    }
    const uint8_t *sha = &pkt[8];
    uint32_t spa = net_ipv4_from_bytes(&pkt[14]);
    uint32_t tpa = net_ipv4_from_bytes(&pkt[24]);

    if (spa != 0U) {
        net_arp_update(state, io, spa, sha);
    }
    if (op == 1U && state->cfg.ipv4_be != 0U && tpa == state->cfg.ipv4_be) {
        arp_send_packet(state, io, 2U, sha, spa, sha);
    }
}

bool net_arp_send_or_queue(
    struct net_state *state,
    const struct net_io *io,
    uint32_t next_hop_be,
    const uint8_t *ipv4_pkt,
    size_t len
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
    uint8_t dst_mac[6];

    if (len > NET_MTU_DEFAULT) {
        return false;
    }
    if (next_hop_be == UINT32_C(0xffffffff)) {
        return net_eth_send(state, io, k_eth_broadcast, NET_ETHERTYPE_IPV4, ipv4_pkt, len);
    }
    if (arp_lookup(state, next_hop_be, now_ms, dst_mac)) {
        return net_eth_send(state, io, dst_mac, NET_ETHERTYPE_IPV4, ipv4_pkt, len);
    }
    /* Queue packet and emit ARP request. */
    size_t slot = NET_PENDING_TX_CAPACITY;

    for (size_t i = 0; i < NET_PENDING_TX_CAPACITY; ++i) {
        if (!state->pending_tx[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot == NET_PENDING_TX_CAPACITY) {
        slot = 0U;
    }
    state->pending_tx[slot].in_use = true;
    state->pending_tx[slot].is_ipv6 = false;
    state->pending_tx[slot].next_hop_v4_be = next_hop_be;
    state->pending_tx[slot].ethertype = NET_ETHERTYPE_IPV4;
    state->pending_tx[slot].payload_len = (uint16_t)len;
    state->pending_tx[slot].expire_ms = now_ms + NET_PENDING_TTL_MS;
    net_copy(state->pending_tx[slot].payload, ipv4_pkt, len);

    {
        uint8_t zero_mac[6] = {0, 0, 0, 0, 0, 0};

        arp_send_packet(state, io, 1U, zero_mac, next_hop_be, k_eth_broadcast);
    }
    return true;
}

static bool ndp_lookup(
    const struct net_state *state,
    const uint8_t ip[16],
    uint64_t now_ms,
    uint8_t mac_out[6]
)
{
    for (size_t i = 0; i < NET_NDP_CAPACITY; ++i) {
        const struct net_ndp_entry *e = &state->ndp[i];

        if (e->valid && net_eq(e->ipv6, ip, 16U) && now_ms < e->expire_ms) {
            net_copy(mac_out, e->mac, 6U);
            return true;
        }
    }
    return false;
}

void net_ndp_update(
    struct net_state *state,
    const struct net_io *io,
    const uint8_t ip[16],
    const uint8_t mac[6]
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
    size_t slot = NET_NDP_CAPACITY;

    if (net_ipv6_is_zero(ip) || (mac[0] & 1U) != 0U) {
        return;
    }
    for (size_t i = 0; i < NET_NDP_CAPACITY; ++i) {
        if (state->ndp[i].valid && net_eq(state->ndp[i].ipv6, ip, 16U)) {
            slot = i;
            break;
        }
        if (!state->ndp[i].valid && slot == NET_NDP_CAPACITY) {
            slot = i;
        }
    }
    if (slot == NET_NDP_CAPACITY) {
        slot = 0U;
        for (size_t i = 1; i < NET_NDP_CAPACITY; ++i) {
            if (state->ndp[i].expire_ms < state->ndp[slot].expire_ms) {
                slot = i;
            }
        }
    }
    state->ndp[slot].valid = true;
    net_copy(state->ndp[slot].ipv6, ip, 16U);
    net_copy(state->ndp[slot].mac, mac, 6U);
    state->ndp[slot].expire_ms = now_ms + NET_ARP_TTL_MS;

    for (size_t i = 0; i < NET_PENDING_TX_CAPACITY; ++i) {
        struct net_pending_tx *p = &state->pending_tx[i];

        if (p->in_use && p->is_ipv6 && net_eq(p->next_hop_v6, ip, 16U)) {
            p->in_use = false;
            (void)net_eth_send(state, io, mac, p->ethertype, p->payload, p->payload_len);
        }
    }
}

static void ndp_send_ns(
    struct net_state *state,
    const struct net_io *io,
    const uint8_t target[16]
)
{
    uint8_t dst_ip[16] = {
        0xff, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x01, 0xff, target[13], target[14], target[15],
    };
    uint8_t src_ip[16];
    uint8_t icmp[32];

    net_ipv6_select_src(state, 0U, target, src_ip);
    net_zero(icmp, sizeof(icmp));
    icmp[0] = NET_ICMPV6_NEIGHBOR_SOL;
    icmp[1] = 0U;
    net_copy(&icmp[8], target, 16U);
    /* Source Link-Layer Address option (type 1, length 1 = 8 bytes) */
    icmp[24] = 1U;
    icmp[25] = 1U;
    net_copy(&icmp[26], state->cfg.mac, 6U);
    uint16_t ck = net_ipv6_l4_checksum(src_ip, dst_ip, VFS_IPPROTO_ICMPV6, icmp, sizeof(icmp));
    net_wr16(&icmp[2], ck);
    (void)net_ipv6_tx(state, io, 0U, src_ip, dst_ip, VFS_IPPROTO_ICMPV6, 255U, icmp, sizeof(icmp));
}

void net_ndp_rx(
    struct net_state *state,
    const struct net_io *io,
    const uint8_t src_ip[16],
    const uint8_t dst_ip[16],
    const uint8_t *icmp,
    size_t len
)
{
    (void)dst_ip;
    if (len < 16U) {
        return;
    }
    uint8_t type = icmp[0];

    if (type == NET_ICMPV6_NEIGHBOR_SOL && len >= 24U) {
        const uint8_t *target = &icmp[8];
        const uint8_t *opt = icmp + 24;
        size_t opt_rem = len - 24U;

        while (opt_rem >= 8U) {
            uint8_t otype = opt[0];
            size_t olen = (size_t)opt[1] * 8U;

            if (olen == 0U || olen > opt_rem) {
                break;
            }
            if (otype == 1U && olen >= 8U && !net_ipv6_is_zero(src_ip)) {
                net_ndp_update(state, io, src_ip, &opt[2]);
            }
            opt += olen;
            opt_rem -= olen;
        }
        if (net_ipv6_is_local(state, 0U, target)) {
            uint8_t na[32];
            uint8_t reply_dst[16];

            if (net_ipv6_is_zero(src_ip)) {
                static const uint8_t all_nodes[16] = {
                    0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
                };
                net_copy(reply_dst, all_nodes, 16U);
            } else {
                net_copy(reply_dst, src_ip, 16U);
            }
            net_zero(na, sizeof(na));
            na[0] = NET_ICMPV6_NEIGHBOR_ADV;
            na[1] = 0U;
            /* Solicited (0x40) | Override (0x20) when replying to unicast */
            na[4] = net_ipv6_is_zero(src_ip) ? 0x20U : 0x60U;
            net_copy(&na[8], target, 16U);
            na[24] = 2U; /* Target Link-Layer Address option */
            na[25] = 1U;
            net_copy(&na[26], state->cfg.mac, 6U);
            uint16_t ck = net_ipv6_l4_checksum(
                target, reply_dst, VFS_IPPROTO_ICMPV6, na, sizeof(na)
            );
            net_wr16(&na[2], ck);
            (void)net_ipv6_tx(
                state, io, 0U, target, reply_dst, VFS_IPPROTO_ICMPV6, 255U, na, sizeof(na)
            );
        }
    } else if (type == NET_ICMPV6_NEIGHBOR_ADV && len >= 24U) {
        const uint8_t *target = &icmp[8];
        const uint8_t *opt = icmp + 24;
        size_t opt_rem = len - 24U;

        while (opt_rem >= 8U) {
            uint8_t otype = opt[0];
            size_t olen = (size_t)opt[1] * 8U;

            if (olen == 0U || olen > opt_rem) {
                break;
            }
            if (otype == 2U && olen >= 8U) {
                net_ndp_update(state, io, target, &opt[2]);
            }
            opt += olen;
            opt_rem -= olen;
        }
    } else if (type == NET_ICMPV6_ROUTER_ADV && len >= 16U) {
        const uint8_t *opt = icmp + 16;
        size_t opt_rem = len - 16U;

        if (net_ipv6_is_linklocal(src_ip)) {
            net_copy(state->cfg.gateway_v6, src_ip, 16U);
        }
        while (opt_rem >= 8U) {
            uint8_t otype = opt[0];
            size_t olen = (size_t)opt[1] * 8U;

            if (olen == 0U || olen > opt_rem) {
                break;
            }
            if (otype == 1U && olen >= 8U) {
                net_ndp_update(state, io, src_ip, &opt[2]);
            } else if (otype == 3U && olen >= 32U && opt[2] == 64U && (opt[3] & 0x40U) != 0U) {
                /* SLAAC /64 Prefix Information option: form global address using our EUI-64. */
                net_copy(&state->cfg.ipv6_global[0], &opt[16], 8U);
                net_copy(&state->cfg.ipv6_global[8], &state->cfg.ipv6_ll[8], 8U);
                state->cfg.ipv6_prefix_len = 64U;
            }
            opt += olen;
            opt_rem -= olen;
        }
        net_route_sync_system(state);
    }
}

bool net_ndp_send_or_queue(
    struct net_state *state,
    const struct net_io *io,
    const uint8_t next_hop[16],
    const uint8_t *ipv6_pkt,
    size_t len
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
    uint8_t dst_mac[6];

    if (len > NET_MTU_DEFAULT) {
        return false;
    }
    if (net_ipv6_is_multicast(next_hop)) {
        dst_mac[0] = 0x33U;
        dst_mac[1] = 0x33U;
        dst_mac[2] = next_hop[12];
        dst_mac[3] = next_hop[13];
        dst_mac[4] = next_hop[14];
        dst_mac[5] = next_hop[15];
        return net_eth_send(state, io, dst_mac, NET_ETHERTYPE_IPV6, ipv6_pkt, len);
    }
    if (ndp_lookup(state, next_hop, now_ms, dst_mac)) {
        return net_eth_send(state, io, dst_mac, NET_ETHERTYPE_IPV6, ipv6_pkt, len);
    }
    size_t slot = NET_PENDING_TX_CAPACITY;

    for (size_t i = 0; i < NET_PENDING_TX_CAPACITY; ++i) {
        if (!state->pending_tx[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot == NET_PENDING_TX_CAPACITY) {
        slot = 0U;
    }
    state->pending_tx[slot].in_use = true;
    state->pending_tx[slot].is_ipv6 = true;
    net_copy(state->pending_tx[slot].next_hop_v6, next_hop, 16U);
    state->pending_tx[slot].ethertype = NET_ETHERTYPE_IPV6;
    state->pending_tx[slot].payload_len = (uint16_t)len;
    state->pending_tx[slot].expire_ms = now_ms + NET_PENDING_TTL_MS;
    net_copy(state->pending_tx[slot].payload, ipv6_pkt, len);

    ndp_send_ns(state, io, next_hop);
    return true;
}

void net_l2_tick(
    struct net_state *state,
    uint64_t now_ms
)
{
    for (size_t i = 0; i < NET_ARP_CAPACITY; ++i) {
        if (state->arp[i].valid && !state->arp[i].permanent && now_ms >= state->arp[i].expire_ms) {
            state->arp[i].valid = false;
        }
    }
    for (size_t i = 0; i < NET_PENDING_TX_CAPACITY; ++i) {
        if (state->pending_tx[i].in_use && now_ms >= state->pending_tx[i].expire_ms) {
            state->pending_tx[i].in_use = false;
        }
    }
}
