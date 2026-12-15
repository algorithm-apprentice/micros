#include "servers/net/net_internal.h"

enum {
    NET_NAT_PORT_MIN = 56000,
    NET_NAT_PORT_MAX = 65534,
    NET_NAT_TCP_TIMEOUT_MS = 60000,
    NET_NAT_TCP_CLOSE_MS = 5000,
    NET_NAT_UDP_TIMEOUT_MS = 30000,
    NET_NAT_ICMP_TIMEOUT_MS = 15000,
    NET_BRIDGE_FDB_TIMEOUT_MS = 30000,
};

static uint64_t ns_nat_now(const struct micros_net_io *io)
{
    return (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
}

static bool ns_str_eq(const char *a, const char *b)
{
    size_t i = 0U;

    while (i < 16U) {
        if (a[i] != b[i]) {
            return false;
        }
        if (a[i] == '\0') {
            return true;
        }
        ++i;
    }
    return true;
}

static void ns_copy_name(char dst[16], const char *src)
{
    size_t i = 0U;

    net_zero(dst, 16U);
    if (src == NULL) {
        return;
    }
    while (i < 14U && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static bool ns_ifname_valid(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    char c0 = name[0];

    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z'))) {
        return false;
    }
    size_t len = 0U;

    while (len < 15U && name[len] != '\0') {
        char c = name[len];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-';

        if (!ok) {
            return false;
        }
        ++len;
    }
    return len >= 1U && len <= 14U && name[len] == '\0';
}

static bool ns_ifname_conflicts(
    const struct micros_net_state *state,
    uint8_t ns,
    const char *name,
    int ignore_veth_slot,
    int ignore_bridge_slot
)
{
    if (ns_str_eq(name, "lo") || ns_str_eq(name, "any")) {
        return true;
    }
    if (ns == 0U && (ns_str_eq(name, "eth0") || ns_str_eq(name, "wg0"))) {
        return true;
    }
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        if ((int)i == ignore_veth_slot) {
            continue;
        }
        if (state->veth[i].in_use && state->veth[i].net_ns == ns
            && ns_str_eq(state->veth[i].name, name)) {
            return true;
        }
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        if ((int)b == ignore_bridge_slot) {
            continue;
        }
        if (state->bridges[b].in_use && state->bridges[b].net_ns == ns
            && ns_str_eq(state->bridges[b].name, name)) {
            return true;
        }
    }
    return false;
}

static uint32_t prefix_to_mask_be(uint8_t prefix_len)
{
    if (prefix_len == 0U) {
        return 0U;
    }
    if (prefix_len > 32U) {
        return 0U;
    }
    uint32_t m = prefix_len == 32U ? UINT32_C(0xffffffff)
        : (UINT32_C(0xffffffff) << (32U - prefix_len));
    uint8_t b[4] = {
        (uint8_t)(m >> 24),
        (uint8_t)((m >> 16) & 0xffU),
        (uint8_t)((m >> 8) & 0xffU),
        (uint8_t)(m & 0xffU),
    };

    return net_ipv4_from_bytes(b);
}

static bool ipv6_prefix_match(
    const uint8_t a[16],
    const uint8_t b[16],
    uint8_t prefix_len
)
{
    if (prefix_len == 0U || prefix_len > 128U) {
        return false;
    }
    size_t full_bytes = (size_t)(prefix_len / 8U);
    uint8_t rem_bits = (uint8_t)(prefix_len % 8U);

    for (size_t i = 0U; i < full_bytes; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    if (rem_bits != 0U) {
        uint8_t mask = (uint8_t)(0xffU << (8U - rem_bits));

        if ((a[full_bytes] & mask) != (b[full_bytes] & mask)) {
            return false;
        }
    }
    return true;
}

void net_ns_nat_init(struct micros_net_state *state)
{
    if (state == NULL) {
        return;
    }
    net_zero(state->netns, sizeof(state->netns));
    net_zero(state->veth, sizeof(state->veth));
    net_zero(state->bridges, sizeof(state->bridges));
    net_zero(&state->nat, sizeof(state->nat));
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        state->veth[i].master_bridge = MICROS_NET_BRIDGE_NONE;
    }
    state->netns[0].in_use = true;
    state->nat.next_nat_port = NET_NAT_PORT_MIN;
    state->nat.next_dnat_id = 1U;
    state->nat.next_nat_id = 1U;
}

void net_ns_nat_tick(struct micros_net_state *state, uint64_t now_ms)
{
    if (state == NULL) {
        return;
    }
    for (size_t i = 0U; i < MICROS_NET_NAT_ENTRY_CAPACITY; ++i) {
        struct micros_net_nat_entry *e = &state->nat.entries[i];

        if (e->in_use && e->expire_ms != 0U && now_ms >= e->expire_ms) {
            net_zero(e, sizeof(*e));
        }
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        struct micros_net_bridge *br = &state->bridges[b];

        if (!br->in_use) {
            continue;
        }
        for (size_t f = 0U; f < MICROS_NET_BRIDGE_FDB_CAPACITY; ++f) {
            if (br->fdb[f].in_use && now_ms >= br->fdb[f].last_seen_ms + NET_BRIDGE_FDB_TIMEOUT_MS) {
                net_zero(&br->fdb[f], sizeof(br->fdb[f]));
            }
        }
    }
}

bool net_veth_find_by_name(
    const struct micros_net_state *state,
    uint8_t ns,
    const char *name,
    uint8_t *slot_out
)
{
    if (state == NULL || name == NULL || name[0] == '\0' || ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        if (state->veth[i].in_use && state->veth[i].net_ns == ns
            && ns_str_eq(state->veth[i].name, name)) {
            if (slot_out != NULL) {
                *slot_out = i;
            }
            return true;
        }
    }
    return false;
}

bool net_bridge_find_by_name(
    const struct micros_net_state *state,
    uint8_t ns,
    const char *name,
    uint8_t *slot_out
)
{
    if (state == NULL || name == NULL || name[0] == '\0' || ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        if (state->bridges[b].in_use && state->bridges[b].net_ns == ns
            && ns_str_eq(state->bridges[b].name, name)) {
            if (slot_out != NULL) {
                *slot_out = b;
            }
            return true;
        }
    }
    return false;
}

uint8_t net_resolve_iface_name(
    const struct micros_net_state *state,
    uint8_t ns,
    const char *name,
    uint8_t fallback_iface
)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX) {
        return MICROS_NET_IFACE_ANY;
    }
    if (name == NULL || name[0] == '\0') {
        if (ns != 0U && (fallback_iface == MICROS_NET_IFACE_ETH0
                         || fallback_iface == MICROS_NET_IFACE_WG0)) {
            return MICROS_NET_IFACE_ANY;
        }
        if (MICROS_NET_IFACE_IS_VETH(fallback_iface)) {
            uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(fallback_iface);

            if (!state->veth[vs].in_use || state->veth[vs].net_ns != ns) {
                return MICROS_NET_IFACE_ANY;
            }
        }
        if (MICROS_NET_IFACE_IS_BRIDGE(fallback_iface)) {
            uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(fallback_iface);

            if (!state->bridges[bs].in_use || state->bridges[bs].net_ns != ns) {
                return MICROS_NET_IFACE_ANY;
            }
        }
        return fallback_iface;
    }
    if (ns_str_eq(name, "lo")) {
        return MICROS_NET_IFACE_LO;
    }
    if (ns == 0U) {
        if (ns_str_eq(name, "eth0")) {
            return MICROS_NET_IFACE_ETH0;
        }
        if (ns_str_eq(name, "wg0")) {
            return MICROS_NET_IFACE_WG0;
        }
    }
    uint8_t vslot = 0U;

    if (net_veth_find_by_name(state, ns, name, &vslot)) {
        return (uint8_t)(MICROS_NET_IFACE_VETH_BASE + vslot);
    }
    uint8_t bslot = 0U;

    if (net_bridge_find_by_name(state, ns, name, &bslot)) {
        return (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + bslot);
    }
    return MICROS_NET_IFACE_ANY;
}

/* ---------- L2 Virtual Bridge & MAC FDB ---------- */

static void bridge_fdb_purge_port(struct micros_net_bridge *br, uint8_t port_slot)
{
    for (size_t i = 0U; i < MICROS_NET_BRIDGE_FDB_CAPACITY; ++i) {
        if (br->fdb[i].in_use && br->fdb[i].port_slot == port_slot) {
            net_zero(&br->fdb[i], sizeof(br->fdb[i]));
        }
    }
}

static void bridge_fdb_learn(
    struct micros_net_bridge *br,
    const uint8_t mac[6],
    uint8_t port_slot,
    uint64_t now_ms
)
{
    size_t free_idx = MICROS_NET_BRIDGE_FDB_CAPACITY;
    size_t oldest_idx = 0U;

    for (size_t i = 0U; i < MICROS_NET_BRIDGE_FDB_CAPACITY; ++i) {
        if (br->fdb[i].in_use) {
            if (net_eq(br->fdb[i].mac, mac, 6U)) {
                br->fdb[i].port_slot = port_slot;
                br->fdb[i].last_seen_ms = now_ms;
                return;
            }
            if (br->fdb[i].last_seen_ms < br->fdb[oldest_idx].last_seen_ms) {
                oldest_idx = i;
            }
        } else if (free_idx == MICROS_NET_BRIDGE_FDB_CAPACITY) {
            free_idx = i;
        }
    }
    size_t dst = free_idx < MICROS_NET_BRIDGE_FDB_CAPACITY ? free_idx : oldest_idx;

    br->fdb[dst].in_use = true;
    br->fdb[dst].port_slot = port_slot;
    net_copy(br->fdb[dst].mac, mac, 6U);
    br->fdb[dst].last_seen_ms = now_ms;
}

static bool bridge_fdb_lookup(
    const struct micros_net_bridge *br,
    const uint8_t mac[6],
    uint64_t now_ms,
    uint8_t *port_slot_out
)
{
    for (size_t i = 0U; i < MICROS_NET_BRIDGE_FDB_CAPACITY; ++i) {
        if (br->fdb[i].in_use
            && now_ms < br->fdb[i].last_seen_ms + NET_BRIDGE_FDB_TIMEOUT_MS
            && net_eq(br->fdb[i].mac, mac, 6U)) {
            *port_slot_out = br->fdb[i].port_slot;
            return true;
        }
    }
    return false;
}

static bool bridge_find_dst_member_mac(
    const struct micros_net_state *state,
    uint8_t br_slot,
    int ignore_port_slot,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6,
    uint8_t mac_out[6]
)
{
    if (!is_v6 && len < 20U) {
        return false;
    }
    if (is_v6 && len < 40U) {
        return false;
    }
    uint32_t dst_v4 = is_v6 ? 0U : net_ipv4_from_bytes(&ip_pkt[16]);
    const uint8_t *dst_v6 = is_v6 ? &ip_pkt[24] : NULL;

    for (uint8_t p = 0U; p < MICROS_NET_VETH_EP_CAPACITY; ++p) {
        if ((int)p == ignore_port_slot) {
            continue;
        }
        const struct micros_net_veth_ep *ep = &state->veth[p];

        if (!ep->in_use || !ep->link_up || ep->master_bridge != br_slot) {
            continue;
        }
        uint8_t ps = ep->peer_slot;

        if (ps >= MICROS_NET_VETH_EP_CAPACITY || !state->veth[ps].in_use || !state->veth[ps].link_up) {
            continue;
        }
        const struct micros_net_veth_ep *peer = &state->veth[ps];

        if (!is_v6) {
            if (peer->ipv4_be != 0U && peer->ipv4_be == dst_v4) {
                net_copy(mac_out, peer->mac, 6U);
                return true;
            }
        } else {
            if ((!net_ipv6_is_zero(peer->ipv6) && net_eq(peer->ipv6, dst_v6, 16U))
                || (!net_ipv6_is_zero(peer->ipv6_ll) && net_eq(peer->ipv6_ll, dst_v6, 16U))) {
                net_copy(mac_out, peer->mac, 6U);
                return true;
            }
        }
    }
    return false;
}

static void bridge_rx_from_port(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t br_slot,
    uint8_t in_port_slot,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6
)
{
    if (br_slot >= MICROS_NET_BRIDGE_CAPACITY) {
        return;
    }
    struct micros_net_bridge *br = &state->bridges[br_slot];

    if (!br->in_use || !br->link_up || !state->netns[br->net_ns].in_use) {
        ++br->rx_drops;
        return;
    }
    if (state->bridge_tx_depth >= 4U) {
        ++br->rx_drops;
        return;
    }
    uint64_t now_ms = ns_nat_now(io);
    uint8_t in_peer = state->veth[in_port_slot].peer_slot;

    if (in_peer < MICROS_NET_VETH_EP_CAPACITY && state->veth[in_peer].in_use) {
        bridge_fdb_learn(br, state->veth[in_peer].mac, in_port_slot, now_ms);
    }

    /* 1. Local delivery to br->net_ns (bridge IP or host local IP). */
    bool is_local = is_v6
        ? (len >= 40U && net_ipv6_is_local(state, br->net_ns, &ip_pkt[24]))
        : (len >= 20U && net_ipv4_is_local(state, br->net_ns, net_ipv4_from_bytes(&ip_pkt[16])));

    if (is_local) {
        ++br->rx_packets;
        br->rx_bytes += (uint64_t)len;
        net_vqueue_deliver(
            state, io, br->net_ns, (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + br_slot),
            is_v6, ip_pkt, len
        );
        return;
    }

    /* 2. L2 switching to sibling port on the same bridge (FDB unicast hit or split-horizon flood). */
    uint8_t target_mac[6];

    if (bridge_find_dst_member_mac(state, br_slot, (int)in_port_slot, ip_pkt, len, is_v6, target_mac)) {
        uint8_t out_port = 0U;
        bool prev_draining = state->loop_draining;

        state->loop_draining = true;
        ++state->bridge_tx_depth;
        if (bridge_fdb_lookup(br, target_mac, now_ms, &out_port)
            && out_port != in_port_slot
            && out_port < MICROS_NET_VETH_EP_CAPACITY
            && state->veth[out_port].in_use
            && state->veth[out_port].link_up
            && state->veth[out_port].master_bridge == br_slot) {
            ++br->fdb_hits;
            ++br->tx_packets;
            br->tx_bytes += (uint64_t)len;
            (void)net_veth_tx_packet(state, io, out_port, ip_pkt, len, is_v6);
        } else {
            ++br->flood_packets;
            for (uint8_t p = 0U; p < MICROS_NET_VETH_EP_CAPACITY; ++p) {
                if (p == in_port_slot) {
                    continue;
                }
                if (state->veth[p].in_use && state->veth[p].link_up
                    && state->veth[p].master_bridge == br_slot) {
                    ++br->tx_packets;
                    br->tx_bytes += (uint64_t)len;
                    (void)net_veth_tx_packet(state, io, p, ip_pkt, len, is_v6);
                }
            }
        }
        --state->bridge_tx_depth;
        state->loop_draining = prev_draining;
        if (!prev_draining) {
            net_vqueue_drain(state, io);
        }
        return;
    }

    /* 3. Off-subnet traffic routed via bridge L3 interface into br->net_ns forwarding/NAT. */
    ++br->rx_packets;
    br->rx_bytes += (uint64_t)len;
    net_vqueue_deliver(
        state, io, br->net_ns, (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + br_slot),
        is_v6, ip_pkt, len
    );
}

bool net_bridge_tx_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t br_slot,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6
)
{
    if (state == NULL || ip_pkt == NULL || len == 0U || len > MICROS_NET_MTU_DEFAULT
        || br_slot >= MICROS_NET_BRIDGE_CAPACITY) {
        return false;
    }
    struct micros_net_bridge *br = &state->bridges[br_slot];

    if (!br->in_use || !br->link_up) {
        return false;
    }
    uint32_t mtu = br->mtu != 0U ? br->mtu : MICROS_NET_MTU_DEFAULT;

    if (len > mtu) {
        return false;
    }
    if (state->bridge_tx_depth >= 4U) {
        ++br->rx_drops;
        return false;
    }
    uint64_t now_ms = ns_nat_now(io);
    uint8_t target_mac[6];
    bool sent = false;
    bool prev_draining = state->loop_draining;

    state->loop_draining = true;
    ++state->bridge_tx_depth;
    if (bridge_find_dst_member_mac(state, br_slot, -1, ip_pkt, len, is_v6, target_mac)) {
        uint8_t out_port = 0U;

        if (bridge_fdb_lookup(br, target_mac, now_ms, &out_port)
            && out_port < MICROS_NET_VETH_EP_CAPACITY
            && state->veth[out_port].in_use
            && state->veth[out_port].link_up
            && state->veth[out_port].master_bridge == br_slot) {
            ++br->fdb_hits;
            ++br->tx_packets;
            br->tx_bytes += (uint64_t)len;
            sent = net_veth_tx_packet(state, io, out_port, ip_pkt, len, is_v6);
            --state->bridge_tx_depth;
            state->loop_draining = prev_draining;
            if (!prev_draining) {
                net_vqueue_drain(state, io);
            }
            return sent;
        }
    }
    ++br->flood_packets;
    for (uint8_t p = 0U; p < MICROS_NET_VETH_EP_CAPACITY; ++p) {
        if (state->veth[p].in_use && state->veth[p].link_up
            && state->veth[p].master_bridge == br_slot) {
            ++br->tx_packets;
            br->tx_bytes += (uint64_t)len;
            if (net_veth_tx_packet(state, io, p, ip_pkt, len, is_v6)) {
                sent = true;
            }
        }
    }
    --state->bridge_tx_depth;
    state->loop_draining = prev_draining;
    if (!prev_draining) {
        net_vqueue_drain(state, io);
    }
    return sent;
}

bool net_veth_tx_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ep_slot,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6
)
{
    if (state == NULL || ip_pkt == NULL || len == 0U || len > MICROS_NET_MTU_DEFAULT
        || ep_slot >= MICROS_NET_VETH_EP_CAPACITY) {
        return false;
    }
    struct micros_net_veth_ep *ep = &state->veth[ep_slot];

    if (!ep->in_use || !ep->link_up) {
        return false;
    }
    uint32_t mtu = ep->mtu != 0U ? ep->mtu : MICROS_NET_MTU_DEFAULT;

    if (len > mtu) {
        return false;
    }
    uint8_t pslot = ep->peer_slot;

    if (pslot >= MICROS_NET_VETH_EP_CAPACITY || !state->veth[pslot].in_use) {
        return false;
    }
    struct micros_net_veth_ep *peer = &state->veth[pslot];

    ++ep->tx_packets;
    ep->tx_bytes += (uint64_t)len;
    if (!peer->link_up || !state->netns[peer->net_ns].in_use) {
        ++peer->rx_drops;
        return true;
    }
    ++peer->rx_packets;
    peer->rx_bytes += (uint64_t)len;
    if (peer->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
        bridge_rx_from_port(state, io, peer->master_bridge, pslot, ip_pkt, len, is_v6);
        return true;
    }
    net_vqueue_deliver(
        state, io, peer->net_ns, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + pslot),
        is_v6, ip_pkt, len
    );
    return true;
}

bool net_veth_find_v6_egress(
    const struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16],
    uint8_t *ep_slot_out
)
{
    if (state == NULL || dst == NULL || ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    int best_slot = -1;
    uint8_t best_pfx = 0U;
    int fallback_slot = -1;
    uint8_t up_v6_count = 0U;

    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        const struct micros_net_veth_ep *ep = &state->veth[i];

        if (!ep->in_use || ep->net_ns != ns || !ep->link_up
            || ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
            continue;
        }
        if (net_ipv6_is_linklocal(dst)) {
            uint8_t ps = ep->peer_slot;

            if (ps < MICROS_NET_VETH_EP_CAPACITY && state->veth[ps].in_use
                && net_eq(dst, state->veth[ps].ipv6_ll, 16U)) {
                *ep_slot_out = i;
                return true;
            }
        }
        if (!net_ipv6_is_zero(ep->ipv6) && ep->ipv6_prefix_len > 0U) {
            ++up_v6_count;
            fallback_slot = (int)i;
            if (ipv6_prefix_match(ep->ipv6, dst, ep->ipv6_prefix_len)
                && ep->ipv6_prefix_len >= best_pfx) {
                best_pfx = ep->ipv6_prefix_len;
                best_slot = (int)i;
            }
        }
    }
    if (best_slot >= 0) {
        *ep_slot_out = (uint8_t)best_slot;
        return true;
    }
    if (ns != 0U && up_v6_count == 1U && fallback_slot >= 0) {
        *ep_slot_out = (uint8_t)fallback_slot;
        return true;
    }
    return false;
}

static void bridge_delete_internal(struct micros_net_state *state, uint8_t br_slot)
{
    if (br_slot >= MICROS_NET_BRIDGE_CAPACITY || !state->bridges[br_slot].in_use) {
        return;
    }
    uint8_t ns = state->bridges[br_slot].net_ns;

    for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
        if (state->veth[v].in_use && state->veth[v].master_bridge == br_slot) {
            state->veth[v].master_bridge = MICROS_NET_BRIDGE_NONE;
        }
    }
    net_route_remove_iface(state, ns, (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + br_slot));
    net_fw_remove_iface(state, ns, (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + br_slot));
    net_zero(&state->bridges[br_slot], sizeof(state->bridges[br_slot]));
    net_route_sync_system_ns(state, ns);
}

static void veth_delete_pair(struct micros_net_state *state, uint8_t any_slot)
{
    if (any_slot >= MICROS_NET_VETH_EP_CAPACITY || !state->veth[any_slot].in_use) {
        return;
    }
    uint8_t peer_slot = state->veth[any_slot].peer_slot;
    uint8_t ns_a = state->veth[any_slot].net_ns;
    uint8_t ns_b = (peer_slot < MICROS_NET_VETH_EP_CAPACITY)
        ? state->veth[peer_slot].net_ns : ns_a;

    if (state->veth[any_slot].master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
        bridge_fdb_purge_port(&state->bridges[state->veth[any_slot].master_bridge], any_slot);
    }
    net_route_remove_iface(state, ns_a, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + any_slot));
    net_fw_remove_iface(state, ns_a, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + any_slot));
    net_zero(&state->veth[any_slot], sizeof(state->veth[any_slot]));
    state->veth[any_slot].master_bridge = MICROS_NET_BRIDGE_NONE;
    if (peer_slot < MICROS_NET_VETH_EP_CAPACITY && peer_slot != any_slot
        && state->veth[peer_slot].in_use) {
        if (state->veth[peer_slot].master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
            bridge_fdb_purge_port(&state->bridges[state->veth[peer_slot].master_bridge], peer_slot);
        }
        net_route_remove_iface(state, ns_b, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + peer_slot));
        net_fw_remove_iface(state, ns_b, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + peer_slot));
        net_zero(&state->veth[peer_slot], sizeof(state->veth[peer_slot]));
        state->veth[peer_slot].master_bridge = MICROS_NET_BRIDGE_NONE;
    }
    net_route_sync_system_ns(state, ns_a);
    if (ns_b != ns_a) {
        net_route_sync_system_ns(state, ns_b);
    }
}

static void netns_destroy_internal(struct micros_net_state *state, uint8_t ns)
{
    if (ns == 0U || ns >= MICROS_NET_NS_MAX) {
        return;
    }
    /* Reap all sockets (including orphans / TIME_WAIT) in this netns. */
    for (uint16_t i = 0U; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        if (state->sockets[i].in_use && state->sockets[i].net_ns == ns) {
            net_release_socket_slot(state, i);
        }
    }
    /* Tear down all bridges in this netns. */
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        if (state->bridges[b].in_use && state->bridges[b].net_ns == ns) {
            bridge_delete_internal(state, b);
        }
    }
    /* Tear down all veth pairs with either endpoint in this netns. */
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        if (state->veth[i].in_use && state->veth[i].net_ns == ns) {
            veth_delete_pair(state, i);
        }
    }
    /* Clear per-namespace routes and stateful firewall/conntrack. */
    net_route_clear_ns(state, ns);
    net_fw_reset_ns(state, ns);
    /* Clear active NAT translations whose inner_ns == ns. */
    for (size_t i = 0U; i < MICROS_NET_NAT_ENTRY_CAPACITY; ++i) {
        if (state->nat.entries[i].in_use && state->nat.entries[i].inner_ns == ns) {
            net_zero(&state->nat.entries[i], sizeof(state->nat.entries[i]));
        }
    }
    net_zero(&state->netns[ns], sizeof(state->netns[ns]));
}

/* ---------- Stateful NAT & L3 IPv4 Forwarding ---------- */

static uint8_t nat_veth_peer_ns(
    const struct micros_net_state *state,
    uint8_t iface,
    uint32_t match_ip_be
)
{
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        uint8_t slot = MICROS_NET_IFACE_VETH_SLOT(iface);

        if (!state->veth[slot].in_use) {
            return 0U;
        }
        uint8_t ps = state->veth[slot].peer_slot;

        if (ps < MICROS_NET_VETH_EP_CAPACITY && state->veth[ps].in_use) {
            return state->veth[ps].net_ns;
        }
        return 0U;
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface) && match_ip_be != 0U) {
        uint8_t bslot = MICROS_NET_IFACE_BRIDGE_SLOT(iface);

        for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
            if (!state->veth[v].in_use || state->veth[v].master_bridge != bslot) {
                continue;
            }
            uint8_t ps = state->veth[v].peer_slot;

            if (ps < MICROS_NET_VETH_EP_CAPACITY && state->veth[ps].in_use
                && state->veth[ps].ipv4_be == match_ip_be) {
                return state->veth[ps].net_ns;
            }
        }
    }
    return 0U;
}

bool net_nat_port_in_use(
    const struct micros_net_state *state,
    uint8_t proto,
    uint16_t port
)
{
    if (state == NULL || port == 0U) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_NET_NAT_ENTRY_CAPACITY; ++i) {
        const struct micros_net_nat_entry *e = &state->nat.entries[i];

        if (e->in_use && !e->is_dnat && e->proto == proto && e->nat_port == port) {
            return true;
        }
    }
    return false;
}

static bool host_socket_uses_port(
    const struct micros_net_state *state,
    uint8_t proto,
    uint16_t port
)
{
    if (proto != MICROS_VFS_IPPROTO_TCP && proto != MICROS_VFS_IPPROTO_UDP) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        const struct micros_net_socket *s = &state->sockets[i];

        if (s->in_use && s->net_ns == 0U && s->protocol == proto && s->bound
            && s->local.port == port) {
            return true;
        }
    }
    return false;
}

static bool nat_ipv4_is_valid_unicast(uint32_t ip_be)
{
    uint8_t first = (uint8_t)(ip_be & 0xffU);

    if (first == 0U || first == 127U || first >= 224U) {
        return false;
    }
    return true;
}

static bool dnat_rule_uses_port(
    const struct micros_net_state *state,
    uint8_t proto,
    uint16_t port
)
{
    if (proto != MICROS_VFS_IPPROTO_TCP && proto != MICROS_VFS_IPPROTO_UDP) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_NET_DNAT_RULE_CAPACITY; ++i) {
        const struct micros_net_dnat_rule *r = &state->nat.dnat_rules[i];

        if (r->in_use && r->proto == proto && r->ext_port == port) {
            return true;
        }
    }
    return false;
}

static uint16_t nat_alloc_port(struct micros_net_state *state, uint8_t proto)
{
    uint32_t span = (uint32_t)(NET_NAT_PORT_MAX - NET_NAT_PORT_MIN + 1U);

    for (uint32_t tries = 0U; tries < span; ++tries) {
        uint16_t cand = state->nat.next_nat_port;

        if (cand < NET_NAT_PORT_MIN || cand > NET_NAT_PORT_MAX) {
            cand = NET_NAT_PORT_MIN;
        }
        state->nat.next_nat_port = (cand >= NET_NAT_PORT_MAX)
            ? (uint16_t)NET_NAT_PORT_MIN : (uint16_t)(cand + 1U);
        if (!net_nat_port_in_use(state, proto, cand)
            && !host_socket_uses_port(state, proto, cand)
            && !dnat_rule_uses_port(state, proto, cand)) {
            return cand;
        }
    }
    return 0U;
}

static struct micros_net_nat_entry *nat_alloc_entry(
    struct micros_net_state *state,
    uint64_t now_ms
)
{
    net_ns_nat_tick(state, now_ms);
    for (size_t i = 0U; i < MICROS_NET_NAT_ENTRY_CAPACITY; ++i) {
        if (!state->nat.entries[i].in_use) {
            struct micros_net_nat_entry *e = &state->nat.entries[i];

            net_zero(e, sizeof(*e));
            e->in_use = true;
            e->id = state->nat.next_nat_id++;
            if (state->nat.next_nat_id == 0U) {
                state->nat.next_nat_id = 1U;
            }
            return e;
        }
    }
    return NULL;
}

static uint64_t nat_timeout_for(uint8_t proto, bool closing)
{
    if (proto == MICROS_VFS_IPPROTO_TCP) {
        return closing ? (uint64_t)NET_NAT_TCP_CLOSE_MS : (uint64_t)NET_NAT_TCP_TIMEOUT_MS;
    }
    if (proto == MICROS_VFS_IPPROTO_UDP) {
        return (uint64_t)NET_NAT_UDP_TIMEOUT_MS;
    }
    return (uint64_t)NET_NAT_ICMP_TIMEOUT_MS;
}

static bool nat_extract_l4(
    uint8_t proto,
    const uint8_t *l4,
    size_t l4_len,
    uint16_t *sport_out,
    uint16_t *dport_out,
    bool *tcp_closing_out,
    bool *tcp_syn_only_out
)
{
    *sport_out = 0U;
    *dport_out = 0U;
    *tcp_closing_out = false;
    *tcp_syn_only_out = false;
    if (proto == MICROS_VFS_IPPROTO_TCP) {
        if (l4_len < 20U) {
            return false;
        }
        *sport_out = net_rd16(&l4[0]);
        *dport_out = net_rd16(&l4[2]);
        uint8_t flags = l4[13];

        *tcp_closing_out = (flags & (NET_TCP_FIN | NET_TCP_RST)) != 0U;
        *tcp_syn_only_out = (flags & NET_TCP_SYN) != 0U
            && (flags & (NET_TCP_ACK | NET_TCP_RST | NET_TCP_FIN)) == 0U;
        return true;
    }
    if (proto == MICROS_VFS_IPPROTO_UDP) {
        if (l4_len < 8U) {
            return false;
        }
        uint16_t ulen = net_rd16(&l4[4]);

        if (ulen < 8U || (size_t)ulen > l4_len) {
            return false;
        }
        *sport_out = net_rd16(&l4[0]);
        *dport_out = net_rd16(&l4[2]);
        return true;
    }
    if (proto == MICROS_VFS_IPPROTO_ICMP) {
        if (l4_len < 8U) {
            return false;
        }
        uint8_t type = l4[0];

        if (type == NET_ICMP_ECHO_REQUEST && l4[1] == 0U) {
            *sport_out = net_rd16(&l4[4]);
            *dport_out = 0U;
            return true;
        }
        if (type == NET_ICMP_ECHO_REPLY && l4[1] == 0U) {
            *sport_out = 0U;
            *dport_out = net_rd16(&l4[4]);
            return true;
        }
    }
    return false;
}

static void nat_recompute_checksums(
    uint8_t *pkt,
    size_t ihl,
    size_t total_len,
    uint8_t proto,
    uint32_t src_be,
    uint32_t dst_be
)
{
    net_ipv4_to_bytes(src_be, &pkt[12]);
    net_ipv4_to_bytes(dst_be, &pkt[16]);
    pkt[10] = 0U;
    pkt[11] = 0U;
    net_wr16(&pkt[10], net_ipv4_checksum(pkt, ihl));

    uint8_t *l4 = pkt + ihl;
    size_t l4_len = total_len - ihl;

    if (proto == MICROS_VFS_IPPROTO_TCP && l4_len >= 20U) {
        l4[16] = 0U;
        l4[17] = 0U;
        net_wr16(&l4[16], net_ipv4_l4_checksum(src_be, dst_be, MICROS_VFS_IPPROTO_TCP, l4, l4_len));
    } else if (proto == MICROS_VFS_IPPROTO_UDP && l4_len >= 8U) {
        uint16_t ulen = net_rd16(&l4[4]);
        size_t uck_len = (ulen >= 8U && (size_t)ulen <= l4_len) ? (size_t)ulen : l4_len;

        l4[6] = 0U;
        l4[7] = 0U;
        uint16_t ck = net_ipv4_l4_checksum(src_be, dst_be, MICROS_VFS_IPPROTO_UDP, l4, uck_len);

        if (ck == 0U) {
            ck = UINT16_C(0xffff);
        }
        net_wr16(&l4[6], ck);
    } else if (proto == MICROS_VFS_IPPROTO_ICMP && l4_len >= 8U) {
        l4[2] = 0U;
        l4[3] = 0U;
        net_wr16(&l4[2], net_ipv4_checksum(l4, l4_len));
    }
}

static void nat_send_ttl_exceeded(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t *orig_pkt,
    size_t ihl,
    size_t total_len
)
{
    uint8_t proto = orig_pkt[9];

    if (proto == MICROS_VFS_IPPROTO_ICMP && total_len > ihl) {
        uint8_t itype = orig_pkt[ihl];

        if (itype != NET_ICMP_ECHO_REQUEST && itype != NET_ICMP_ECHO_REPLY) {
            return;
        }
    }
    uint32_t src_be = net_ipv4_from_bytes(&orig_pkt[12]);
    uint32_t dst_be = net_ipv4_from_bytes(&orig_pkt[16]);

    if (!nat_ipv4_is_valid_unicast(src_be) || !nat_ipv4_is_valid_unicast(dst_be)) {
        return;
    }
    size_t quote = total_len < (ihl + 8U) ? total_len : (ihl + 8U);

    if (8U + quote > 128U) {
        quote = 120U;
    }
    uint8_t icmp[128];

    net_zero(icmp, 8U + quote);
    icmp[0] = NET_ICMP_TIME_EXCEEDED;
    icmp[1] = 0U;
    net_copy(&icmp[8], orig_pkt, quote);
    net_wr16(&icmp[2], net_ipv4_checksum(icmp, 8U + quote));
    uint32_t reply_src = net_ipv4_select_src(state, ns, src_be);

    if (reply_src != 0U) {
        (void)net_ipv4_tx(
            state, io, ns, reply_src, src_be, MICROS_VFS_IPPROTO_ICMP, 64U, icmp, 8U + quote
        );
    }
}

static bool nat_egress_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t out_iface,
    uint32_t nh_be,
    const uint8_t *pkt,
    size_t total_len
)
{
    uint32_t mtu = MICROS_NET_MTU_DEFAULT;

    if (out_iface == MICROS_NET_IFACE_ETH0) {
        if (ns != 0U || !state->cfg.link_up) {
            return false;
        }
        mtu = state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT;
    } else if (out_iface == MICROS_NET_IFACE_WG0) {
        if (ns != 0U || !state->wg.link_up) {
            return false;
        }
        mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
    } else if (MICROS_NET_IFACE_IS_VETH(out_iface)) {
        uint8_t vslot = MICROS_NET_IFACE_VETH_SLOT(out_iface);

        if (!state->veth[vslot].in_use || state->veth[vslot].net_ns != ns || !state->veth[vslot].link_up) {
            return false;
        }
        mtu = state->veth[vslot].mtu != 0U ? state->veth[vslot].mtu : MICROS_NET_MTU_DEFAULT;
    } else if (MICROS_NET_IFACE_IS_BRIDGE(out_iface)) {
        uint8_t bslot = MICROS_NET_IFACE_BRIDGE_SLOT(out_iface);

        if (!state->bridges[bslot].in_use || state->bridges[bslot].net_ns != ns || !state->bridges[bslot].link_up) {
            return false;
        }
        mtu = state->bridges[bslot].mtu != 0U ? state->bridges[bslot].mtu : MICROS_NET_MTU_DEFAULT;
    } else {
        return false;
    }
    if (total_len > mtu) {
        return false;
    }
    if (!net_fw_check_v4(state, io, ns, MICROS_NET_FW_DIR_OUT, out_iface, pkt, total_len)) {
        return false;
    }
    if (MICROS_NET_IFACE_IS_VETH(out_iface)) {
        return net_veth_tx_packet(state, io, MICROS_NET_IFACE_VETH_SLOT(out_iface), pkt, total_len, false);
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(out_iface)) {
        return net_bridge_tx_packet(state, io, MICROS_NET_IFACE_BRIDGE_SLOT(out_iface), pkt, total_len, false);
    }
    if (out_iface == MICROS_NET_IFACE_WG0) {
        return net_wg_tx_packet(state, io, pkt, total_len, false);
    }
    return net_arp_send_or_queue(state, io, nh_be, pkt, total_len);
}

bool net_nat_prerouting_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
)
{
    if (state == NULL || pkt == NULL || len < 20U || len > MICROS_NET_MTU_DEFAULT) {
        return false;
    }
    if (!state->nat.ip_forward || rx_iface == MICROS_NET_IFACE_LO) {
        return false;
    }
    size_t ihl = (size_t)(pkt[0] & 0x0fU) * 4U;

    if (ihl < 20U || ihl > len) {
        return false;
    }
    uint8_t proto = pkt[9];
    uint32_t src_be = net_ipv4_from_bytes(&pkt[12]);
    uint32_t dst_be = net_ipv4_from_bytes(&pkt[16]);
    uint16_t sport = 0U;
    uint16_t dport = 0U;
    bool tcp_closing = false;
    bool tcp_syn_only = false;

    if (!nat_extract_l4(proto, pkt + ihl, len - ihl, &sport, &dport, &tcp_closing, &tcp_syn_only)) {
        return false;
    }
    uint64_t now_ms = ns_nat_now(io);

    net_ns_nat_tick(state, now_ms);

    /* 1. Check existing NAT entries (reverse SNAT, reverse DNAT, or active forward DNAT). */
    for (size_t i = 0U; i < MICROS_NET_NAT_ENTRY_CAPACITY; ++i) {
        struct micros_net_nat_entry *e = &state->nat.entries[i];

        if (!e->in_use || e->proto != proto) {
            continue;
        }
        bool match_rev_snat = rx_iface == MICROS_NET_IFACE_ETH0
            && !e->is_dnat
            && src_be == e->orig_dst_be
            && dst_be == e->nat_ip_be
            && (proto == MICROS_VFS_IPPROTO_ICMP
                ? (pkt[ihl] == NET_ICMP_ECHO_REPLY && dport == e->nat_port)
                : (sport == e->orig_dport && dport == e->nat_port));
        bool match_rev_dnat = rx_iface != MICROS_NET_IFACE_ETH0
            && e->is_dnat
            && src_be == e->orig_dst_be
            && dst_be == e->orig_src_be
            && sport == e->orig_dport
            && dport == e->orig_sport;
        bool match_fwd_dnat = rx_iface == MICROS_NET_IFACE_ETH0
            && e->is_dnat
            && src_be == e->orig_src_be
            && dst_be == e->nat_ip_be
            && sport == e->orig_sport
            && dport == e->nat_port;

        if (!match_rev_snat && !match_rev_dnat && !match_fwd_dnat) {
            continue;
        }
        if (pkt[8] <= 1U) {
            ++state->nat.fwd_drops;
            ++state->netns[0].fwd_drops;
            nat_send_ttl_exceeded(state, io, 0U, pkt, ihl, len);
            return true;
        }
        uint32_t new_src = src_be;
        uint32_t new_dst = dst_be;

        net_copy(state->nat.fwd_buf, pkt, len);
        state->nat.fwd_buf[8] = (uint8_t)(pkt[8] - 1U);
        uint8_t *l4 = state->nat.fwd_buf + ihl;

        if (match_rev_snat) {
            new_dst = e->orig_src_be;
            if (proto == MICROS_VFS_IPPROTO_ICMP) {
                net_wr16(&l4[4], e->orig_sport);
            } else {
                net_wr16(&l4[2], e->orig_sport);
            }
        } else if (match_rev_dnat) {
            new_src = e->nat_ip_be;
            net_wr16(&l4[0], e->nat_port);
        } else {
            new_dst = e->orig_dst_be;
            net_wr16(&l4[2], e->orig_dport);
        }
        nat_recompute_checksums(state->nat.fwd_buf, ihl, len, proto, new_src, new_dst);

        uint32_t nh = 0U;
        uint8_t out_iface = MICROS_NET_IFACE_ANY;

        if (!net_route_lookup_v4(state, 0U, new_dst, &nh, &out_iface)
            || out_iface == rx_iface || out_iface == MICROS_NET_IFACE_LO) {
            ++state->nat.fwd_drops;
            ++state->netns[0].fwd_drops;
            return true;
        }
        if (tcp_syn_only) {
            e->closing = false;
        } else if (tcp_closing) {
            e->closing = true;
        }
        e->expire_ms = now_ms + nat_timeout_for(proto, e->closing);
        ++e->packets;
        e->bytes += (uint64_t)len;
        if (match_rev_snat) {
            ++state->nat.snat_packets;
        } else {
            ++state->nat.dnat_packets;
        }
        ++state->nat.fwd_packets;
        state->nat.fwd_bytes += (uint64_t)len;
        ++state->netns[0].fwd_packets;
        state->netns[0].fwd_bytes += (uint64_t)len;
        if (!nat_egress_send(state, io, 0U, out_iface, nh, state->nat.fwd_buf, len)) {
            ++state->nat.fwd_drops;
            ++state->netns[0].fwd_drops;
        }
        return true;
    }

    /* 2. Check static DNAT rules on inbound ETH0 destined for eth0's IPv4 address. */
    if (rx_iface == MICROS_NET_IFACE_ETH0
        && state->cfg.ipv4_be != 0U
        && dst_be == state->cfg.ipv4_be
        && (proto == MICROS_VFS_IPPROTO_TCP || proto == MICROS_VFS_IPPROTO_UDP)) {
        for (size_t i = 0U; i < MICROS_NET_DNAT_RULE_CAPACITY; ++i) {
            struct micros_net_dnat_rule *r = &state->nat.dnat_rules[i];

            if (!r->in_use || r->proto != proto || r->ext_port != dport) {
                continue;
            }
            if (!nat_ipv4_is_valid_unicast(src_be) || net_ipv4_is_local(state, 0U, src_be)) {
                ++state->nat.fwd_drops;
                ++state->netns[0].fwd_drops;
                return true;
            }
            if (pkt[8] <= 1U) {
                ++state->nat.fwd_drops;
                ++state->netns[0].fwd_drops;
                nat_send_ttl_exceeded(state, io, 0U, pkt, ihl, len);
                return true;
            }
            uint32_t nh = 0U;
            uint8_t out_iface = MICROS_NET_IFACE_ANY;

            if (!net_route_lookup_v4(state, 0U, r->dst_ip_be, &nh, &out_iface)
                || out_iface == rx_iface || out_iface == MICROS_NET_IFACE_LO) {
                ++state->nat.nat_drops;
                return true;
            }
            struct micros_net_nat_entry *e = nat_alloc_entry(state, now_ms);

            if (e == NULL) {
                ++state->nat.nat_drops;
                return true;
            }
            e->is_dnat = true;
            e->closing = tcp_closing;
            e->proto = proto;
            e->inner_ns = nat_veth_peer_ns(state, out_iface, r->dst_ip_be);
            e->orig_src_be = src_be;
            e->orig_sport = sport;
            e->orig_dst_be = r->dst_ip_be;
            e->orig_dport = r->dst_port;
            e->nat_ip_be = dst_be;
            e->nat_port = dport;
            e->expire_ms = now_ms + nat_timeout_for(proto, e->closing);
            e->packets = 1U;
            e->bytes = (uint64_t)len;
            ++r->packets;
            r->bytes += (uint64_t)len;

            net_copy(state->nat.fwd_buf, pkt, len);
            state->nat.fwd_buf[8] = (uint8_t)(pkt[8] - 1U);
            net_wr16(&state->nat.fwd_buf[ihl + 2U], r->dst_port);
            nat_recompute_checksums(
                state->nat.fwd_buf, ihl, len, proto, src_be, r->dst_ip_be
            );
            ++state->nat.dnat_packets;
            ++state->nat.fwd_packets;
            state->nat.fwd_bytes += (uint64_t)len;
            ++state->netns[0].fwd_packets;
            state->netns[0].fwd_bytes += (uint64_t)len;
            if (!nat_egress_send(state, io, 0U, out_iface, nh, state->nat.fwd_buf, len)) {
                ++state->nat.fwd_drops;
                ++state->netns[0].fwd_drops;
                net_zero(e, sizeof(*e));
            }
            return true;
        }
    }
    return false;
}

bool net_nat_forward_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
)
{
    if (state == NULL || pkt == NULL || len < 20U || len > MICROS_NET_MTU_DEFAULT
        || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return false;
    }
    if (!state->netns[ns].ip_forward || rx_iface == MICROS_NET_IFACE_LO) {
        return false;
    }
    size_t ihl = (size_t)(pkt[0] & 0x0fU) * 4U;

    if (ihl < 20U || ihl > len) {
        return false;
    }
    uint8_t proto = pkt[9];
    uint32_t src_be = net_ipv4_from_bytes(&pkt[12]);
    uint32_t dst_be = net_ipv4_from_bytes(&pkt[16]);

    if (!nat_ipv4_is_valid_unicast(src_be)
        || !nat_ipv4_is_valid_unicast(dst_be)
        || net_ipv4_is_local(state, ns, src_be)) {
        ++state->netns[ns].fwd_drops;
        if (ns == 0U) {
            ++state->nat.fwd_drops;
        }
        return true;
    }
    if (pkt[8] <= 1U) {
        ++state->netns[ns].fwd_drops;
        if (ns == 0U) {
            ++state->nat.fwd_drops;
        }
        nat_send_ttl_exceeded(state, io, ns, pkt, ihl, len);
        return true;
    }
    uint32_t nh = 0U;
    uint8_t out_iface = MICROS_NET_IFACE_ANY;

    if (!net_route_lookup_v4(state, ns, dst_be, &nh, &out_iface)
        || out_iface == rx_iface || out_iface == MICROS_NET_IFACE_LO) {
        ++state->netns[ns].fwd_drops;
        if (ns == 0U) {
            ++state->nat.fwd_drops;
        }
        return true;
    }
    net_copy(state->nat.fwd_buf, pkt, len);
    state->nat.fwd_buf[8] = (uint8_t)(pkt[8] - 1U);

    bool do_snat = (ns == 0U)
        && state->nat.masquerade
        && out_iface == MICROS_NET_IFACE_ETH0
        && state->cfg.link_up
        && state->cfg.ipv4_be != 0U
        && src_be != state->cfg.ipv4_be;
    struct micros_net_nat_entry *created_snat = NULL;

    if (do_snat) {
        uint16_t sport = 0U;
        uint16_t dport = 0U;
        bool tcp_closing = false;
        bool tcp_syn_only = false;

        if (!nat_extract_l4(
                proto, state->nat.fwd_buf + ihl, len - ihl,
                &sport, &dport, &tcp_closing, &tcp_syn_only
            )
            || (proto == MICROS_VFS_IPPROTO_ICMP
                && state->nat.fwd_buf[ihl] != NET_ICMP_ECHO_REQUEST)) {
            ++state->nat.nat_drops;
            return true;
        }
        uint64_t now_ms = ns_nat_now(io);
        struct micros_net_nat_entry *e = NULL;

        net_ns_nat_tick(state, now_ms);
        for (size_t i = 0U; i < MICROS_NET_NAT_ENTRY_CAPACITY; ++i) {
            struct micros_net_nat_entry *cand = &state->nat.entries[i];

            if (cand->in_use && !cand->is_dnat && cand->proto == proto
                && cand->orig_src_be == src_be && cand->orig_sport == sport
                && cand->orig_dst_be == dst_be && cand->orig_dport == dport) {
                e = cand;
                break;
            }
        }
        if (e == NULL) {
            uint16_t nat_port = nat_alloc_port(state, proto);

            if (nat_port == 0U) {
                ++state->nat.nat_drops;
                return true;
            }
            e = nat_alloc_entry(state, now_ms);
            if (e == NULL) {
                ++state->nat.nat_drops;
                return true;
            }
            created_snat = e;
            e->is_dnat = false;
            e->proto = proto;
            e->inner_ns = nat_veth_peer_ns(state, rx_iface, src_be);
            e->orig_src_be = src_be;
            e->orig_sport = sport;
            e->orig_dst_be = dst_be;
            e->orig_dport = dport;
            e->nat_ip_be = state->cfg.ipv4_be;
            e->nat_port = nat_port;
        }
        if (tcp_syn_only) {
            e->closing = false;
        } else if (tcp_closing) {
            e->closing = true;
        }
        e->expire_ms = now_ms + nat_timeout_for(proto, e->closing);
        ++e->packets;
        e->bytes += (uint64_t)len;

        uint8_t *l4 = state->nat.fwd_buf + ihl;

        if (proto == MICROS_VFS_IPPROTO_ICMP) {
            net_wr16(&l4[4], e->nat_port);
        } else {
            net_wr16(&l4[0], e->nat_port);
        }
        nat_recompute_checksums(
            state->nat.fwd_buf, ihl, len, proto, e->nat_ip_be, dst_be
        );
        ++state->nat.snat_packets;
    } else {
        state->nat.fwd_buf[10] = 0U;
        state->nat.fwd_buf[11] = 0U;
        net_wr16(&state->nat.fwd_buf[10], net_ipv4_checksum(state->nat.fwd_buf, ihl));
    }

    ++state->netns[ns].fwd_packets;
    state->netns[ns].fwd_bytes += (uint64_t)len;
    if (ns == 0U) {
        ++state->nat.fwd_packets;
        state->nat.fwd_bytes += (uint64_t)len;
    }
    if (!nat_egress_send(state, io, ns, out_iface, nh, state->nat.fwd_buf, len)) {
        ++state->netns[ns].fwd_drops;
        if (ns == 0U) {
            ++state->nat.fwd_drops;
        }
        if (created_snat != NULL) {
            net_zero(created_snat, sizeof(*created_snat));
        }
    }
    return true;
}

/* ---------- RFC 4291 / RFC 4443 IPv6 L3 Forwarding ---------- */

static bool ipv6_is_routable_unicast(const uint8_t ip[16])
{
    return !net_ipv6_is_zero(ip)
        && !net_ipv6_is_loopback(ip)
        && !net_ipv6_is_linklocal(ip)
        && !net_ipv6_is_multicast(ip);
}

static void ipv6_send_icmpv6_error(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t type,
    uint8_t code,
    uint32_t extra_be,
    const uint8_t *orig_pkt,
    size_t orig_len
)
{
    if (orig_len < 40U) {
        return;
    }
    uint8_t next_hdr = orig_pkt[6];

    /* RFC 4443 Section 2.4(e): never send ICMPv6 error in response to an ICMPv6 error. */
    if (next_hdr == MICROS_VFS_IPPROTO_ICMPV6 && orig_len > 40U && orig_pkt[40] < 128U) {
        return;
    }
    const uint8_t *src = &orig_pkt[8];

    if (!ipv6_is_routable_unicast(src)) {
        return;
    }
    uint8_t reply_src[16];

    net_ipv6_select_src(state, ns, src, reply_src);
    if (net_ipv6_is_zero(reply_src)) {
        return;
    }
    size_t quote = orig_len < 120U ? orig_len : 120U;
    uint8_t icmp6[128];

    net_zero(icmp6, 8U + quote);
    icmp6[0] = type;
    icmp6[1] = code;
    net_wr32(&icmp6[4], extra_be);
    net_copy(&icmp6[8], orig_pkt, quote);
    uint16_t ck = net_ipv6_l4_checksum(
        reply_src, src, MICROS_VFS_IPPROTO_ICMPV6, icmp6, 8U + quote
    );

    net_wr16(&icmp6[2], ck);
    (void)net_ipv6_tx(
        state, io, ns, reply_src, src, MICROS_VFS_IPPROTO_ICMPV6, 64U, icmp6, 8U + quote
    );
}

bool net_ipv6_forward(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
)
{
    if (state == NULL || pkt == NULL || len < 40U || len > MICROS_NET_MTU_DEFAULT
        || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return false;
    }
    if (!state->netns[ns].ipv6_forward || rx_iface == MICROS_NET_IFACE_LO) {
        return false;
    }
    const uint8_t *src = &pkt[8];
    const uint8_t *dst = &pkt[24];

    if (!ipv6_is_routable_unicast(src)
        || !ipv6_is_routable_unicast(dst)
        || net_ipv6_is_local(state, ns, src)) {
        ++state->netns[ns].v6_fwd_drops;
        return true;
    }
    if (pkt[7] <= 1U) {
        ++state->netns[ns].v6_fwd_drops;
        ipv6_send_icmpv6_error(state, io, ns, NET_ICMPV6_TIME_EXCEEDED, 0U, 0U, pkt, len);
        return true;
    }
    uint8_t nh[16];
    uint8_t out_iface = MICROS_NET_IFACE_ANY;

    if (!net_route6_lookup(state, ns, dst, nh, &out_iface)
        || out_iface == rx_iface || out_iface == MICROS_NET_IFACE_LO) {
        ++state->netns[ns].v6_fwd_drops;
        return true;
    }

    uint32_t mtu = MICROS_NET_MTU_DEFAULT;

    if (out_iface == MICROS_NET_IFACE_ETH0) {
        if (ns != 0U || !state->cfg.link_up) {
            ++state->netns[ns].v6_fwd_drops;
            return true;
        }
        mtu = state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT;
    } else if (out_iface == MICROS_NET_IFACE_WG0) {
        if (ns != 0U || !state->wg.link_up) {
            ++state->netns[ns].v6_fwd_drops;
            return true;
        }
        mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
    } else if (MICROS_NET_IFACE_IS_VETH(out_iface)) {
        uint8_t vslot = MICROS_NET_IFACE_VETH_SLOT(out_iface);

        if (!state->veth[vslot].in_use || state->veth[vslot].net_ns != ns || !state->veth[vslot].link_up) {
            ++state->netns[ns].v6_fwd_drops;
            return true;
        }
        mtu = state->veth[vslot].mtu != 0U ? state->veth[vslot].mtu : MICROS_NET_MTU_DEFAULT;
    } else if (MICROS_NET_IFACE_IS_BRIDGE(out_iface)) {
        uint8_t bslot = MICROS_NET_IFACE_BRIDGE_SLOT(out_iface);

        if (!state->bridges[bslot].in_use || state->bridges[bslot].net_ns != ns || !state->bridges[bslot].link_up) {
            ++state->netns[ns].v6_fwd_drops;
            return true;
        }
        mtu = state->bridges[bslot].mtu != 0U ? state->bridges[bslot].mtu : MICROS_NET_MTU_DEFAULT;
    } else {
        ++state->netns[ns].v6_fwd_drops;
        return true;
    }

    if (len > mtu) {
        ++state->netns[ns].v6_fwd_drops;
        ipv6_send_icmpv6_error(state, io, ns, NET_ICMPV6_PKT_TOO_BIG, 0U, mtu, pkt, len);
        return true;
    }

    net_copy(state->nat.fwd_buf, pkt, len);
    state->nat.fwd_buf[7] = (uint8_t)(pkt[7] - 1U);
    if (!net_fw_check_v6(state, io, ns, MICROS_NET_FW_DIR_OUT, out_iface, state->nat.fwd_buf, len)) {
        ++state->netns[ns].v6_fwd_drops;
        return true;
    }

    ++state->netns[ns].v6_fwd_packets;
    state->netns[ns].v6_fwd_bytes += (uint64_t)len;

    bool ok = false;

    if (MICROS_NET_IFACE_IS_VETH(out_iface)) {
        ok = net_veth_tx_packet(
            state, io, MICROS_NET_IFACE_VETH_SLOT(out_iface), state->nat.fwd_buf, len, true
        );
    } else if (MICROS_NET_IFACE_IS_BRIDGE(out_iface)) {
        ok = net_bridge_tx_packet(
            state, io, MICROS_NET_IFACE_BRIDGE_SLOT(out_iface), state->nat.fwd_buf, len, true
        );
    } else if (out_iface == MICROS_NET_IFACE_WG0) {
        ok = net_wg_tx_packet(state, io, state->nat.fwd_buf, len, true);
    } else {
        ok = net_ndp_send_or_queue(state, io, nh, state->nat.fwd_buf, len);
    }
    if (!ok) {
        ++state->netns[ns].v6_fwd_drops;
    }
    return true;
}

/* ---------- Config Control Plane Dispatch ---------- */

enum micros_vfs_result net_cfg_ns_nat_dispatch(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req,
    uint32_t *val_out
)
{
    if (state == NULL || req == NULL) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    uint8_t caller_ns = req->caller_net_ns;

    if (caller_ns >= MICROS_NET_NS_MAX || !state->netns[caller_ns].in_use) {
        return MICROS_VFS_RESULT_PERM;
    }
    if (val_out != NULL) {
        *val_out = 0U;
    }

    switch ((enum micros_net_config_cmd)req->cmd) {
    case MICROS_NET_CFG_NETNS_CREATE: {
        uint8_t ns = req->u8_a;

        if (caller_ns != 0U || ns == 0U || ns >= MICROS_NET_NS_MAX) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (state->netns[ns].in_use) {
            netns_destroy_internal(state, ns);
        }
        net_zero(&state->netns[ns], sizeof(state->netns[ns]));
        state->netns[ns].in_use = true;
        net_route_sync_system_ns(state, ns);
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_NETNS_DESTROY: {
        uint8_t ns = req->u8_a;

        if (caller_ns != 0U || ns == 0U || ns >= MICROS_NET_NS_MAX) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        netns_destroy_internal(state, ns);
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_VETH_ADD: {
        if (caller_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        uint8_t ns_a = req->u8_a;
        uint8_t ns_b = req->u8_b;
        char name_a[16];
        char name_b[16];

        net_zero(name_a, sizeof(name_a));
        net_zero(name_b, sizeof(name_b));
        net_copy(name_a, &req->key_a[0], 15U);
        net_copy(name_b, &req->key_a[16], 15U);
        if (ns_a >= MICROS_NET_NS_MAX || !state->netns[ns_a].in_use
            || ns_b >= MICROS_NET_NS_MAX || !state->netns[ns_b].in_use
            || !ns_ifname_valid(name_a) || !ns_ifname_valid(name_b)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (ns_a == ns_b && ns_str_eq(name_a, name_b)) {
            return MICROS_VFS_RESULT_EXISTS;
        }
        if (ns_ifname_conflicts(state, ns_a, name_a, -1, -1)
            || ns_ifname_conflicts(state, ns_b, name_b, -1, -1)) {
            return MICROS_VFS_RESULT_EXISTS;
        }
        uint8_t pair_idx = MICROS_NET_VETH_PAIR_CAPACITY;

        for (uint8_t p = 0U; p < MICROS_NET_VETH_PAIR_CAPACITY; ++p) {
            if (!state->veth[p * 2U].in_use && !state->veth[p * 2U + 1U].in_use) {
                pair_idx = p;
                break;
            }
        }
        if (pair_idx >= MICROS_NET_VETH_PAIR_CAPACITY) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        uint8_t sa = (uint8_t)(pair_idx * 2U);
        uint8_t sb = (uint8_t)(pair_idx * 2U + 1U);
        struct micros_net_veth_ep *ea = &state->veth[sa];
        struct micros_net_veth_ep *eb = &state->veth[sb];

        net_zero(ea, sizeof(*ea));
        net_zero(eb, sizeof(*eb));
        ea->in_use = true;
        ea->net_ns = ns_a;
        ea->peer_slot = sb;
        ea->master_bridge = MICROS_NET_BRIDGE_NONE;
        ea->mtu = MICROS_NET_MTU_DEFAULT;
        ea->mac[0] = 0x02U; ea->mac[1] = 0x4dU; ea->mac[2] = 0x49U;
        ea->mac[3] = 0x56U; ea->mac[4] = 0x00U; ea->mac[5] = (uint8_t)(0x10U + sa);
        net_make_eui64_linklocal(ea->mac, ea->ipv6_ll);
        ns_copy_name(ea->name, name_a);

        eb->in_use = true;
        eb->net_ns = ns_b;
        eb->peer_slot = sa;
        eb->master_bridge = MICROS_NET_BRIDGE_NONE;
        eb->mtu = MICROS_NET_MTU_DEFAULT;
        eb->mac[0] = 0x02U; eb->mac[1] = 0x4dU; eb->mac[2] = 0x49U;
        eb->mac[3] = 0x56U; eb->mac[4] = 0x00U; eb->mac[5] = (uint8_t)(0x10U + sb);
        net_make_eui64_linklocal(eb->mac, eb->ipv6_ll);
        ns_copy_name(eb->name, name_b);

        if (val_out != NULL) {
            *val_out = pair_idx;
        }
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_VETH_DEL: {
        uint8_t slot = 0U;

        if (!net_veth_find_by_name(state, caller_ns, req->ifname, &slot)) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        if (caller_ns != 0U) {
            /* A non-root netns cannot delete a pair whose peer belongs to another netns. */
            uint8_t ps = state->veth[slot].peer_slot;

            if (ps < MICROS_NET_VETH_EP_CAPACITY && state->veth[ps].in_use
                && state->veth[ps].net_ns != caller_ns) {
                return MICROS_VFS_RESULT_PERM;
            }
        }
        veth_delete_pair(state, slot);
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_VETH_SET: {
        uint32_t allowed = MICROS_NET_VETH_SET_LINK_UP
            | MICROS_NET_VETH_SET_IPV4
            | MICROS_NET_VETH_SET_IPV6
            | MICROS_NET_VETH_SET_MTU
            | MICROS_NET_VETH_SET_NETNS
            | MICROS_NET_VETH_DEL_IPV4
            | MICROS_NET_VETH_DEL_IPV6
            | MICROS_NET_VETH_SET_MASTER
            | MICROS_NET_VETH_DEL_MASTER;

        if ((req->flags & ~allowed) != 0U || req->flags == 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_VETH_SET_MASTER) != 0U
            && (req->flags & MICROS_NET_VETH_DEL_MASTER) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        uint8_t slot = 0U;

        if (!net_veth_find_by_name(state, caller_ns, req->ifname, &slot)) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        struct micros_net_veth_ep *ep = &state->veth[slot];
        uint8_t target_br = MICROS_NET_BRIDGE_NONE;

        /* Validate ALL requested flags upfront so errors never leave partial mutations. */
        if ((req->flags & MICROS_NET_VETH_SET_NETNS) != 0U) {
            uint8_t dst_ns = req->u8_c;

            if (caller_ns != 0U) {
                return MICROS_VFS_RESULT_PERM;
            }
            if (dst_ns >= MICROS_NET_NS_MAX || !state->netns[dst_ns].in_use) {
                return MICROS_VFS_RESULT_NOT_FOUND;
            }
            if (dst_ns != ep->net_ns && ns_ifname_conflicts(state, dst_ns, ep->name, (int)slot, -1)) {
                return MICROS_VFS_RESULT_EXISTS;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_MASTER) != 0U) {
            char br_name[16];

            net_zero(br_name, sizeof(br_name));
            net_copy(br_name, &req->key_a[0], 15U);
            if (!net_bridge_find_by_name(state, caller_ns, br_name, &target_br)) {
                return MICROS_VFS_RESULT_NOT_FOUND;
            }
            if ((req->flags & MICROS_NET_VETH_SET_NETNS) != 0U && req->u8_c != caller_ns) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
            if (ep->peer_slot < MICROS_NET_VETH_EP_CAPACITY
                && state->veth[ep->peer_slot].in_use
                && state->veth[ep->peer_slot].master_bridge == target_br) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_MTU) != 0U) {
            if (req->mtu < MICROS_NET_MTU_MIN || req->mtu > MICROS_NET_MTU_MAX) {
                return MICROS_VFS_RESULT_RANGE;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV4) != 0U) {
            if (req->u8_b == 0U || req->u8_b > 32U || req->ipv4_a == 0U
                || req->ipv4_a == UINT32_C(0xffffffff)
                || net_ipv4_is_loopback(req->ipv4_a)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV6) != 0U) {
            if (req->u8_d == 0U || req->u8_d > 128U || net_ipv6_is_zero(req->ip_a)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_LINK_UP) != 0U && req->u8_a > 1U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }

        /* Commit validated mutations atomically. */
        if ((req->flags & MICROS_NET_VETH_SET_NETNS) != 0U && req->u8_c != ep->net_ns) {
            uint8_t old_ns = ep->net_ns;
            uint8_t dst_ns = req->u8_c;

            if (ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
                bridge_fdb_purge_port(&state->bridges[ep->master_bridge], slot);
                ep->master_bridge = MICROS_NET_BRIDGE_NONE;
            }
            net_route_remove_iface(state, old_ns, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + slot));
            net_fw_remove_iface(state, old_ns, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + slot));
            ep->net_ns = dst_ns;
            ep->link_up = false;
            net_route_sync_system_ns(state, old_ns);
        }
        if ((req->flags & MICROS_NET_VETH_DEL_MASTER) != 0U) {
            if (ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
                bridge_fdb_purge_port(&state->bridges[ep->master_bridge], slot);
                ep->master_bridge = MICROS_NET_BRIDGE_NONE;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_MASTER) != 0U) {
            if (ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY && ep->master_bridge != target_br) {
                bridge_fdb_purge_port(&state->bridges[ep->master_bridge], slot);
            }
            ep->master_bridge = target_br;
        }
        if ((req->flags & MICROS_NET_VETH_SET_MTU) != 0U) {
            ep->mtu = req->mtu;
        }
        if ((req->flags & MICROS_NET_VETH_DEL_IPV4) != 0U) {
            ep->ipv4_be = 0U;
            ep->netmask_be = 0U;
            ep->ipv4_prefix_len = 0U;
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV4) != 0U) {
            ep->ipv4_be = req->ipv4_a;
            ep->ipv4_prefix_len = req->u8_b;
            ep->netmask_be = prefix_to_mask_be(req->u8_b);
        }
        if ((req->flags & MICROS_NET_VETH_DEL_IPV6) != 0U) {
            net_zero(ep->ipv6, 16U);
            ep->ipv6_prefix_len = 0U;
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV6) != 0U) {
            net_copy(ep->ipv6, req->ip_a, 16U);
            ep->ipv6_prefix_len = req->u8_d;
        }
        if ((req->flags & MICROS_NET_VETH_SET_LINK_UP) != 0U) {
            ep->link_up = (req->u8_a != 0U);
        }
        net_route_sync_system_ns(state, ep->net_ns);
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_BRIDGE_ADD: {
        if (!ns_ifname_valid(req->ifname)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (ns_ifname_conflicts(state, caller_ns, req->ifname, -1, -1)) {
            return MICROS_VFS_RESULT_EXISTS;
        }
        uint8_t br_idx = MICROS_NET_BRIDGE_CAPACITY;

        for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
            if (!state->bridges[b].in_use) {
                br_idx = b;
                break;
            }
        }
        if (br_idx >= MICROS_NET_BRIDGE_CAPACITY) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        struct micros_net_bridge *br = &state->bridges[br_idx];

        net_zero(br, sizeof(*br));
        br->in_use = true;
        br->net_ns = caller_ns;
        br->mtu = MICROS_NET_MTU_DEFAULT;
        br->mac[0] = 0x02U; br->mac[1] = 0x4dU; br->mac[2] = 0x49U;
        br->mac[3] = 0x42U; br->mac[4] = 0x00U; br->mac[5] = (uint8_t)(0x30U + br_idx);
        net_make_eui64_linklocal(br->mac, br->ipv6_ll);
        ns_copy_name(br->name, req->ifname);
        if (val_out != NULL) {
            *val_out = br_idx;
        }
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_BRIDGE_DEL: {
        uint8_t br_idx = 0U;

        if (!net_bridge_find_by_name(state, caller_ns, req->ifname, &br_idx)) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        bridge_delete_internal(state, br_idx);
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_BRIDGE_SET: {
        uint32_t allowed = MICROS_NET_VETH_SET_LINK_UP
            | MICROS_NET_VETH_SET_IPV4
            | MICROS_NET_VETH_SET_IPV6
            | MICROS_NET_VETH_SET_MTU
            | MICROS_NET_VETH_DEL_IPV4
            | MICROS_NET_VETH_DEL_IPV6;

        if ((req->flags & ~allowed) != 0U || req->flags == 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        uint8_t br_idx = 0U;

        if (!net_bridge_find_by_name(state, caller_ns, req->ifname, &br_idx)) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        struct micros_net_bridge *br = &state->bridges[br_idx];

        if ((req->flags & MICROS_NET_VETH_SET_MTU) != 0U
            && (req->mtu < MICROS_NET_MTU_MIN || req->mtu > MICROS_NET_MTU_MAX)) {
            return MICROS_VFS_RESULT_RANGE;
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV4) != 0U) {
            if (req->u8_b == 0U || req->u8_b > 32U || req->ipv4_a == 0U
                || req->ipv4_a == UINT32_C(0xffffffff)
                || net_ipv4_is_loopback(req->ipv4_a)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV6) != 0U) {
            if (req->u8_d == 0U || req->u8_d > 128U || net_ipv6_is_zero(req->ip_a)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_VETH_SET_LINK_UP) != 0U && req->u8_a > 1U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_VETH_SET_MTU) != 0U) {
            br->mtu = req->mtu;
        }
        if ((req->flags & MICROS_NET_VETH_DEL_IPV4) != 0U) {
            br->ipv4_be = 0U;
            br->netmask_be = 0U;
            br->ipv4_prefix_len = 0U;
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV4) != 0U) {
            br->ipv4_be = req->ipv4_a;
            br->ipv4_prefix_len = req->u8_b;
            br->netmask_be = prefix_to_mask_be(req->u8_b);
        }
        if ((req->flags & MICROS_NET_VETH_DEL_IPV6) != 0U) {
            net_zero(br->ipv6, 16U);
            br->ipv6_prefix_len = 0U;
        }
        if ((req->flags & MICROS_NET_VETH_SET_IPV6) != 0U) {
            net_copy(br->ipv6, req->ip_a, 16U);
            br->ipv6_prefix_len = req->u8_d;
        }
        if ((req->flags & MICROS_NET_VETH_SET_LINK_UP) != 0U) {
            br->link_up = (req->u8_a != 0U);
        }
        net_route_sync_system_ns(state, br->net_ns);
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_NAT_SET: {
        uint32_t allowed = MICROS_NET_NAT_SET_FORWARD
            | MICROS_NET_NAT_SET_MASQ
            | MICROS_NET_NAT_SET_FORWARD6;

        if ((req->flags & ~allowed) != 0U || req->flags == 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_NAT_SET_MASQ) != 0U && caller_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        if ((req->flags & MICROS_NET_NAT_SET_FORWARD) != 0U) {
            state->netns[caller_ns].ip_forward = (req->u8_a != 0U);
            if (caller_ns == 0U) {
                state->nat.ip_forward = state->netns[0].ip_forward;
            }
        }
        if ((req->flags & MICROS_NET_NAT_SET_MASQ) != 0U) {
            state->nat.masquerade = (req->u8_b != 0U);
        }
        if ((req->flags & MICROS_NET_NAT_SET_FORWARD6) != 0U) {
            state->netns[caller_ns].ipv6_forward = (req->u8_c != 0U);
        }
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_NAT_DNAT_ADD: {
        if (caller_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        uint8_t proto = req->u8_a;
        uint16_t ext_port = req->u16_a;
        uint16_t dst_port = req->u16_b;
        uint32_t dst_ip = req->ipv4_a;

        if ((proto != MICROS_VFS_IPPROTO_TCP && proto != MICROS_VFS_IPPROTO_UDP)
            || ext_port == 0U || dst_port == 0U || !nat_ipv4_is_valid_unicast(dst_ip)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        for (size_t i = 0U; i < MICROS_NET_DNAT_RULE_CAPACITY; ++i) {
            const struct micros_net_dnat_rule *r = &state->nat.dnat_rules[i];

            if (r->in_use && r->proto == proto && r->ext_port == ext_port) {
                return MICROS_VFS_RESULT_EXISTS;
            }
        }
        for (size_t i = 0U; i < MICROS_NET_DNAT_RULE_CAPACITY; ++i) {
            if (!state->nat.dnat_rules[i].in_use) {
                struct micros_net_dnat_rule *r = &state->nat.dnat_rules[i];

                net_zero(r, sizeof(*r));
                r->in_use = true;
                r->proto = proto;
                r->ext_port = ext_port;
                r->dst_ip_be = dst_ip;
                r->dst_port = dst_port;
                r->id = state->nat.next_dnat_id++;
                if (state->nat.next_dnat_id == 0U) {
                    state->nat.next_dnat_id = 1U;
                }
                if (val_out != NULL) {
                    *val_out = r->id;
                }
                return MICROS_VFS_RESULT_OK;
            }
        }
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    case MICROS_NET_CFG_NAT_DNAT_DEL: {
        if (caller_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        uint32_t idx_1based = req->id_or_pos;

        if (idx_1based == 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        uint32_t seen = 0U;

        for (size_t i = 0U; i < MICROS_NET_DNAT_RULE_CAPACITY; ++i) {
            if (state->nat.dnat_rules[i].in_use) {
                ++seen;
                if (seen == idx_1based) {
                    net_zero(&state->nat.dnat_rules[i], sizeof(state->nat.dnat_rules[i]));
                    return MICROS_VFS_RESULT_OK;
                }
            }
        }
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    case MICROS_NET_CFG_NAT_FLUSH: {
        if (caller_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        uint32_t flags = req->flags != 0U
            ? req->flags : (MICROS_NET_NAT_FLUSH_RULES | MICROS_NET_NAT_FLUSH_ENTRIES);

        if ((flags & ~(MICROS_NET_NAT_FLUSH_RULES | MICROS_NET_NAT_FLUSH_ENTRIES)) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((flags & MICROS_NET_NAT_FLUSH_RULES) != 0U) {
            net_zero(state->nat.dnat_rules, sizeof(state->nat.dnat_rules));
        }
        if ((flags & MICROS_NET_NAT_FLUSH_ENTRIES) != 0U) {
            net_zero(state->nat.entries, sizeof(state->nat.entries));
        }
        (void)io;
        return MICROS_VFS_RESULT_OK;
    }
    default:
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
}

/* ---------- Public Snapshots ---------- */

void micros_net_fill_netns_snapshot(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_netns_snapshot *out
)
{
    if (out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (state == NULL || caller_ns >= MICROS_NET_NS_MAX) {
        return;
    }
    out->caller_net_ns = caller_ns;
    uint8_t ncnt = 0U;

    for (uint8_t ns = 0U; ns < MICROS_NET_NS_MAX; ++ns) {
        if (!state->netns[ns].in_use) {
            continue;
        }
        if (caller_ns != 0U && ns != caller_ns) {
            continue;
        }
        struct micros_net_ns_info *ni = &out->namespaces[ncnt++];

        ni->id = ns;
        ni->in_use = 1U;
        ni->iface_count = (ns == 0U) ? 3U : 1U; /* lo + (eth0, wg0 in ns 0) */
        for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
            if (state->veth[v].in_use && state->veth[v].net_ns == ns) {
                ++ni->iface_count;
            }
        }
        for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
            if (state->bridges[b].in_use && state->bridges[b].net_ns == ns) {
                ++ni->iface_count;
            }
        }
        for (size_t s = 0U; s < MICROS_NET_SOCKET_CAPACITY; ++s) {
            if (state->sockets[s].in_use && state->sockets[s].net_ns == ns) {
                ++ni->socket_count;
            }
        }
        for (size_t r = 0U; r < MICROS_NET_ROUTE_CAPACITY; ++r) {
            if (state->ns_routes[ns][r].in_use) {
                ++ni->route_count;
            }
        }
        ni->lo_rx_packets = state->netns[ns].lo_rx_packets;
        ni->lo_tx_packets = state->netns[ns].lo_tx_packets;
    }
    out->ns_count = ncnt;

    uint8_t vcnt = 0U;

    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        const struct micros_net_veth_ep *ep = &state->veth[i];

        if (!ep->in_use) {
            continue;
        }
        if (caller_ns != 0U && ep->net_ns != caller_ns) {
            continue;
        }
        struct micros_net_veth_info *vi = &out->veths[vcnt++];

        vi->slot = i;
        vi->peer_slot = ep->peer_slot;
        vi->net_ns = ep->net_ns;
        vi->link_up = ep->link_up ? 1U : 0U;
        vi->ipv4_prefix_len = ep->ipv4_prefix_len;
        vi->ipv6_prefix_len = ep->ipv6_prefix_len;
        vi->mtu = ep->mtu;
        vi->ipv4_be = ep->ipv4_be;
        vi->netmask_be = ep->netmask_be;
        net_copy(vi->mac, ep->mac, 6U);
        vi->master_bridge = ep->master_bridge;
        net_copy(vi->ipv6, ep->ipv6, 16U);
        net_copy(vi->ipv6_ll, ep->ipv6_ll, 16U);
        ns_copy_name(vi->name, ep->name);
        if (ep->peer_slot < MICROS_NET_VETH_EP_CAPACITY && state->veth[ep->peer_slot].in_use) {
            const struct micros_net_veth_ep *pe = &state->veth[ep->peer_slot];

            vi->peer_net_ns = pe->net_ns;
            vi->peer_link_up = pe->link_up ? 1U : 0U;
            ns_copy_name(vi->peer_name, pe->name);
        }
        vi->rx_packets = ep->rx_packets;
        vi->rx_bytes = ep->rx_bytes;
        vi->rx_drops = ep->rx_drops;
        vi->tx_packets = ep->tx_packets;
        vi->tx_bytes = ep->tx_bytes;
    }
    out->veth_count = vcnt;
}

void micros_net_fill_nat_snapshot(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_nat_snapshot *out
)
{
    if (out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (state == NULL || caller_ns >= MICROS_NET_NS_MAX || !state->netns[caller_ns].in_use) {
        return;
    }
    out->ip_forward = state->netns[caller_ns].ip_forward ? 1U : 0U;
    out->ipv6_forward = state->netns[caller_ns].ipv6_forward ? 1U : 0U;
    out->fwd_packets = state->netns[caller_ns].fwd_packets;
    out->fwd_bytes = state->netns[caller_ns].fwd_bytes;
    out->fwd_drops = state->netns[caller_ns].fwd_drops;
    out->v6_fwd_packets = state->netns[caller_ns].v6_fwd_packets;
    out->v6_fwd_bytes = state->netns[caller_ns].v6_fwd_bytes;
    out->v6_fwd_drops = state->netns[caller_ns].v6_fwd_drops;
    if (caller_ns != 0U) {
        return;
    }
    out->masquerade = state->nat.masquerade ? 1U : 0U;
    out->snat_packets = state->nat.snat_packets;
    out->dnat_packets = state->nat.dnat_packets;
    out->nat_drops = state->nat.nat_drops;

    uint8_t rcnt = 0U;

    for (size_t i = 0U; i < MICROS_NET_DNAT_RULE_CAPACITY; ++i) {
        const struct micros_net_dnat_rule *r = &state->nat.dnat_rules[i];

        if (!r->in_use) {
            continue;
        }
        struct micros_net_dnat_rule_info *ri = &out->dnat_rules[rcnt++];

        ri->id = r->id;
        ri->proto = r->proto;
        ri->ext_port = r->ext_port;
        ri->dst_ip_be = r->dst_ip_be;
        ri->dst_port = r->dst_port;
        ri->packets = r->packets;
        ri->bytes = r->bytes;
    }
    out->dnat_rule_count = rcnt;

    uint8_t ecnt = 0U;

    for (size_t i = 0U; i < MICROS_NET_NAT_ENTRY_CAPACITY; ++i) {
        const struct micros_net_nat_entry *e = &state->nat.entries[i];

        if (!e->in_use || (e->expire_ms != 0U && now_ms >= e->expire_ms)) {
            continue;
        }
        struct micros_net_nat_entry_info *ei = &out->entries[ecnt++];

        ei->id = e->id;
        ei->is_dnat = e->is_dnat ? 1U : 0U;
        ei->proto = e->proto;
        ei->inner_ns = e->inner_ns;
        ei->closing = e->closing ? 1U : 0U;
        ei->orig_src_be = e->orig_src_be;
        ei->orig_dst_be = e->orig_dst_be;
        ei->nat_ip_be = e->nat_ip_be;
        ei->orig_sport = e->orig_sport;
        ei->orig_dport = e->orig_dport;
        ei->nat_port = e->nat_port;
        ei->ttl_ms = (e->expire_ms > now_ms) ? (uint32_t)(e->expire_ms - now_ms) : 0U;
        ei->packets = e->packets;
        ei->bytes = e->bytes;
    }
    out->entry_count = ecnt;
}

void micros_net_fill_bridge_snapshot(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_bridge_snapshot *out
)
{
    if (out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (state == NULL || caller_ns >= MICROS_NET_NS_MAX || !state->netns[caller_ns].in_use) {
        return;
    }
    out->caller_net_ns = caller_ns;
    uint8_t bcnt = 0U;

    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        const struct micros_net_bridge *br = &state->bridges[b];

        if (!br->in_use) {
            continue;
        }
        if (caller_ns != 0U && br->net_ns != caller_ns) {
            continue;
        }
        struct micros_net_bridge_info *bi = &out->bridges[bcnt++];

        bi->slot = b;
        bi->net_ns = br->net_ns;
        bi->link_up = br->link_up ? 1U : 0U;
        bi->ipv4_prefix_len = br->ipv4_prefix_len;
        bi->ipv6_prefix_len = br->ipv6_prefix_len;
        bi->mtu = br->mtu != 0U ? br->mtu : MICROS_NET_MTU_DEFAULT;
        bi->ipv4_be = br->ipv4_be;
        bi->netmask_be = br->netmask_be;
        net_copy(bi->mac, br->mac, 6U);
        net_copy(bi->ipv6, br->ipv6, 16U);
        net_copy(bi->ipv6_ll, br->ipv6_ll, 16U);
        ns_copy_name(bi->name, br->name);
        bi->rx_packets = br->rx_packets;
        bi->rx_bytes = br->rx_bytes;
        bi->rx_drops = br->rx_drops;
        bi->tx_packets = br->tx_packets;
        bi->tx_bytes = br->tx_bytes;
        bi->fdb_hits = br->fdb_hits;
        bi->flood_packets = br->flood_packets;
        for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
            if (state->veth[v].in_use && state->veth[v].master_bridge == b) {
                bi->port_mask |= (UINT32_C(1) << v);
                ++bi->port_count;
            }
        }
        for (size_t f = 0U; f < MICROS_NET_BRIDGE_FDB_CAPACITY; ++f) {
            const struct micros_net_bridge_fdb_entry *fe = &br->fdb[f];

            if (!fe->in_use || now_ms >= fe->last_seen_ms + NET_BRIDGE_FDB_TIMEOUT_MS) {
                continue;
            }
            struct micros_net_bridge_fdb_info *fi = &bi->fdb[bi->fdb_count++];

            net_copy(fi->mac, fe->mac, 6U);
            fi->port_slot = fe->port_slot;
            uint64_t age = now_ms >= fe->last_seen_ms ? (now_ms - fe->last_seen_ms) : 0U;

            fi->age_ms = age > UINT32_MAX ? UINT32_MAX : (uint32_t)age;
        }
    }
    out->bridge_count = bcnt;
}
