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

void net_route_clear_ns(struct micros_net_state *state, uint8_t ns)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX) {
        return;
    }
    net_zero(state->ns_routes[ns], sizeof(state->ns_routes[ns]));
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
                             || MICROS_NET_IFACE_IS_VETH(r->iface))) {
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

        if (!ep->in_use || ep->net_ns != ns || ep->ipv4_be == 0U || ep->netmask_be == 0U) {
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
    if (ns == 0U) {
        route_refresh_cfg_gateway(state);
    }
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
            && state->veth[slot].link_up;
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
    ) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(iface);

        if (!state->veth[vs].in_use || state->veth[vs].net_ns != ns) {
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
