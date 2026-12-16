#include "servers/net/net_internal.h"

static bool route_mask_to_prefix(uint32_t mask_be, uint8_t *pfx_out)
{
    uint8_t b[4];

    net_ipv4_to_bytes(mask_be, b);
    uint32_t m = ((uint32_t)b[0] << 24)
        | ((uint32_t)b[1] << 16)
        | ((uint32_t)b[2] << 8)
        | (uint32_t)b[3];

    if (m == 0U) {
        *pfx_out = 0U;
        return true;
    }
    uint32_t inv = ~m;

    if ((inv & (inv + 1U)) != 0U) {
        return false;
    }
    uint8_t pfx = 0U;

    while ((m & UINT32_C(0x80000000)) != 0U) {
        ++pfx;
        m <<= 1;
    }
    *pfx_out = pfx;
    return true;
}

static void route_refresh_cfg_gateway(struct micros_net_state *state)
{
    uint32_t best_gw = 0U;
    uint16_t best_metric = UINT16_MAX;
    bool found = false;

    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
        const struct micros_net_route_entry *r = &state->ns_routes[0][i];

        if (
            r->in_use
            && r->iface == MICROS_NET_IFACE_ETH0
            && r->dest_be == 0U
            && r->mask_be == 0U
            && r->gateway_be != 0U
        ) {
            if (!found || r->metric < best_metric) {
                best_gw = r->gateway_be;
                best_metric = r->metric;
                found = true;
            }
        }
    }
    state->cfg.gateway_v4_be = found ? best_gw : 0U;
}

static bool route_insert_slot(
    struct micros_net_state *state,
    uint8_t ns,
    bool is_system,
    uint8_t iface,
    uint32_t dest_be,
    uint32_t mask_be,
    uint8_t prefix_len,
    uint32_t gateway_be,
    uint16_t metric,
    uint8_t flags
)
{
    if (ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
        if (!state->ns_routes[ns][i].in_use) {
            state->ns_routes[ns][i] = (struct micros_net_route_entry){
                .in_use = true,
                .is_system = is_system,
                .iface = iface,
                .prefix_len = prefix_len,
                .flags = flags,
                .metric = metric,
                .dest_be = dest_be,
                .mask_be = mask_be,
                .gateway_be = gateway_be,
                .use_count = 0U,
            };
            return true;
        }
    }
    return false;
}

static void route6_mask_prefix(uint8_t ip[16], uint8_t prefix_len)
{
    if (prefix_len >= 128U) {
        return;
    }
    size_t full = (size_t)(prefix_len / 8U);
    uint8_t rem = (uint8_t)(prefix_len % 8U);

    if (rem != 0U) {
        ip[full] &= (uint8_t)(0xffU << (8U - rem));
        ++full;
    }
    for (size_t i = full; i < 16U; ++i) {
        ip[i] = 0U;
    }
}

static bool route6_prefix_matches(
    const uint8_t dst[16],
    const uint8_t net[16],
    uint8_t prefix_len
)
{
    if (prefix_len == 0U) {
        return true;
    }
    if (prefix_len > 128U) {
        return false;
    }
    size_t full = (size_t)(prefix_len / 8U);
    uint8_t rem = (uint8_t)(prefix_len % 8U);

    for (size_t i = 0U; i < full; ++i) {
        if (dst[i] != net[i]) {
            return false;
        }
    }
    if (rem != 0U) {
        uint8_t mask = (uint8_t)(0xffU << (8U - rem));

        if ((dst[full] & mask) != (net[full] & mask)) {
            return false;
        }
    }
    return true;
}

static bool route6_insert_slot(
    struct micros_net_state *state,
    uint8_t ns,
    bool is_system,
    uint8_t iface,
    const uint8_t dest[16],
    uint8_t prefix_len,
    const uint8_t gateway[16],
    uint16_t metric,
    uint8_t flags
)
{
    if (ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY; ++i) {
        if (!state->ns_routes_v6[ns][i].in_use) {
            struct micros_net_route6_entry *r = &state->ns_routes_v6[ns][i];

            net_zero(r, sizeof(*r));
            r->in_use = true;
            r->is_system = is_system;
            r->iface = iface;
            r->prefix_len = prefix_len;
            r->flags = flags;
            r->metric = metric;
            net_copy(r->dest, dest, 16U);
            route6_mask_prefix(r->dest, prefix_len);
            if (gateway != NULL) {
                net_copy(r->gateway, gateway, 16U);
            }
            return true;
        }
    }
    return false;
}

static void net_route6_sync_system_ns(struct micros_net_state *state, uint8_t ns)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return;
    }
    bool has_lo = false;
    bool has_user_default = false;

    for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY; ++i) {
        struct micros_net_route6_entry *r = &state->ns_routes_v6[ns][i];

        if (!r->in_use) {
            continue;
        }
        if (r->iface == MICROS_NET_IFACE_LO && r->is_system) {
            has_lo = true;
            continue;
        }
        if (r->is_system) {
            r->in_use = false;
            continue;
        }
        if (ns == 0U && r->prefix_len == 0U) {
            has_user_default = true;
        }
    }
    if (!has_lo) {
        static const uint8_t lo6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};

        (void)route6_insert_slot(
            state, ns, true, MICROS_NET_IFACE_LO, lo6, 128U, NULL, 0U,
            MICROS_NET_RTF_UP | MICROS_NET_RTF_HOST | MICROS_NET_RTF_SYSTEM
        );
    }
    if (ns == 0U) {
        if (!net_ipv6_is_zero(state->cfg.ipv6_global) && state->cfg.ipv6_prefix_len > 0U) {
            uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
                | (state->cfg.ipv6_prefix_len == 128U ? MICROS_NET_RTF_HOST : 0U);

            (void)route6_insert_slot(
                state, 0U, true, MICROS_NET_IFACE_ETH0,
                state->cfg.ipv6_global, state->cfg.ipv6_prefix_len, NULL, 0U, fl
            );
        }
        if (!net_ipv6_is_zero(state->wg.ipv6) && state->wg.ipv6_prefix_len > 0U) {
            uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
                | (state->wg.ipv6_prefix_len == 128U ? MICROS_NET_RTF_HOST : 0U);

            (void)route6_insert_slot(
                state, 0U, true, MICROS_NET_IFACE_WG0,
                state->wg.ipv6, state->wg.ipv6_prefix_len, NULL, 0U, fl
            );
        }
        if (!net_ipv6_is_zero(state->cfg.gateway_v6) && !has_user_default) {
            static const uint8_t zero6[16] = {0};

            (void)route6_insert_slot(
                state, 0U, true, MICROS_NET_IFACE_ETH0, zero6, 0U, state->cfg.gateway_v6, 100U,
                MICROS_NET_RTF_UP | MICROS_NET_RTF_GATEWAY | MICROS_NET_RTF_SYSTEM
            );
        }
    }
    for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
        const struct micros_net_veth_ep *ep = &state->veth[v];

        if (!ep->in_use || ep->net_ns != ns
            || ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY
            || net_ipv6_is_zero(ep->ipv6) || ep->ipv6_prefix_len == 0U) {
            continue;
        }
        uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
            | (ep->ipv6_prefix_len == 128U ? MICROS_NET_RTF_HOST : 0U);

        (void)route6_insert_slot(
            state, ns, true, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + v),
            ep->ipv6, ep->ipv6_prefix_len, NULL, 0U, fl
        );
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        const struct micros_net_bridge *br = &state->bridges[b];

        if (!br->in_use || br->net_ns != ns
            || net_ipv6_is_zero(br->ipv6) || br->ipv6_prefix_len == 0U) {
            continue;
        }
        uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
            | (br->ipv6_prefix_len == 128U ? MICROS_NET_RTF_HOST : 0U);

        (void)route6_insert_slot(
            state, ns, true, (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + b),
            br->ipv6, br->ipv6_prefix_len, NULL, 0U, fl
        );
    }
}

void net_route_clear_ns(struct micros_net_state *state, uint8_t ns)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX) {
        return;
    }
    net_zero(state->ns_routes[ns], sizeof(state->ns_routes[ns]));
    net_zero(state->ns_routes_v6[ns], sizeof(state->ns_routes_v6[ns]));
}

void net_route_remove_iface(struct micros_net_state *state, uint8_t ns, uint8_t iface)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX) {
        return;
    }
    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
        if (state->ns_routes[ns][i].in_use && state->ns_routes[ns][i].iface == iface) {
            state->ns_routes[ns][i].in_use = false;
        }
    }
    for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY; ++i) {
        if (state->ns_routes_v6[ns][i].in_use && state->ns_routes_v6[ns][i].iface == iface) {
            state->ns_routes_v6[ns][i].in_use = false;
        }
    }
}

void net_route_sync_system_ns(struct micros_net_state *state, uint8_t ns)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return;
    }
    bool has_user_default = false;
    bool has_lo = false;

    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
        struct micros_net_route_entry *r = &state->ns_routes[ns][i];

        if (!r->in_use) {
            continue;
        }
        if (r->iface == MICROS_NET_IFACE_LO && r->is_system) {
            has_lo = true;
            continue;
        }
        if (r->is_system && (r->iface == MICROS_NET_IFACE_ETH0
                             || r->iface == MICROS_NET_IFACE_WG0
                             || MICROS_NET_IFACE_IS_VETH(r->iface)
                             || MICROS_NET_IFACE_IS_BRIDGE(r->iface))) {
            r->in_use = false;
            continue;
        }
        if (ns == 0U && !r->is_system && r->iface == MICROS_NET_IFACE_ETH0
            && r->dest_be == 0U && r->mask_be == 0U) {
            has_user_default = true;
        }
    }

    if (!has_lo) {
        (void)route_insert_slot(
            state,
            ns,
            true,
            MICROS_NET_IFACE_LO,
            net_ipv4_make(127U, 0U, 0U, 0U),
            net_ipv4_make(255U, 0U, 0U, 0U),
            8U,
            0U,
            0U,
            MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
        );
    }

    if (ns == 0U) {
        if (state->cfg.ipv4_be != 0U && state->cfg.netmask_be != 0U) {
            uint8_t pfx = 0U;

            if (route_mask_to_prefix(state->cfg.netmask_be, &pfx)) {
                uint32_t net_be = state->cfg.ipv4_be & state->cfg.netmask_be;
                uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
                    | (pfx == 32U ? MICROS_NET_RTF_HOST : 0U);

                (void)route_insert_slot(
                    state, 0U, true, MICROS_NET_IFACE_ETH0,
                    net_be, state->cfg.netmask_be, pfx, 0U, 0U, fl
                );
            }
        }
        if (state->wg.ipv4_be != 0U && state->wg.netmask_be != 0U) {
            uint8_t pfx = 0U;

            if (route_mask_to_prefix(state->wg.netmask_be, &pfx)) {
                uint32_t net_be = state->wg.ipv4_be & state->wg.netmask_be;
                uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
                    | (pfx == 32U ? MICROS_NET_RTF_HOST : 0U);

                (void)route_insert_slot(
                    state, 0U, true, MICROS_NET_IFACE_WG0,
                    net_be, state->wg.netmask_be, pfx, 0U, 0U, fl
                );
            }
        }
        if (state->cfg.gateway_v4_be != 0U && !has_user_default) {
            (void)route_insert_slot(
                state, 0U, true, MICROS_NET_IFACE_ETH0,
                0U, 0U, 0U, state->cfg.gateway_v4_be, 100U,
                MICROS_NET_RTF_UP | MICROS_NET_RTF_GATEWAY | MICROS_NET_RTF_SYSTEM
            );
        }
    }

    for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
        const struct micros_net_veth_ep *ep = &state->veth[v];

        if (!ep->in_use || ep->net_ns != ns
            || ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY
            || ep->ipv4_be == 0U || ep->netmask_be == 0U) {
            continue;
        }
        uint8_t pfx = 0U;

        if (route_mask_to_prefix(ep->netmask_be, &pfx)) {
            uint32_t net_be = ep->ipv4_be & ep->netmask_be;
            uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
                | (pfx == 32U ? MICROS_NET_RTF_HOST : 0U);

            (void)route_insert_slot(
                state, ns, true, (uint8_t)(MICROS_NET_IFACE_VETH_BASE + v),
                net_be, ep->netmask_be, pfx, 0U, 0U, fl
            );
        }
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        const struct micros_net_bridge *br = &state->bridges[b];

        if (!br->in_use || br->net_ns != ns || br->ipv4_be == 0U || br->netmask_be == 0U) {
            continue;
        }
        uint8_t pfx = 0U;

        if (route_mask_to_prefix(br->netmask_be, &pfx)) {
            uint32_t net_be = br->ipv4_be & br->netmask_be;
            uint8_t fl = MICROS_NET_RTF_UP | MICROS_NET_RTF_SYSTEM
                | (pfx == 32U ? MICROS_NET_RTF_HOST : 0U);

            (void)route_insert_slot(
                state, ns, true, (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + b),
                net_be, br->netmask_be, pfx, 0U, 0U, fl
            );
        }
    }
    if (ns == 0U) {
        route_refresh_cfg_gateway(state);
    }
    net_route6_sync_system_ns(state, ns);
}

void net_route_sync_system(struct micros_net_state *state)
{
    net_route_sync_system_ns(state, 0U);
}

void net_route_init(struct micros_net_state *state)
{
    if (state == NULL) {
        return;
    }
    net_zero(state->ns_routes, sizeof(state->ns_routes));
    net_zero(state->ns_routes_v6, sizeof(state->ns_routes_v6));
    net_route_sync_system_ns(state, 0U);
}

static bool route_iface_is_up(const struct micros_net_state *state, uint8_t ns, uint8_t iface)
{
    if (iface == MICROS_NET_IFACE_LO) {
        return true;
    }
    if (iface == MICROS_NET_IFACE_ETH0) {
        return ns == 0U && state->cfg.link_up;
    }
    if (iface == MICROS_NET_IFACE_WG0) {
        return ns == 0U && state->wg.link_up && !state->wg.encapsulating;
    }
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        uint8_t slot = MICROS_NET_IFACE_VETH_SLOT(iface);

        return state->veth[slot].in_use
            && state->veth[slot].net_ns == ns
            && state->veth[slot].link_up
            && state->veth[slot].master_bridge >= MICROS_NET_BRIDGE_CAPACITY;
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        uint8_t slot = MICROS_NET_IFACE_BRIDGE_SLOT(iface);

        return state->bridges[slot].in_use
            && state->bridges[slot].net_ns == ns
            && state->bridges[slot].link_up;
    }
    return false;
}

uint8_t net_route_peek_iface_v4(
    const struct micros_net_state *state,
    uint8_t ns,
    uint32_t dst_be
)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX) {
        return MICROS_NET_IFACE_ANY;
    }
    if (dst_be == UINT32_C(0xffffffff)) {
        return (ns == 0U && state->cfg.link_up) ? MICROS_NET_IFACE_ETH0 : MICROS_NET_IFACE_ANY;
    }
    const struct micros_net_route_entry *best = NULL;

    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
        const struct micros_net_route_entry *r = &state->ns_routes[ns][i];

        if (!r->in_use || (r->flags & MICROS_NET_RTF_UP) == 0U) {
            continue;
        }
        if (!route_iface_is_up(state, ns, r->iface)) {
            continue;
        }
        if ((dst_be & r->mask_be) != r->dest_be) {
            continue;
        }
        if (
            best == NULL
            || r->prefix_len > best->prefix_len
            || (r->prefix_len == best->prefix_len && r->metric < best->metric)
        ) {
            best = r;
        }
    }
    return best != NULL ? best->iface : MICROS_NET_IFACE_ANY;
}

bool net_route_lookup_v4(
    struct micros_net_state *state,
    uint8_t ns,
    uint32_t dst_be,
    uint32_t *next_hop_out,
    uint8_t *iface_out
)
{
    if (state == NULL || next_hop_out == NULL || iface_out == NULL || ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    if (dst_be == UINT32_C(0xffffffff)) {
        if (ns != 0U || !state->cfg.link_up) {
            return false;
        }
        *next_hop_out = UINT32_C(0xffffffff);
        *iface_out = MICROS_NET_IFACE_ETH0;
        return true;
    }

    struct micros_net_route_entry *best = NULL;

    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
        struct micros_net_route_entry *r = &state->ns_routes[ns][i];

        if (!r->in_use || (r->flags & MICROS_NET_RTF_UP) == 0U) {
            continue;
        }
        if (!route_iface_is_up(state, ns, r->iface)) {
            continue;
        }
        if ((dst_be & r->mask_be) != r->dest_be) {
            continue;
        }
        if (
            best == NULL
            || r->prefix_len > best->prefix_len
            || (r->prefix_len == best->prefix_len && r->metric < best->metric)
        ) {
            best = r;
        }
    }
    if (best == NULL) {
        return false;
    }
    ++best->use_count;
    *iface_out = best->iface;
    *next_hop_out = best->gateway_be != 0U ? best->gateway_be : dst_be;
    return true;
}

static uint8_t route6_find_linklocal_iface(
    const struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16]
)
{
    for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
        const struct micros_net_veth_ep *ep = &state->veth[v];

        if (!ep->in_use || ep->net_ns != ns || !ep->link_up) {
            continue;
        }
        uint8_t ps = ep->peer_slot;

        if (ps >= MICROS_NET_VETH_EP_CAPACITY || !state->veth[ps].in_use) {
            continue;
        }
        if (ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
            if (net_eq(dst, state->veth[ps].ipv6_ll, 16U)) {
                if (state->bridges[ep->master_bridge].in_use
                    && state->bridges[ep->master_bridge].link_up) {
                    return (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + ep->master_bridge);
                }
            }
            continue;
        }
        if (net_eq(dst, state->veth[ps].ipv6_ll, 16U)) {
            return (uint8_t)(MICROS_NET_IFACE_VETH_BASE + v);
        }
        uint8_t pbr = state->veth[ps].master_bridge;

        if (pbr < MICROS_NET_BRIDGE_CAPACITY
            && state->bridges[pbr].in_use
            && state->bridges[pbr].link_up) {
            if (net_eq(dst, state->bridges[pbr].ipv6_ll, 16U)) {
                return (uint8_t)(MICROS_NET_IFACE_VETH_BASE + v);
            }
            for (uint8_t q = 0U; q < MICROS_NET_VETH_EP_CAPACITY; ++q) {
                if (q == ps || !state->veth[q].in_use || !state->veth[q].link_up
                    || state->veth[q].master_bridge != pbr) {
                    continue;
                }
                uint8_t qp = state->veth[q].peer_slot;

                if (qp < MICROS_NET_VETH_EP_CAPACITY && state->veth[qp].in_use
                    && net_eq(dst, state->veth[qp].ipv6_ll, 16U)) {
                    return (uint8_t)(MICROS_NET_IFACE_VETH_BASE + v);
                }
            }
        }
    }
    if (ns == 0U && state->cfg.link_up) {
        return MICROS_NET_IFACE_ETH0;
    }
    return MICROS_NET_IFACE_ANY;
}

uint32_t net_iface_mtu(
    const struct micros_net_state *state,
    uint8_t ns,
    uint8_t iface
)
{
    if (state == NULL) {
        return MICROS_NET_MTU_DEFAULT;
    }
    if (iface == MICROS_NET_IFACE_WG0) {
        return state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;
    }
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(iface);

        return state->veth[vs].mtu != 0U ? state->veth[vs].mtu : MICROS_NET_MTU_DEFAULT;
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(iface);

        return state->bridges[bs].mtu != 0U ? state->bridges[bs].mtu : MICROS_NET_MTU_DEFAULT;
    }
    if (iface == MICROS_NET_IFACE_LO) {
        return MICROS_NET_MTU_DEFAULT;
    }
    if (ns == 0U && state->cfg.mtu != 0U) {
        return state->cfg.mtu;
    }
    return MICROS_NET_MTU_DEFAULT;
}

uint8_t net_route6_peek_iface(
    const struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16]
)
{
    if (state == NULL || dst == NULL || ns >= MICROS_NET_NS_MAX) {
        return MICROS_NET_IFACE_ANY;
    }
    if (net_ipv6_is_loopback(dst)) {
        return MICROS_NET_IFACE_LO;
    }
    if (net_ipv6_is_multicast(dst)) {
        return (ns == 0U && state->cfg.link_up) ? MICROS_NET_IFACE_ETH0 : MICROS_NET_IFACE_ANY;
    }
    if (net_ipv6_is_linklocal(dst)) {
        return route6_find_linklocal_iface(state, ns, dst);
    }
    if (ns == 0U && net_wg_is_v6_routed(state, dst)) {
        return MICROS_NET_IFACE_WG0;
    }
    const struct micros_net_route6_entry *best = NULL;

    for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY; ++i) {
        const struct micros_net_route6_entry *r = &state->ns_routes_v6[ns][i];

        if (!r->in_use || (r->flags & MICROS_NET_RTF_UP) == 0U) {
            continue;
        }
        if (!route_iface_is_up(state, ns, r->iface)) {
            continue;
        }
        if (!route6_prefix_matches(dst, r->dest, r->prefix_len)) {
            continue;
        }
        if (
            best == NULL
            || r->prefix_len > best->prefix_len
            || (r->prefix_len == best->prefix_len && r->metric < best->metric)
        ) {
            best = r;
        }
    }
    if (best != NULL) {
        return best->iface;
    }
    if (ns != 0U) {
        uint8_t vslot = 0U;

        if (net_veth_find_v6_egress(state, ns, dst, &vslot)) {
            return (uint8_t)(MICROS_NET_IFACE_VETH_BASE + vslot);
        }
    }
    return MICROS_NET_IFACE_ANY;
}

bool net_route6_lookup(
    struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16],
    uint8_t next_hop_out[16],
    uint8_t *iface_out
)
{
    if (state == NULL || dst == NULL || next_hop_out == NULL || iface_out == NULL
        || ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    if (net_ipv6_is_loopback(dst)) {
        *iface_out = MICROS_NET_IFACE_LO;
        net_copy(next_hop_out, dst, 16U);
        return true;
    }
    if (net_ipv6_is_multicast(dst)) {
        if (ns != 0U || !state->cfg.link_up) {
            return false;
        }
        *iface_out = MICROS_NET_IFACE_ETH0;
        net_copy(next_hop_out, dst, 16U);
        return true;
    }
    if (net_ipv6_is_linklocal(dst)) {
        uint8_t ll_if = route6_find_linklocal_iface(state, ns, dst);

        if (ll_if == MICROS_NET_IFACE_ANY) {
            return false;
        }
        *iface_out = ll_if;
        net_copy(next_hop_out, dst, 16U);
        return true;
    }
    if (ns == 0U && net_wg_is_v6_routed(state, dst)) {
        *iface_out = MICROS_NET_IFACE_WG0;
        net_copy(next_hop_out, dst, 16U);
        return true;
    }
    struct micros_net_route6_entry *best = NULL;

    for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY; ++i) {
        struct micros_net_route6_entry *r = &state->ns_routes_v6[ns][i];

        if (!r->in_use || (r->flags & MICROS_NET_RTF_UP) == 0U) {
            continue;
        }
        if (!route_iface_is_up(state, ns, r->iface)) {
            continue;
        }
        if (!route6_prefix_matches(dst, r->dest, r->prefix_len)) {
            continue;
        }
        if (
            best == NULL
            || r->prefix_len > best->prefix_len
            || (r->prefix_len == best->prefix_len && r->metric < best->metric)
        ) {
            best = r;
        }
    }
    if (best != NULL) {
        ++best->use_count;
        *iface_out = best->iface;
        net_copy(
            next_hop_out,
            !net_ipv6_is_zero(best->gateway) ? best->gateway : dst,
            16U
        );
        return true;
    }
    if (ns != 0U) {
        uint8_t vslot = 0U;

        if (net_veth_find_v6_egress(state, ns, dst, &vslot)) {
            *iface_out = (uint8_t)(MICROS_NET_IFACE_VETH_BASE + vslot);
            net_copy(next_hop_out, dst, 16U);
            return true;
        }
    }
    return false;
}

enum micros_vfs_result net_cfg_iface_set(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
)
{
    uint32_t allowed = MICROS_NET_IFACE_SET_LINK_UP
        | MICROS_NET_IFACE_SET_IPV4
        | MICROS_NET_IFACE_SET_NETMASK
        | MICROS_NET_IFACE_SET_MTU
        | MICROS_NET_IFACE_SET_DNS;
    uint8_t ns = req->caller_net_ns;
    uint8_t iface = net_resolve_iface_name(state, ns, req->ifname, req->u8_a);

    if (iface == MICROS_NET_IFACE_LO) {
        return MICROS_VFS_RESULT_PERM;
    }
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        uint8_t slot = MICROS_NET_IFACE_VETH_SLOT(iface);
        struct micros_net_veth_ep *ep = &state->veth[slot];
        uint32_t v_allowed = MICROS_NET_IFACE_SET_LINK_UP
            | MICROS_NET_IFACE_SET_IPV4
            | MICROS_NET_IFACE_SET_NETMASK
            | MICROS_NET_IFACE_SET_MTU;

        if (!ep->in_use || ep->net_ns != ns) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        if (req->flags == 0U || (req->flags & ~v_allowed) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U && req->u8_b > 1U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U
            && (req->mtu < MICROS_NET_MTU_MIN || req->mtu > MICROS_NET_MTU_MAX)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U
            && (req->ipv4_a == UINT32_C(0xffffffff) || net_ipv4_is_loopback(req->ipv4_a))) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        uint8_t pfx = ep->ipv4_prefix_len;

        if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
            if (req->ipv4_b == 0U || !route_mask_to_prefix(req->ipv4_b, &pfx)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U) {
            ep->link_up = req->u8_b != 0U;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U) {
            ep->mtu = req->mtu;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U) {
            ep->ipv4_be = req->ipv4_a;
            if (ep->netmask_be == 0U && req->ipv4_a != 0U) {
                ep->netmask_be = net_ipv4_make(255U, 255U, 255U, 0U);
                ep->ipv4_prefix_len = 24U;
            }
        }
        if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
            ep->netmask_be = req->ipv4_b;
            ep->ipv4_prefix_len = pfx;
        }
        net_route_sync_system_ns(state, ns);
        return MICROS_VFS_RESULT_OK;
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        uint8_t bslot = MICROS_NET_IFACE_BRIDGE_SLOT(iface);
        struct micros_net_bridge *br = &state->bridges[bslot];
        uint32_t b_allowed = MICROS_NET_IFACE_SET_LINK_UP
            | MICROS_NET_IFACE_SET_IPV4
            | MICROS_NET_IFACE_SET_NETMASK
            | MICROS_NET_IFACE_SET_MTU;

        if (!br->in_use || br->net_ns != ns) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        if (req->flags == 0U || (req->flags & ~b_allowed) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U && req->u8_b > 1U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U
            && (req->mtu < MICROS_NET_MTU_MIN || req->mtu > MICROS_NET_MTU_MAX)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U
            && (req->ipv4_a == UINT32_C(0xffffffff) || net_ipv4_is_loopback(req->ipv4_a))) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        uint8_t pfx = br->ipv4_prefix_len;

        if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
            if (req->ipv4_b == 0U || !route_mask_to_prefix(req->ipv4_b, &pfx)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U) {
            br->link_up = req->u8_b != 0U;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U) {
            br->mtu = req->mtu;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U) {
            br->ipv4_be = req->ipv4_a;
            if (br->netmask_be == 0U && req->ipv4_a != 0U) {
                br->netmask_be = net_ipv4_make(255U, 255U, 255U, 0U);
                br->ipv4_prefix_len = 24U;
            }
        }
        if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
            br->netmask_be = req->ipv4_b;
            br->ipv4_prefix_len = pfx;
        }
        net_route_sync_system_ns(state, ns);
        return MICROS_VFS_RESULT_OK;
    }
    if (ns != 0U) {
        return iface == MICROS_NET_IFACE_ANY ? MICROS_VFS_RESULT_NOT_FOUND : MICROS_VFS_RESULT_PERM;
    }
    if (iface == MICROS_NET_IFACE_WG0) {
        uint32_t wg_allowed = MICROS_NET_IFACE_SET_LINK_UP
            | MICROS_NET_IFACE_SET_IPV4
            | MICROS_NET_IFACE_SET_NETMASK
            | MICROS_NET_IFACE_SET_MTU;

        if (req->flags == 0U || (req->flags & ~wg_allowed) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U && req->u8_b > 1U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U) {
            if (req->mtu < MICROS_NET_MTU_MIN || req->mtu > MICROS_NET_WG_MTU_MAX) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U) {
            if (req->ipv4_a == UINT32_C(0xffffffff) || net_ipv4_is_loopback(req->ipv4_a)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
            uint8_t pfx = 0U;

            if (req->ipv4_b == 0U || !route_mask_to_prefix(req->ipv4_b, &pfx)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        bool wg_ip_changed = false;

        if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U) {
            bool up = req->u8_b != 0U;

            if (state->wg.link_up && !up) {
                for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
                    state->wg.peers[i].staged_len = 0U;
                }
            }
            state->wg.link_up = up;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U) {
            state->wg.mtu = req->mtu;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U) {
            state->wg.ipv4_be = req->ipv4_a;
            if (state->wg.netmask_be == 0U && req->ipv4_a != 0U) {
                state->wg.netmask_be = net_ipv4_make(255U, 255U, 255U, 0U);
            }
            wg_ip_changed = true;
        }
        if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
            state->wg.netmask_be = req->ipv4_b;
            wg_ip_changed = true;
        }
        if (wg_ip_changed) {
            net_route_sync_system(state);
        }
        return MICROS_VFS_RESULT_OK;
    }
    if (iface != MICROS_NET_IFACE_ETH0) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    if (req->flags == 0U || (req->flags & ~allowed) != 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U && req->u8_b > 1U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U) {
        if (req->mtu < MICROS_NET_MTU_MIN || req->mtu > MICROS_NET_MTU_MAX) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
    }
    if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U) {
        if (req->ipv4_a == UINT32_C(0xffffffff) || net_ipv4_is_loopback(req->ipv4_a)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
    }
    if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
        uint8_t pfx = 0U;

        if (req->ipv4_b == 0U || !route_mask_to_prefix(req->ipv4_b, &pfx)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
    }
    if ((req->flags & MICROS_NET_IFACE_SET_DNS) != 0U) {
        if (req->ipv4_c == UINT32_C(0xffffffff)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
    }

    bool ip_changed = false;

    if ((req->flags & MICROS_NET_IFACE_SET_LINK_UP) != 0U) {
        bool up = req->u8_b != 0U;

        if (state->cfg.link_up && !up) {
            for (size_t i = 0; i < MICROS_NET_PENDING_TX_CAPACITY; ++i) {
                state->pending_tx[i].in_use = false;
            }
        }
        state->cfg.link_up = up;
    }
    if ((req->flags & MICROS_NET_IFACE_SET_MTU) != 0U) {
        state->cfg.mtu = req->mtu;
    }
    if ((req->flags & MICROS_NET_IFACE_SET_IPV4) != 0U) {
        state->cfg.ipv4_be = req->ipv4_a;
        ip_changed = true;
    }
    if ((req->flags & MICROS_NET_IFACE_SET_NETMASK) != 0U) {
        state->cfg.netmask_be = req->ipv4_b;
        ip_changed = true;
    }
    if ((req->flags & MICROS_NET_IFACE_SET_DNS) != 0U) {
        state->cfg.dns_v4_be = req->ipv4_c;
    }
    if (ip_changed) {
        /* Static admin configuration supersedes in-flight DHCP negotiation. */
        state->dhcp.phase = MICROS_DHCP_IDLE;
        state->dhcp.next_retry_ms = 0U;
        net_route_sync_system(state);
    }
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result net_cfg_route_add(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
)
{
    uint8_t ns = req->caller_net_ns;
    uint8_t pfx = 0U;
    uint8_t iface = MICROS_NET_IFACE_ANY;

    if (req->ifname[0] != '\0') {
        iface = net_resolve_iface_name(state, ns, req->ifname, MICROS_NET_IFACE_ANY);
    } else if (req->u8_a != MICROS_NET_IFACE_ANY) {
        iface = net_resolve_iface_name(state, ns, NULL, req->u8_a);
    } else if (ns == 0U) {
        iface = MICROS_NET_IFACE_ETH0;
    } else {
        for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
            if (state->veth[v].in_use && state->veth[v].net_ns == ns) {
                iface = (uint8_t)(MICROS_NET_IFACE_VETH_BASE + v);
                break;
            }
        }
    }

    if (
        iface != MICROS_NET_IFACE_ETH0
        && iface != MICROS_NET_IFACE_LO
        && iface != MICROS_NET_IFACE_WG0
        && !MICROS_NET_IFACE_IS_VETH(iface)
        && !MICROS_NET_IFACE_IS_BRIDGE(iface)
    ) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(iface);

        if (!state->veth[vs].in_use || state->veth[vs].net_ns != ns) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(iface);

        if (!state->bridges[bs].in_use || state->bridges[bs].net_ns != ns) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
    }
    if (!route_mask_to_prefix(req->ipv4_b, &pfx)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (req->id_or_pos > UINT16_MAX) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    uint32_t dest_be = req->ipv4_a & req->ipv4_b;
    uint32_t gw_be = req->ipv4_c;

    if ((iface == MICROS_NET_IFACE_LO || iface == MICROS_NET_IFACE_WG0) && gw_be != 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (iface != MICROS_NET_IFACE_LO && net_ipv4_is_loopback(dest_be)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (dest_be == 0U && req->ipv4_b == 0U && gw_be == 0U && iface == MICROS_NET_IFACE_ETH0) {
        /* Default route on eth0 requires a gateway. */
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (gw_be == UINT32_C(0xffffffff) || (gw_be != 0U && net_ipv4_is_loopback(gw_be))) {
        return MICROS_VFS_RESULT_MALFORMED;
    }

    uint16_t metric = (uint16_t)req->id_or_pos;

    /* Reject duplicate route with same (dest, mask, gateway, iface). */
    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
        const struct micros_net_route_entry *r = &state->ns_routes[ns][i];

        if (
            r->in_use
            && r->dest_be == dest_be
            && r->mask_be == req->ipv4_b
            && r->gateway_be == gw_be
            && r->iface == iface
        ) {
            return MICROS_VFS_RESULT_EXISTS;
        }
    }

    uint8_t fl = MICROS_NET_RTF_UP
        | (gw_be != 0U ? MICROS_NET_RTF_GATEWAY : 0U)
        | (pfx == 32U ? MICROS_NET_RTF_HOST : 0U);

    if (!route_insert_slot(state, ns, false, iface, dest_be, req->ipv4_b, pfx, gw_be, metric, fl)) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    if (ns == 0U && dest_be == 0U && req->ipv4_b == 0U) {
        route_refresh_cfg_gateway(state);
    }
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result net_cfg_route_del(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
)
{
    uint8_t ns = req->caller_net_ns;
    uint8_t pfx = 0U;

    if (!route_mask_to_prefix(req->ipv4_b, &pfx)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    uint32_t dest_be = req->ipv4_a & req->ipv4_b;
    bool match_gw = (req->flags & MICROS_NET_ROUTE_DEL_MATCH_GW) != 0U;

    /* Prefer deleting non-system route first, then matching system route. */
    for (int pass = 0; pass < 2; ++pass) {
        bool want_system = (pass == 1);

        for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY; ++i) {
            struct micros_net_route_entry *r = &state->ns_routes[ns][i];

            if (!r->in_use || r->is_system != want_system) {
                continue;
            }
            if (r->dest_be != dest_be || r->mask_be != req->ipv4_b) {
                continue;
            }
            if (match_gw && r->gateway_be != req->ipv4_c) {
                continue;
            }
            if (r->iface == MICROS_NET_IFACE_LO && r->is_system) {
                return MICROS_VFS_RESULT_PERM;
            }
            r->in_use = false;
            if (ns == 0U && dest_be == 0U && req->ipv4_b == 0U) {
                route_refresh_cfg_gateway(state);
            }
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_NOT_FOUND;
}

enum micros_vfs_result net_cfg_route6_add(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
)
{
    uint8_t ns = req->caller_net_ns;
    uint8_t pfx = req->u8_b;
    uint8_t iface = MICROS_NET_IFACE_ANY;

    if (pfx > 128U || req->id_or_pos > UINT16_MAX) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (req->ifname[0] != '\0') {
        iface = net_resolve_iface_name(state, ns, req->ifname, MICROS_NET_IFACE_ANY);
    } else if (req->u8_a != MICROS_NET_IFACE_ANY) {
        iface = net_resolve_iface_name(state, ns, NULL, req->u8_a);
    } else if (ns == 0U) {
        iface = MICROS_NET_IFACE_ETH0;
    } else {
        for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
            if (state->veth[v].in_use && state->veth[v].net_ns == ns
                && state->veth[v].master_bridge >= MICROS_NET_BRIDGE_CAPACITY) {
                iface = (uint8_t)(MICROS_NET_IFACE_VETH_BASE + v);
                break;
            }
        }
    }
    if (
        iface != MICROS_NET_IFACE_ETH0
        && iface != MICROS_NET_IFACE_LO
        && iface != MICROS_NET_IFACE_WG0
        && !MICROS_NET_IFACE_IS_VETH(iface)
        && !MICROS_NET_IFACE_IS_BRIDGE(iface)
    ) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    uint8_t dest[16];
    const uint8_t *gw = req->ip_b;

    net_copy(dest, req->ip_a, 16U);
    route6_mask_prefix(dest, pfx);
    if (!net_ipv6_is_zero(gw) && (net_ipv6_is_loopback(gw) || net_ipv6_is_multicast(gw))) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (iface != MICROS_NET_IFACE_LO && net_ipv6_is_loopback(dest) && pfx == 128U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY; ++i) {
        const struct micros_net_route6_entry *r = &state->ns_routes_v6[ns][i];

        if (r->in_use && r->prefix_len == pfx && r->iface == iface
            && net_eq(r->dest, dest, 16U) && net_eq(r->gateway, gw, 16U)) {
            return MICROS_VFS_RESULT_EXISTS;
        }
    }
    uint8_t fl = MICROS_NET_RTF_UP
        | (!net_ipv6_is_zero(gw) ? MICROS_NET_RTF_GATEWAY : 0U)
        | (pfx == 128U ? MICROS_NET_RTF_HOST : 0U);

    if (!route6_insert_slot(state, ns, false, iface, dest, pfx, gw, (uint16_t)req->id_or_pos, fl)) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result net_cfg_route6_del(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
)
{
    uint8_t ns = req->caller_net_ns;
    uint8_t pfx = req->u8_b;

    if (pfx > 128U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    uint8_t dest[16];
    bool match_gw = (req->flags & MICROS_NET_ROUTE_DEL_MATCH_GW) != 0U;

    net_copy(dest, req->ip_a, 16U);
    route6_mask_prefix(dest, pfx);
    for (int pass = 0; pass < 2; ++pass) {
        bool want_system = (pass == 1);

        for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY; ++i) {
            struct micros_net_route6_entry *r = &state->ns_routes_v6[ns][i];

            if (!r->in_use || r->is_system != want_system || r->prefix_len != pfx) {
                continue;
            }
            if (!net_eq(r->dest, dest, 16U)) {
                continue;
            }
            if (match_gw && !net_eq(r->gateway, req->ip_b, 16U)) {
                continue;
            }
            if (r->iface == MICROS_NET_IFACE_LO && r->is_system) {
                return MICROS_VFS_RESULT_PERM;
            }
            r->in_use = false;
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_NOT_FOUND;
}

enum micros_vfs_result net_cfg_arp_set(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req
)
{
    uint32_t ip_be = req->ipv4_a;
    const uint8_t *mac = req->ip_a;
    bool all_zero = true;

    if (ip_be == 0U || ip_be == UINT32_C(0xffffffff) || net_ipv4_is_loopback(ip_be)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if ((mac[0] & 1U) != 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    for (size_t i = 0; i < 6U; ++i) {
        if (mac[i] != 0U) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) {
        return MICROS_VFS_RESULT_MALFORMED;
    }

    size_t slot = MICROS_NET_ARP_CAPACITY;
    size_t evict = MICROS_NET_ARP_CAPACITY;

    for (size_t i = 0; i < MICROS_NET_ARP_CAPACITY; ++i) {
        if (state->arp[i].valid && state->arp[i].ipv4_be == ip_be) {
            slot = i;
            break;
        }
        if (!state->arp[i].valid && slot == MICROS_NET_ARP_CAPACITY) {
            slot = i;
        } else if (state->arp[i].valid && !state->arp[i].permanent) {
            if (
                evict == MICROS_NET_ARP_CAPACITY
                || state->arp[i].expire_ms < state->arp[evict].expire_ms
            ) {
                evict = i;
            }
        }
    }
    if (slot == MICROS_NET_ARP_CAPACITY) {
        if (evict == MICROS_NET_ARP_CAPACITY) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        slot = evict;
    }
    state->arp[slot].valid = true;
    state->arp[slot].permanent = true;
    state->arp[slot].ipv4_be = ip_be;
    net_copy(state->arp[slot].mac, mac, 6U);
    state->arp[slot].expire_ms = UINT64_MAX;

    /* Flush any pending IPv4 frames waiting for this next-hop MAC. */
    for (size_t i = 0; i < MICROS_NET_PENDING_TX_CAPACITY; ++i) {
        struct micros_net_pending_tx *p = &state->pending_tx[i];

        if (p->in_use && !p->is_ipv6 && p->next_hop_v4_be == ip_be) {
            p->in_use = false;
            if (io != NULL) {
                (void)net_eth_send(state, io, mac, p->ethertype, p->payload, p->payload_len);
            }
        }
    }
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result net_cfg_arp_del(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
)
{
    uint32_t ip_be = req->ipv4_a;

    if (ip_be == 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    for (size_t i = 0; i < MICROS_NET_ARP_CAPACITY; ++i) {
        if (state->arp[i].valid && state->arp[i].ipv4_be == ip_be) {
            state->arp[i].valid = false;
            state->arp[i].permanent = false;
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_NOT_FOUND;
}

enum micros_vfs_result net_cfg_arp_flush(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
)
{
    bool flush_all = (req->flags & MICROS_NET_ARP_FLUSH_ALL) != 0U;

    if ((req->flags & ~MICROS_NET_ARP_FLUSH_ALL) != 0U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    for (size_t i = 0; i < MICROS_NET_ARP_CAPACITY; ++i) {
        if (state->arp[i].valid && (flush_all || !state->arp[i].permanent)) {
            state->arp[i].valid = false;
            state->arp[i].permanent = false;
        }
    }
    return MICROS_VFS_RESULT_OK;
}

void micros_net_fill_route_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_route_snapshot *out
)
{
    if (state == NULL || out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (caller_ns >= MICROS_NET_NS_MAX || !state->netns[caller_ns].in_use) {
        return;
    }
    uint16_t eth_mtu = (uint16_t)(state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT);
    uint16_t wg_mtu = (uint16_t)(state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT);

    /* Emit active routes in table slot order (LPM lookup evaluates full table). */
    for (size_t i = 0; i < MICROS_NET_ROUTE_CAPACITY && out->count < MICROS_NET_ROUTE_CAPACITY; ++i) {
        const struct micros_net_route_entry *r = &state->ns_routes[caller_ns][i];

        if (!r->in_use) {
            continue;
        }
        struct micros_net_route_info *dst = &out->routes[out->count++];

        dst->dest_be = r->dest_be;
        dst->mask_be = r->mask_be;
        dst->gateway_be = r->gateway_be;
        dst->use_count = r->use_count;
        dst->metric = r->metric;
        if (r->iface == MICROS_NET_IFACE_LO) {
            dst->mtu = UINT16_C(65535);
        } else if (r->iface == MICROS_NET_IFACE_WG0) {
            dst->mtu = wg_mtu;
        } else if (MICROS_NET_IFACE_IS_VETH(r->iface)) {
            uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(r->iface);
            uint32_t vm = state->veth[vs].mtu;

            dst->mtu = (uint16_t)(vm != 0U ? vm : MICROS_NET_MTU_DEFAULT);
        } else if (MICROS_NET_IFACE_IS_BRIDGE(r->iface)) {
            uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(r->iface);
            uint32_t bm = state->bridges[bs].mtu;

            dst->mtu = (uint16_t)(bm != 0U ? bm : MICROS_NET_MTU_DEFAULT);
        } else {
            dst->mtu = eth_mtu;
        }
        dst->flags = r->flags;
        if (!route_iface_is_up(state, caller_ns, r->iface)) {
            dst->flags &= (uint8_t)~MICROS_NET_RTF_UP;
        }
        dst->iface = r->iface;
        dst->prefix_len = r->prefix_len;
        dst->reserved = 0U;
    }
}

void micros_net_fill_route_snapshot(
    const struct micros_net_state *state,
    struct micros_net_route_snapshot *out
)
{
    micros_net_fill_route_snapshot_ns(state, 0U, out);
}

void micros_net_fill_route6_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_route6_snapshot *out
)
{
    if (state == NULL || out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (caller_ns >= MICROS_NET_NS_MAX || !state->netns[caller_ns].in_use) {
        return;
    }
    uint16_t eth_mtu = (uint16_t)(state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT);
    uint16_t wg_mtu = (uint16_t)(state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT);

    for (size_t i = 0U; i < MICROS_NET_ROUTE6_CAPACITY && out->count < MICROS_NET_ROUTE6_CAPACITY; ++i) {
        const struct micros_net_route6_entry *r = &state->ns_routes_v6[caller_ns][i];

        if (!r->in_use) {
            continue;
        }
        struct micros_net_route6_info *dst = &out->routes[out->count++];

        net_copy(dst->dest, r->dest, 16U);
        net_copy(dst->gateway, r->gateway, 16U);
        dst->use_count = r->use_count;
        dst->metric = r->metric;
        if (r->iface == MICROS_NET_IFACE_LO) {
            dst->mtu = UINT16_C(65535);
        } else if (r->iface == MICROS_NET_IFACE_WG0) {
            dst->mtu = wg_mtu;
        } else if (MICROS_NET_IFACE_IS_VETH(r->iface)) {
            uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(r->iface);
            uint32_t vm = state->veth[vs].mtu;

            dst->mtu = (uint16_t)(vm != 0U ? vm : MICROS_NET_MTU_DEFAULT);
        } else if (MICROS_NET_IFACE_IS_BRIDGE(r->iface)) {
            uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(r->iface);
            uint32_t bm = state->bridges[bs].mtu;

            dst->mtu = (uint16_t)(bm != 0U ? bm : MICROS_NET_MTU_DEFAULT);
        } else {
            dst->mtu = eth_mtu;
        }
        dst->flags = r->flags;
        if (!route_iface_is_up(state, caller_ns, r->iface)) {
            dst->flags &= (uint8_t)~MICROS_NET_RTF_UP;
        }
        dst->iface = r->iface;
        dst->prefix_len = r->prefix_len;
    }
}
