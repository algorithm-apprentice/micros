#include "servers/net/net_internal.h"

void net_zero(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0; i < len; ++i) {
        b[i] = 0;
    }
}

void net_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
}

bool net_eq(const void *a, const void *b, size_t len)
{
    const uint8_t *x = a;
    const uint8_t *y = b;

    for (size_t i = 0; i < len; ++i) {
        if (x[i] != y[i]) {
            return false;
        }
    }
    return true;
}

uint32_t net_cksum_add(uint32_t sum, const uint8_t *data, size_t len)
{
    size_t i = 0U;

    while (i + 1U < len) {
        sum += (uint32_t)(((uint32_t)data[i] << 8) | (uint32_t)data[i + 1U]);
        i += 2U;
    }
    if (i < len) {
        sum += (uint32_t)((uint32_t)data[i] << 8);
    }
    return sum;
}

uint16_t net_cksum_finish(uint32_t sum)
{
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xffffU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xffffU);
}

uint16_t net_ipv4_checksum(const uint8_t *hdr, size_t len)
{
    return net_cksum_finish(net_cksum_add(0U, hdr, len));
}

uint16_t net_ipv4_l4_checksum(
    uint32_t src_be,
    uint32_t dst_be,
    uint8_t proto,
    const uint8_t *payload,
    size_t len
)
{
    uint8_t pseudo[12];

    net_ipv4_to_bytes(src_be, &pseudo[0]);
    net_ipv4_to_bytes(dst_be, &pseudo[4]);
    pseudo[8] = 0U;
    pseudo[9] = proto;
    net_wr16(&pseudo[10], (uint16_t)len);
    uint32_t sum = net_cksum_add(0U, pseudo, sizeof(pseudo));

    sum = net_cksum_add(sum, payload, len);
    return net_cksum_finish(sum);
}

uint16_t net_ipv6_l4_checksum(
    const uint8_t src[16],
    const uint8_t dst[16],
    uint8_t next_hdr,
    const uint8_t *payload,
    size_t len
)
{
    uint8_t pseudo[40];

    net_copy(&pseudo[0], src, 16U);
    net_copy(&pseudo[16], dst, 16U);
    net_wr32(&pseudo[32], (uint32_t)len);
    pseudo[36] = 0U;
    pseudo[37] = 0U;
    pseudo[38] = 0U;
    pseudo[39] = next_hdr;
    uint32_t sum = net_cksum_add(0U, pseudo, sizeof(pseudo));

    sum = net_cksum_add(sum, payload, len);
    return net_cksum_finish(sum);
}

bool net_ipv6_is_zero(const uint8_t ip[16])
{
    for (size_t i = 0; i < 16U; ++i) {
        if (ip[i] != 0U) {
            return false;
        }
    }
    return true;
}

bool net_ipv6_is_loopback(const uint8_t ip[16])
{
    for (size_t i = 0; i < 15U; ++i) {
        if (ip[i] != 0U) {
            return false;
        }
    }
    return ip[15] == 1U;
}

bool net_ipv6_is_v4mapped(const uint8_t ip[16])
{
    for (size_t i = 0; i < 10U; ++i) {
        if (ip[i] != 0U) {
            return false;
        }
    }
    return ip[10] == 0xffU && ip[11] == 0xffU;
}

bool net_ipv6_is_linklocal(const uint8_t ip[16])
{
    return ip[0] == 0xfeU && (ip[1] & 0xc0U) == 0x80U;
}

bool net_ipv6_is_multicast(const uint8_t ip[16])
{
    return ip[0] == 0xffU;
}

bool net_ipv4_is_loopback(uint32_t ip_be)
{
    return (ip_be & 0xffU) == 127U;
}

bool net_ipv4_is_local(const struct micros_net_state *state, uint8_t ns, uint32_t ip_be)
{
    if (net_ipv4_is_loopback(ip_be)) {
        return true;
    }
    if (ns == 0U) {
        if ((state->cfg.ipv4_be != 0U && ip_be == state->cfg.ipv4_be)
            || (state->wg.link_up && state->wg.ipv4_be != 0U && ip_be == state->wg.ipv4_be)) {
            return true;
        }
    }
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        const struct micros_net_veth_ep *ep = &state->veth[i];

        if (ep->in_use && ep->net_ns == ns && ep->link_up
            && ep->master_bridge >= MICROS_NET_BRIDGE_CAPACITY
            && ep->ipv4_be != 0U && ep->ipv4_be == ip_be) {
            return true;
        }
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        const struct micros_net_bridge *br = &state->bridges[b];

        if (br->in_use && br->net_ns == ns && br->link_up
            && br->ipv4_be != 0U && br->ipv4_be == ip_be) {
            return true;
        }
    }
    return false;
}

uint32_t net_ipv4_select_src(const struct micros_net_state *state, uint8_t ns, uint32_t dst_be)
{
    if (net_ipv4_is_loopback(dst_be)) {
        return net_ipv4_make(127U, 0U, 0U, 1U);
    }
    uint8_t iface = net_route_peek_iface_v4(state, ns, dst_be);

    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        uint8_t slot = MICROS_NET_IFACE_VETH_SLOT(iface);

        if (state->veth[slot].in_use && state->veth[slot].ipv4_be != 0U) {
            return state->veth[slot].ipv4_be;
        }
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        uint8_t slot = MICROS_NET_IFACE_BRIDGE_SLOT(iface);

        if (state->bridges[slot].in_use && state->bridges[slot].ipv4_be != 0U) {
            return state->bridges[slot].ipv4_be;
        }
    }
    if (ns == 0U) {
        if (
            !state->wg.encapsulating
            && state->wg.link_up
            && state->wg.ipv4_be != 0U
            && iface == MICROS_NET_IFACE_WG0
        ) {
            return state->wg.ipv4_be;
        }
        return state->cfg.ipv4_be;
    }
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        const struct micros_net_veth_ep *ep = &state->veth[i];

        if (ep->in_use && ep->net_ns == ns && ep->link_up
            && ep->master_bridge >= MICROS_NET_BRIDGE_CAPACITY
            && ep->ipv4_be != 0U) {
            return ep->ipv4_be;
        }
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        const struct micros_net_bridge *br = &state->bridges[b];

        if (br->in_use && br->net_ns == ns && br->link_up && br->ipv4_be != 0U) {
            return br->ipv4_be;
        }
    }
    return 0U;
}

bool net_ipv6_is_local(const struct micros_net_state *state, uint8_t ns, const uint8_t ip[16])
{
    if (net_ipv6_is_loopback(ip)) {
        return true;
    }
    if (ns == 0U) {
        if (net_eq(ip, state->cfg.ipv6_ll, 16U)
            || (!net_ipv6_is_zero(state->cfg.ipv6_global) && net_eq(ip, state->cfg.ipv6_global, 16U))
            || (state->wg.link_up && !net_ipv6_is_zero(state->wg.ipv6) && net_eq(ip, state->wg.ipv6, 16U))) {
            return true;
        }
    }
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        const struct micros_net_veth_ep *ep = &state->veth[i];

        if (!ep->in_use || ep->net_ns != ns || !ep->link_up
            || ep->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
            continue;
        }
        if ((!net_ipv6_is_zero(ep->ipv6) && net_eq(ip, ep->ipv6, 16U))
            || (!net_ipv6_is_zero(ep->ipv6_ll) && net_eq(ip, ep->ipv6_ll, 16U))) {
            return true;
        }
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        const struct micros_net_bridge *br = &state->bridges[b];

        if (!br->in_use || br->net_ns != ns || !br->link_up) {
            continue;
        }
        if ((!net_ipv6_is_zero(br->ipv6) && net_eq(ip, br->ipv6, 16U))
            || (!net_ipv6_is_zero(br->ipv6_ll) && net_eq(ip, br->ipv6_ll, 16U))) {
            return true;
        }
    }
    return false;
}

void net_make_v4mapped(uint32_t ip_be, uint8_t out[16])
{
    net_zero(out, 10U);
    out[10] = 0xffU;
    out[11] = 0xffU;
    net_ipv4_to_bytes(ip_be, &out[12]);
}

uint32_t net_extract_v4mapped(const uint8_t ip[16])
{
    return net_ipv4_from_bytes(&ip[12]);
}

void net_make_eui64_linklocal(const uint8_t mac[6], uint8_t out[16])
{
    net_zero(out, 16U);
    out[0] = 0xfeU;
    out[1] = 0x80U;
    out[8] = (uint8_t)(mac[0] ^ 0x02U);
    out[9] = mac[1];
    out[10] = mac[2];
    out[11] = 0xffU;
    out[12] = 0xfeU;
    out[13] = mac[3];
    out[14] = mac[4];
    out[15] = mac[5];
}

void net_ipv6_select_src(
    const struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16],
    uint8_t src_out[16]
)
{
    if (net_ipv6_is_loopback(dst)) {
        net_zero(src_out, 16U);
        src_out[15] = 1U;
        return;
    }
    uint8_t iface = net_route6_peek_iface(state, ns, dst);

    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        const struct micros_net_veth_ep *ep = &state->veth[MICROS_NET_IFACE_VETH_SLOT(iface)];

        if (net_ipv6_is_linklocal(dst) || net_ipv6_is_zero(ep->ipv6)) {
            net_copy(src_out, ep->ipv6_ll, 16U);
        } else {
            net_copy(src_out, ep->ipv6, 16U);
        }
        return;
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        const struct micros_net_bridge *br = &state->bridges[MICROS_NET_IFACE_BRIDGE_SLOT(iface)];

        if (net_ipv6_is_linklocal(dst) || net_ipv6_is_zero(br->ipv6)) {
            net_copy(src_out, br->ipv6_ll, 16U);
        } else {
            net_copy(src_out, br->ipv6, 16U);
        }
        return;
    }
    if (ns == 0U) {
        if (iface == MICROS_NET_IFACE_WG0 && !net_ipv6_is_zero(state->wg.ipv6)) {
            net_copy(src_out, state->wg.ipv6, 16U);
            return;
        }
        if (net_ipv6_is_linklocal(dst) || net_ipv6_is_zero(state->cfg.ipv6_global)) {
            net_copy(src_out, state->cfg.ipv6_ll, 16U);
            return;
        }
        net_copy(src_out, state->cfg.ipv6_global, 16U);
        return;
    }
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        const struct micros_net_veth_ep *ep = &state->veth[i];

        if (ep->in_use && ep->net_ns == ns && ep->link_up
            && ep->master_bridge >= MICROS_NET_BRIDGE_CAPACITY
            && !net_ipv6_is_zero(ep->ipv6)) {
            net_copy(src_out, ep->ipv6, 16U);
            return;
        }
    }
    for (uint8_t b = 0U; b < MICROS_NET_BRIDGE_CAPACITY; ++b) {
        const struct micros_net_bridge *br = &state->bridges[b];

        if (br->in_use && br->net_ns == ns && br->link_up && !net_ipv6_is_zero(br->ipv6)) {
            net_copy(src_out, br->ipv6, 16U);
            return;
        }
    }
    net_zero(src_out, 16U);
}

void net_vqueue_drain(
    struct micros_net_state *state,
    const struct micros_net_io *io
)
{
    if (state == NULL || state->loop_draining || state->loop_count == 0U) {
        return;
    }
    state->loop_draining = true;
    bool prev_wg_deliv = state->wg.delivering;
    uint32_t budget = 64U;

    state->wg.delivering = false;
    while (state->loop_count > 0U && budget > 0U) {
        uint8_t cur = state->loop_head;
        uint16_t clen = state->loop_len[cur];
        bool cv6 = state->loop_is_v6[cur];
        uint8_t cns = state->loop_dst_ns[cur];
        uint8_t cif = state->loop_rx_iface[cur];

        net_copy(state->loop_rx_cur, state->loop_queue[cur], clen);
        state->loop_head = (uint8_t)((state->loop_head + 1U) % MICROS_NET_LOOP_QUEUE_CAPACITY);
        --state->loop_count;
        --budget;
        if (cif == MICROS_NET_IFACE_LO) {
            ++state->netns[cns].lo_rx_packets;
            state->netns[cns].lo_rx_bytes += (uint64_t)clen;
            if (cns == 0U) {
                ++state->stats_lo_rx_packets;
                state->stats_lo_rx_bytes += (uint64_t)clen;
            }
        }
        if (cns >= MICROS_NET_NS_MAX || !state->netns[cns].in_use) {
            continue;
        }
        if (cv6) {
            net_ipv6_rx(state, io, cns, cif, state->loop_rx_cur, clen);
        } else {
            net_ipv4_rx(state, io, cns, cif, state->loop_rx_cur, clen);
        }
    }
    if (state->loop_count > 0U) {
        state->stats_rx_drops += state->loop_count;
        state->loop_count = 0U;
        state->loop_head = 0U;
    }
    state->wg.delivering = prev_wg_deliv;
    state->loop_draining = false;
}

void net_vqueue_deliver(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t dst_ns,
    uint8_t rx_iface,
    bool is_v6,
    const uint8_t *pkt,
    size_t len
)
{
    if (len == 0U || len > MICROS_NET_MTU_DEFAULT || dst_ns >= MICROS_NET_NS_MAX) {
        return;
    }
    if (state->loop_count >= MICROS_NET_LOOP_QUEUE_CAPACITY) {
        ++state->stats_rx_drops;
        return;
    }
    uint8_t idx = (uint8_t)((state->loop_head + state->loop_count)
        % MICROS_NET_LOOP_QUEUE_CAPACITY);

    net_copy(state->loop_queue[idx], pkt, len);
    state->loop_len[idx] = (uint16_t)len;
    state->loop_is_v6[idx] = is_v6;
    state->loop_dst_ns[idx] = dst_ns;
    state->loop_rx_iface[idx] = rx_iface;
    ++state->loop_count;
    if (rx_iface == MICROS_NET_IFACE_LO) {
        ++state->netns[dst_ns].lo_tx_packets;
        state->netns[dst_ns].lo_tx_bytes += (uint64_t)len;
        if (dst_ns == 0U) {
            ++state->stats_lo_tx_packets;
            state->stats_lo_tx_bytes += (uint64_t)len;
        }
    }

    if (state->loop_draining) {
        return;
    }
    net_vqueue_drain(state, io);
}

uint32_t net_make_handle(uint32_t generation, uint16_t slot)
{
    return (generation << 8) | (uint32_t)(slot & 0xffU);
}

struct micros_net_socket *net_lookup_socket(
    struct micros_net_state *state,
    uint32_t handle,
    uint16_t *slot_out
)
{
    uint16_t slot = (uint16_t)(handle & 0xffU);
    uint32_t gen = handle >> 8;

    if (
        state == NULL
        || gen == 0U
        || slot >= MICROS_NET_SOCKET_CAPACITY
        || !state->sockets[slot].in_use
        || state->sockets[slot].owner_closed
        || state->sockets[slot].generation != gen
    ) {
        return NULL;
    }
    if (slot_out != NULL) {
        *slot_out = slot;
    }
    return &state->sockets[slot];
}

const struct micros_net_socket *net_lookup_socket_const(
    const struct micros_net_state *state,
    uint32_t handle
)
{
    uint16_t slot = (uint16_t)(handle & 0xffU);
    uint32_t gen = handle >> 8;

    if (
        state == NULL
        || gen == 0U
        || slot >= MICROS_NET_SOCKET_CAPACITY
        || !state->sockets[slot].in_use
        || state->sockets[slot].owner_closed
        || state->sockets[slot].generation != gen
    ) {
        return NULL;
    }
    return &state->sockets[slot];
}

int16_t net_alloc_socket_slot(struct micros_net_state *state)
{
    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        if (!state->sockets[i].in_use) {
            uint32_t gen = ++state->next_generation;

            if (gen == 0U || gen > UINT32_C(0x00ffffff)) {
                state->next_generation = 1U;
                gen = 1U;
            }
            net_zero(&state->sockets[i], sizeof(state->sockets[i]));
            state->sockets[i].in_use = true;
            state->sockets[i].generation = gen;
            state->sockets[i].parent_slot = -1;
            state->sockets[i].ttl = 64U;
            state->sockets[i].sndbuf = MICROS_NET_TCP_BUF_SIZE;
            state->sockets[i].rcvbuf = MICROS_NET_TCP_BUF_SIZE;
            return (int16_t)i;
        }
    }
    return -1;
}

void net_release_socket_slot(struct micros_net_state *state, uint16_t slot)
{
    if (slot < MICROS_NET_SOCKET_CAPACITY) {
        net_zero(&state->sockets[slot], sizeof(state->sockets[slot]));
    }
}

bool net_port_in_use(
    const struct micros_net_state *state,
    uint8_t ns,
    int16_t ignore_slot,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol,
    uint16_t port,
    const struct micros_net_addr *bind_addr,
    bool reuseaddr,
    bool v6only
)
{
    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        const struct micros_net_socket *s = &state->sockets[i];

        if ((int16_t)i == ignore_slot || !s->in_use || s->net_ns != ns
            || !s->bound || s->local.port != port) {
            continue;
        }
        if (s->sock_type != sock_type || s->protocol != protocol) {
            continue;
        }
        /* Allow reuse when both sockets set SO_REUSEADDR and existing socket is in TIME_WAIT
         * (or when non-overlapping concrete addresses). */
        if (reuseaddr && s->tcp_state == MICROS_TCP_TIME_WAIT) {
            continue;
        }
        if (s->domain == domain) {
            if (domain == MICROS_VFS_AF_INET) {
                uint32_t a = bind_addr != NULL ? net_ipv4_from_bytes(bind_addr->ip) : 0U;
                uint32_t b = net_ipv4_from_bytes(s->local.ip);

                if (a != 0U && b != 0U && a != b) {
                    continue;
                }
            } else {
                if (
                    bind_addr != NULL
                    && !net_ipv6_is_zero(bind_addr->ip)
                    && !net_ipv6_is_zero(s->local.ip)
                    && !net_eq(bind_addr->ip, s->local.ip, 16U)
                ) {
                    continue;
                }
            }
            if (reuseaddr && s->reuseaddr && !s->listening && s->tcp_state != MICROS_TCP_LISTEN) {
                continue;
            }
            return true;
        }
        /* Cross-family conflict only when either IPv6 socket is dual-stack (!v6only). */
        if (
            (s->domain == MICROS_VFS_AF_INET6 && !s->v6only)
            || (domain == MICROS_VFS_AF_INET6 && !v6only)
        ) {
            if (!(reuseaddr && s->reuseaddr)) {
                return true;
            }
        }
    }
    return false;
}

uint16_t net_alloc_ephemeral_port(
    struct micros_net_state *state,
    uint8_t ns,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol
)
{
    uint32_t span = MICROS_NET_EPHEMERAL_MAX - MICROS_NET_EPHEMERAL_MIN + 1U;

    for (uint32_t i = 0; i < span; ++i) {
        uint16_t port = state->next_ephemeral_port;

        if (port < MICROS_NET_EPHEMERAL_MIN) {
            port = MICROS_NET_EPHEMERAL_MIN;
        }
        state->next_ephemeral_port = (port == MICROS_NET_EPHEMERAL_MAX)
            ? MICROS_NET_EPHEMERAL_MIN
            : (uint16_t)(port + 1U);
        if (ns == 0U && net_nat_port_in_use(state, protocol, port)) {
            continue;
        }
        if (!net_port_in_use(state, ns, -1, domain, sock_type, protocol, port, NULL, false, false)) {
            return port;
        }
    }
    return 0U;
}

size_t net_ring_write(
    uint8_t *buf,
    uint16_t *head,
    uint16_t *len,
    size_t cap,
    const uint8_t *src,
    size_t count
)
{
    size_t space = cap - *len;
    size_t n = count < space ? count : space;
    size_t tail = (*head + *len) % cap;

    for (size_t i = 0; i < n; ++i) {
        buf[(tail + i) % cap] = src[i];
    }
    *len = (uint16_t)(*len + n);
    return n;
}

size_t net_ring_read(
    const uint8_t *buf,
    uint16_t *head,
    uint16_t *len,
    size_t cap,
    uint8_t *dst,
    size_t count,
    bool peek
)
{
    size_t n = count < *len ? count : *len;

    for (size_t i = 0; i < n; ++i) {
        dst[i] = buf[(*head + i) % cap];
    }
    if (!peek) {
        *head = (uint16_t)((*head + n) % cap);
        *len = (uint16_t)(*len - n);
    }
    return n;
}

void net_ring_peek_at(
    const uint8_t *buf,
    uint16_t head,
    size_t cap,
    size_t offset,
    uint8_t *dst,
    size_t count
)
{
    for (size_t i = 0; i < count; ++i) {
        dst[i] = buf[(head + offset + i) % cap];
    }
}

void net_ring_drop(uint16_t *head, uint16_t *len, size_t cap, size_t count)
{
    size_t n = count < *len ? count : *len;

    *head = (uint16_t)((*head + n) % cap);
    *len = (uint16_t)(*len - n);
}

bool net_dgram_push(
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    const struct micros_net_addr *src
)
{
    if (
        s->dg_count >= MICROS_NET_DGRAM_QUEUE_MAX
        || len > MICROS_NET_TCP_BUF_SIZE - s->rx_len
    ) {
        return false;
    }
    uint8_t idx = (uint8_t)((s->dg_head + s->dg_count) % MICROS_NET_DGRAM_QUEUE_MAX);

    if (len > 0U) {
        (void)net_ring_write(s->rx_buf, &s->rx_head, &s->rx_len, MICROS_NET_TCP_BUF_SIZE, data, len);
    }
    s->dg_meta[idx].len = (uint16_t)len;
    s->dg_meta[idx].src_family = src->family;
    s->dg_meta[idx].src_port = src->port;
    s->dg_meta[idx].reserved = 0U;
    net_copy(s->dg_meta[idx].src_ip, src->ip, 16U);
    ++s->dg_count;
    return true;
}

void micros_net_init(
    struct micros_net_state *state,
    const uint8_t mac[6]
)
{
    static const uint8_t k_default_v6_global[16] = {
        0xfd, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x15,
    };
    static const uint8_t k_default_v6_gw[16] = {
        0xfd, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02,
    };

    if (state == NULL) {
        return;
    }
    net_zero(state, sizeof(*state));
    state->initialized = true;
    state->next_ephemeral_port = MICROS_NET_EPHEMERAL_MIN;
    state->ipv4_id_seq = 1U;
    state->tcp_isn_seq = UINT32_C(0x10203040);
    state->next_generation = 0U;
    if (mac != NULL) {
        net_copy(state->cfg.mac, mac, 6U);
    } else {
        state->cfg.mac[0] = 0x52U;
        state->cfg.mac[1] = 0x54U;
        state->cfg.mac[2] = 0x00U;
        state->cfg.mac[3] = 0x12U;
        state->cfg.mac[4] = 0x34U;
        state->cfg.mac[5] = 0x56U;
    }
    /* Standard QEMU user-net / test subnet defaults */
    state->cfg.mtu = MICROS_NET_MTU_DEFAULT;
    state->cfg.ipv4_be = net_ipv4_make(10U, 0U, 2U, 15U);
    state->cfg.netmask_be = net_ipv4_make(255U, 255U, 255U, 0U);
    state->cfg.gateway_v4_be = net_ipv4_make(10U, 0U, 2U, 2U);
    state->cfg.dns_v4_be = net_ipv4_make(10U, 0U, 2U, 3U);
    net_make_eui64_linklocal(state->cfg.mac, state->cfg.ipv6_ll);
    net_copy(state->cfg.ipv6_global, k_default_v6_global, 16U);
    state->cfg.ipv6_prefix_len = 64U;
    net_copy(state->cfg.gateway_v6, k_default_v6_gw, 16U);
    state->cfg.link_up = true;
    net_ns_nat_init(state);
    net_route_init(state);
    net_fw_init(state);
    net_wg_init(state);
}

void micros_net_set_ipv4(
    struct micros_net_state *state,
    uint32_t ip_be,
    uint32_t netmask_be,
    uint32_t gateway_be,
    uint32_t dns_be
)
{
    if (state == NULL) {
        return;
    }
    state->cfg.ipv4_be = ip_be;
    state->cfg.netmask_be = netmask_be;
    state->cfg.gateway_v4_be = gateway_be;
    state->cfg.dns_v4_be = dns_be;
    net_route_sync_system(state);
}

void micros_net_set_ipv6(
    struct micros_net_state *state,
    const uint8_t global_addr[16],
    uint8_t prefix_len,
    const uint8_t gateway[16]
)
{
    if (state == NULL) {
        return;
    }
    if (global_addr != NULL) {
        net_copy(state->cfg.ipv6_global, global_addr, 16U);
    }
    state->cfg.ipv6_prefix_len = prefix_len;
    if (gateway != NULL) {
        net_copy(state->cfg.gateway_v6, gateway, 16U);
    }
    net_route_sync_system(state);
}

void micros_net_rx_frame(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t *frame,
    size_t len
)
{
    if (state == NULL || !state->initialized || frame == NULL || len < MICROS_NET_ETH_HEADER_SIZE) {
        return;
    }
    if (!state->cfg.link_up) {
        ++state->stats_rx_drops;
        return;
    }
    ++state->stats_rx_frames;
    state->stats_rx_bytes += (uint64_t)len;
    /* Ignore frames addressed neither to our MAC nor broadcast/multicast. */
    if ((frame[0] & 1U) == 0U && !net_eq(&frame[0], state->cfg.mac, 6U)) {
        return;
    }
    uint16_t ethertype = net_rd16(&frame[12]);
    const uint8_t *payload = frame + MICROS_NET_ETH_HEADER_SIZE;
    size_t payload_len = len - MICROS_NET_ETH_HEADER_SIZE;

    if (ethertype == NET_ETHERTYPE_ARP) {
        net_arp_rx(state, io, payload, payload_len);
    } else if (ethertype == NET_ETHERTYPE_IPV4) {
        net_ipv4_rx(state, io, 0U, MICROS_NET_IFACE_ETH0, payload, payload_len);
    } else if (ethertype == NET_ETHERTYPE_IPV6) {
        net_ipv6_rx(state, io, 0U, MICROS_NET_IFACE_ETH0, payload, payload_len);
    }
}

void micros_net_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;

    if (state == NULL || !state->initialized) {
        return;
    }
    net_l2_tick(state, now_ms);
    net_fw_tick(state, now_ms);
    net_ns_nat_tick(state, now_ms);
    net_wg_tick(state, io);
    net_dhcp_tick(state, io);
    net_tcp_tick(state, io);
}

uint64_t micros_net_next_timeout_ms(
    const struct micros_net_state *state,
    uint64_t now_ms
)
{
    uint64_t earliest = 0U;

    if (state == NULL || !state->initialized) {
        return 0U;
    }
    if (state->dhcp.next_retry_ms != 0U) {
        earliest = state->dhcp.next_retry_ms;
    }
    uint64_t wg_dl = net_wg_next_timeout_ms(state);

    if (wg_dl != 0U && (earliest == 0U || wg_dl < earliest)) {
        earliest = wg_dl;
    }
    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        const struct micros_net_socket *s = &state->sockets[i];

        if (!s->in_use) {
            continue;
        }
        if (s->retrans_deadline_ms != 0U && (earliest == 0U || s->retrans_deadline_ms < earliest)) {
            earliest = s->retrans_deadline_ms;
        }
        if (
            (s->tcp_state == MICROS_TCP_TIME_WAIT
             || (s->tcp_state == MICROS_TCP_FIN_WAIT_2 && s->owner_closed))
            && s->timewait_deadline_ms != 0U
            && (earliest == 0U || s->timewait_deadline_ms < earliest)
        ) {
            earliest = s->timewait_deadline_ms;
        }
    }
    if (earliest == 0U) {
        return 0U;
    }
    return earliest <= now_ms ? 1U : (earliest - now_ms);
}

bool micros_net_consume_readiness_dirty(struct micros_net_state *state)
{
    if (state == NULL || !state->readiness_dirty) {
        return false;
    }
    state->readiness_dirty = false;
    return true;
}

enum micros_vfs_result micros_net_socket_create_ns(
    struct micros_net_state *state,
    uint8_t net_ns,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol,
    bool is_root,
    uint32_t *handle_out
)
{
    uint8_t resolved_proto = protocol;

    if (state == NULL || !state->initialized || handle_out == NULL) {
        return MICROS_VFS_RESULT_STATE;
    }
    if (net_ns >= MICROS_NET_NS_MAX || !state->netns[net_ns].in_use) {
        return MICROS_VFS_RESULT_STATE;
    }
    if (domain != MICROS_VFS_AF_INET && domain != MICROS_VFS_AF_INET6) {
        return MICROS_VFS_RESULT_AF_NO_SUPPORT;
    }
    if (sock_type == MICROS_VFS_SOCK_STREAM) {
        if (protocol != 0U && protocol != MICROS_VFS_IPPROTO_TCP) {
            return MICROS_VFS_RESULT_PROTO_NO_SUPPORT;
        }
        resolved_proto = MICROS_VFS_IPPROTO_TCP;
    } else if (sock_type == MICROS_VFS_SOCK_DGRAM) {
        if (protocol != 0U && protocol != MICROS_VFS_IPPROTO_UDP) {
            return MICROS_VFS_RESULT_PROTO_NO_SUPPORT;
        }
        resolved_proto = MICROS_VFS_IPPROTO_UDP;
    } else if (sock_type == MICROS_VFS_SOCK_RAW) {
        if (!is_root) {
            return MICROS_VFS_RESULT_PERM;
        }
        if (domain == MICROS_VFS_AF_INET) {
            if (
                protocol != MICROS_VFS_IPPROTO_ICMP
                && protocol != MICROS_VFS_IPPROTO_RAW
                && protocol != MICROS_VFS_IPPROTO_UDP
                && protocol != MICROS_VFS_IPPROTO_TCP
            ) {
                return MICROS_VFS_RESULT_PROTO_NO_SUPPORT;
            }
        } else {
            if (
                protocol != MICROS_VFS_IPPROTO_ICMPV6
                && protocol != MICROS_VFS_IPPROTO_RAW
                && protocol != MICROS_VFS_IPPROTO_UDP
                && protocol != MICROS_VFS_IPPROTO_TCP
            ) {
                return MICROS_VFS_RESULT_PROTO_NO_SUPPORT;
            }
        }
    } else {
        return MICROS_VFS_RESULT_SOCKT_NO_SUPPORT;
    }

    int16_t slot = net_alloc_socket_slot(state);

    if (slot < 0) {
        return MICROS_VFS_RESULT_NO_BUFS;
    }
    struct micros_net_socket *s = &state->sockets[slot];

    s->domain = domain;
    s->sock_type = sock_type;
    s->protocol = resolved_proto;
    s->is_root = is_root;
    s->net_ns = net_ns;
    s->hdrincl = (sock_type == MICROS_VFS_SOCK_RAW && resolved_proto == MICROS_VFS_IPPROTO_RAW);
    s->local.family = domain;
    *handle_out = net_make_handle(s->generation, (uint16_t)slot);
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_create(
    struct micros_net_state *state,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol,
    bool is_root,
    uint32_t *handle_out
)
{
    return micros_net_socket_create_ns(state, 0U, domain, sock_type, protocol, is_root, handle_out);
}

enum micros_vfs_result micros_net_socket_close(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle
)
{
    uint16_t slot = 0U;
    struct micros_net_socket *s = net_lookup_socket(state, handle, &slot);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (s->sock_type == MICROS_VFS_SOCK_STREAM) {
        net_tcp_close(state, io, slot);
    } else {
        net_release_socket_slot(state, slot);
    }
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_bind(
    struct micros_net_state *state,
    uint32_t handle,
    const struct micros_net_addr *addr
)
{
    uint16_t slot = 0U;
    struct micros_net_socket *s = net_lookup_socket(state, handle, &slot);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (addr == NULL || addr->family != s->domain) {
        return addr == NULL ? MICROS_VFS_RESULT_MALFORMED : MICROS_VFS_RESULT_AF_NO_SUPPORT;
    }
    if (s->bound) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (s->domain == MICROS_VFS_AF_INET) {
        uint32_t ip_be = net_ipv4_from_bytes(addr->ip);

        if (ip_be != 0U && !net_ipv4_is_local(state, s->net_ns, ip_be)) {
            return MICROS_VFS_RESULT_ADDR_NOT_AVAIL;
        }
    } else {
        if (!net_ipv6_is_zero(addr->ip) && !net_ipv6_is_local(state, s->net_ns, addr->ip)) {
            if (
                s->v6only
                || !net_ipv6_is_v4mapped(addr->ip)
                || !net_ipv4_is_local(state, s->net_ns, net_extract_v4mapped(addr->ip))
            ) {
                return MICROS_VFS_RESULT_ADDR_NOT_AVAIL;
            }
        }
    }
    uint16_t port = addr->port;

    if (s->sock_type != MICROS_VFS_SOCK_RAW) {
        if (port == 0U) {
            port = net_alloc_ephemeral_port(state, s->net_ns, s->domain, s->sock_type, s->protocol);
            if (port == 0U) {
                return MICROS_VFS_RESULT_ADDR_IN_USE;
            }
        } else if (
            net_port_in_use(
                state, s->net_ns, (int16_t)slot, s->domain, s->sock_type, s->protocol,
                port, addr, s->reuseaddr, s->v6only
            )
        ) {
            return MICROS_VFS_RESULT_ADDR_IN_USE;
        }
    }
    net_copy(&s->local, addr, sizeof(s->local));
    s->local.port = port;
    s->bound = true;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_listen(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t backlog
)
{
    uint16_t slot = 0U;
    struct micros_net_socket *s = net_lookup_socket(state, handle, &slot);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (s->sock_type != MICROS_VFS_SOCK_STREAM) {
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    if (s->connected) {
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
    if (backlog == 0U) {
        backlog = 1U;
    }
    if (backlog > MICROS_NET_ACCEPT_BACKLOG_MAX) {
        backlog = MICROS_NET_ACCEPT_BACKLOG_MAX;
    }
    s->backlog = (uint8_t)backlog;
    s->listening = true;
    s->tcp_state = MICROS_TCP_LISTEN;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_accept(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t *new_handle_out,
    struct micros_net_addr *peer_out
)
{
    struct micros_net_socket *ls = net_lookup_socket(state, handle, NULL);

    if (ls == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (ls->sock_type != MICROS_VFS_SOCK_STREAM) {
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    if (ls->tcp_state != MICROS_TCP_LISTEN) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    while (ls->accept_count > 0U) {
        uint32_t ch = ls->accept_queue[ls->accept_head];

        ls->accept_head = (uint8_t)((ls->accept_head + 1U) % MICROS_NET_ACCEPT_BACKLOG_MAX);
        --ls->accept_count;
        struct micros_net_socket *child = net_lookup_socket(state, ch, NULL);

        if (child != NULL) {
            child->parent_slot = -1;
            if (new_handle_out != NULL) {
                *new_handle_out = ch;
            }
            if (peer_out != NULL) {
                net_copy(peer_out, &child->peer, sizeof(*peer_out));
            }
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_AGAIN;
}

enum micros_vfs_result micros_net_socket_connect(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    const struct micros_net_addr *addr,
    bool nonblock
)
{
    struct micros_net_socket *s = net_lookup_socket(state, handle, NULL);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (addr == NULL) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (s->sock_type == MICROS_VFS_SOCK_STREAM) {
        return net_tcp_connect(state, io, s, addr, nonblock);
    }
    /* UDP / RAW connect simply sets or clears default peer address. */
    if (addr->family == MICROS_VFS_AF_UNSPEC) {
        s->connected = false;
        net_zero(&s->peer, sizeof(s->peer));
        return MICROS_VFS_RESULT_OK;
    }
    if (addr->family != s->domain) {
        return MICROS_VFS_RESULT_AF_NO_SUPPORT;
    }
    net_copy(&s->peer, addr, sizeof(s->peer));
    s->connected = true;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    const uint8_t *data,
    size_t len,
    uint32_t flags,
    const struct micros_net_addr *dest_or_null,
    size_t *sent_out
)
{
    struct micros_net_socket *s = net_lookup_socket(state, handle, NULL);

    (void)flags;
    if (sent_out != NULL) {
        *sent_out = 0U;
    }
    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (sent_out == NULL || (len > 0U && data == NULL)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (s->shut_wr) {
        return MICROS_VFS_RESULT_BROKEN_PIPE;
    }
    if (s->sock_type == MICROS_VFS_SOCK_STREAM) {
        return net_tcp_send(state, io, s, data, len, sent_out);
    }
    if (s->sock_type == MICROS_VFS_SOCK_DGRAM) {
        return net_udp_send(state, io, s, data, len, dest_or_null, sent_out);
    }
    if (s->sock_type == MICROS_VFS_SOCK_RAW) {
        return net_raw_send(state, io, s, data, len, dest_or_null, sent_out);
    }
    return MICROS_VFS_RESULT_NOT_SUPPORTED;
}

enum micros_vfs_result micros_net_socket_recv(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    uint8_t *data_out,
    size_t cap,
    uint32_t flags,
    size_t *got_out,
    struct micros_net_addr *src_out,
    uint32_t *out_flags
)
{
    struct micros_net_socket *s = net_lookup_socket(state, handle, NULL);
    bool peek = (flags & MICROS_VFS_MSG_PEEK) != 0U;

    if (got_out != NULL) {
        *got_out = 0U;
    }
    if (out_flags != NULL) {
        *out_flags = 0U;
    }
    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (got_out == NULL || (cap > 0U && data_out == NULL)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (s->sock_type == MICROS_VFS_SOCK_STREAM) {
        if (s->rx_len > 0U) {
            uint16_t prev_wnd = (uint16_t)(MICROS_NET_TCP_BUF_SIZE - s->rx_len);
            size_t got = net_ring_read(
                s->rx_buf, &s->rx_head, &s->rx_len, MICROS_NET_TCP_BUF_SIZE, data_out, cap, peek
            );

            *got_out = got;
            if (src_out != NULL) {
                net_copy(src_out, &s->peer, sizeof(*src_out));
            }
            if (!peek && prev_wnd < MICROS_NET_TCP_MSS_V4 && got > 0U) {
                net_tcp_on_recv_consumed(state, io, s);
            }
            return MICROS_VFS_RESULT_OK;
        }
        if (s->shut_rd) {
            return MICROS_VFS_RESULT_OK;
        }
        if (s->peer_reset) {
            s->peer_reset = false;
            return MICROS_VFS_RESULT_CONN_RESET;
        }
        if (s->rx_eof || s->tcp_state == MICROS_TCP_CLOSE_WAIT || s->tcp_state == MICROS_TCP_CLOSED) {
            return s->connected ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_NOT_CONN;
        }
        if (s->tcp_state != MICROS_TCP_ESTABLISHED && s->tcp_state != MICROS_TCP_FIN_WAIT_1
            && s->tcp_state != MICROS_TCP_FIN_WAIT_2) {
            return MICROS_VFS_RESULT_NOT_CONN;
        }
        return MICROS_VFS_RESULT_AGAIN;
    }

    /* DGRAM / RAW receive */
    if (s->shut_rd) {
        return MICROS_VFS_RESULT_OK;
    }
    if (s->dg_count == 0U) {
        return MICROS_VFS_RESULT_AGAIN;
    }
    struct micros_net_dgram_meta meta = s->dg_meta[s->dg_head];
    size_t copy_len = meta.len < cap ? meta.len : cap;

    if (copy_len > 0U) {
        net_ring_peek_at(s->rx_buf, s->rx_head, MICROS_NET_TCP_BUF_SIZE, 0U, data_out, copy_len);
    }
    if (meta.len > cap && out_flags != NULL) {
        *out_flags |= MICROS_VFS_MSG_TRUNC;
    }
    if (!peek) {
        net_ring_drop(&s->rx_head, &s->rx_len, MICROS_NET_TCP_BUF_SIZE, meta.len);
        s->dg_head = (uint8_t)((s->dg_head + 1U) % MICROS_NET_DGRAM_QUEUE_MAX);
        --s->dg_count;
    }
    if (src_out != NULL) {
        net_zero(src_out, sizeof(*src_out));
        src_out->family = meta.src_family;
        src_out->port = meta.src_port;
        net_copy(src_out->ip, meta.src_ip, 16U);
    }
    *got_out = (flags & MICROS_VFS_MSG_TRUNC) != 0U ? meta.len : copy_len;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_shutdown(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    uint32_t how
)
{
    struct micros_net_socket *s = net_lookup_socket(state, handle, NULL);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (how > MICROS_VFS_SHUT_RDWR) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (s->sock_type == MICROS_VFS_SOCK_STREAM && !s->connected) {
        return MICROS_VFS_RESULT_NOT_CONN;
    }
    if (how == MICROS_VFS_SHUT_RD || how == MICROS_VFS_SHUT_RDWR) {
        s->shut_rd = true;
    }
    if (how == MICROS_VFS_SHUT_WR || how == MICROS_VFS_SHUT_RDWR) {
        if (s->sock_type == MICROS_VFS_SOCK_STREAM) {
            net_tcp_shutdown_wr(state, io, s);
        } else {
            s->shut_wr = true;
        }
    }
    state->readiness_dirty = true;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_getsockname(
    const struct micros_net_state *state,
    uint32_t handle,
    struct micros_net_addr *out
)
{
    const struct micros_net_socket *s = net_lookup_socket_const(state, handle);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (out == NULL) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    net_copy(out, &s->local, sizeof(*out));
    out->family = s->domain;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_getpeername(
    const struct micros_net_state *state,
    uint32_t handle,
    struct micros_net_addr *out
)
{
    const struct micros_net_socket *s = net_lookup_socket_const(state, handle);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (out == NULL) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (!s->connected) {
        return MICROS_VFS_RESULT_NOT_CONN;
    }
    net_copy(out, &s->peer, sizeof(*out));
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result micros_net_socket_getsockopt(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t level,
    uint32_t optname,
    uint32_t opt_val_out[8],
    uint32_t *opt_len_out
)
{
    struct micros_net_socket *s = net_lookup_socket(state, handle, NULL);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    net_zero(opt_val_out, 8U * sizeof(uint32_t));
    *opt_len_out = 4U;

    if (level == MICROS_VFS_SOL_SOCKET) {
        switch (optname) {
        case MICROS_VFS_SO_REUSEADDR:
            opt_val_out[0] = s->reuseaddr ? 1U : 0U;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_BROADCAST:
            opt_val_out[0] = s->broadcast ? 1U : 0U;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_TYPE:
            opt_val_out[0] = s->sock_type;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_DOMAIN:
            opt_val_out[0] = s->domain;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_PROTOCOL:
            opt_val_out[0] = s->protocol;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_ACCEPTCONN:
            opt_val_out[0] = s->listening ? 1U : 0U;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_SNDBUF:
            opt_val_out[0] = s->sndbuf;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_RCVBUF:
            opt_val_out[0] = s->rcvbuf;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_ERROR:
            opt_val_out[0] = (uint32_t)s->so_error;
            s->so_error = 0;
            return MICROS_VFS_RESULT_OK;
        default:
            return MICROS_VFS_RESULT_NO_PROTO_OPT;
        }
    }
    if (level == MICROS_VFS_IPPROTO_TCP && optname == MICROS_VFS_TCP_NODELAY) {
        opt_val_out[0] = s->nodelay ? 1U : 0U;
        return MICROS_VFS_RESULT_OK;
    }
    if (level == MICROS_VFS_IPPROTO_DEFAULT && s->domain == MICROS_VFS_AF_INET) {
        if (optname == MICROS_VFS_IP_TTL) {
            opt_val_out[0] = s->ttl;
            return MICROS_VFS_RESULT_OK;
        }
        if (optname == MICROS_VFS_IP_HDRINCL) {
            opt_val_out[0] = s->hdrincl ? 1U : 0U;
            return MICROS_VFS_RESULT_OK;
        }
    }
    if (level == MICROS_VFS_IPPROTO_IPV6 && s->domain == MICROS_VFS_AF_INET6) {
        if (optname == MICROS_VFS_IPV6_V6ONLY) {
            opt_val_out[0] = s->v6only ? 1U : 0U;
            return MICROS_VFS_RESULT_OK;
        }
        if (optname == MICROS_VFS_IPV6_UNICAST_HOPS) {
            opt_val_out[0] = s->ttl;
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_NO_PROTO_OPT;
}

enum micros_vfs_result micros_net_socket_setsockopt(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t level,
    uint32_t optname,
    const uint32_t opt_val[8],
    uint32_t opt_len
)
{
    struct micros_net_socket *s = net_lookup_socket(state, handle, NULL);

    if (s == NULL) {
        return MICROS_VFS_RESULT_NOT_SOCK;
    }
    if (opt_len < 4U) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (level == MICROS_VFS_SOL_SOCKET) {
        switch (optname) {
        case MICROS_VFS_SO_REUSEADDR:
            s->reuseaddr = opt_val[0] != 0U;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_BROADCAST:
            s->broadcast = opt_val[0] != 0U;
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_SNDBUF:
            s->sndbuf = opt_val[0] < 256U ? 256U : (opt_val[0] > 65536U ? 65536U : opt_val[0]);
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_RCVBUF:
            s->rcvbuf = opt_val[0] < 256U ? 256U : (opt_val[0] > 65536U ? 65536U : opt_val[0]);
            return MICROS_VFS_RESULT_OK;
        case MICROS_VFS_SO_KEEPALIVE:
        case MICROS_VFS_SO_LINGER:
        case MICROS_VFS_SO_RCVTIMEO:
        case MICROS_VFS_SO_SNDTIMEO:
            return MICROS_VFS_RESULT_OK;
        default:
            return MICROS_VFS_RESULT_NO_PROTO_OPT;
        }
    }
    if (level == MICROS_VFS_IPPROTO_TCP && optname == MICROS_VFS_TCP_NODELAY) {
        s->nodelay = opt_val[0] != 0U;
        return MICROS_VFS_RESULT_OK;
    }
    if (level == MICROS_VFS_IPPROTO_DEFAULT && s->domain == MICROS_VFS_AF_INET) {
        if (optname == MICROS_VFS_IP_TTL) {
            if (opt_val[0] == 0U || opt_val[0] > 255U) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
            s->ttl = (uint8_t)opt_val[0];
            return MICROS_VFS_RESULT_OK;
        }
        if (optname == MICROS_VFS_IP_HDRINCL && s->sock_type == MICROS_VFS_SOCK_RAW) {
            s->hdrincl = opt_val[0] != 0U;
            return MICROS_VFS_RESULT_OK;
        }
    }
    if (level == MICROS_VFS_IPPROTO_IPV6 && s->domain == MICROS_VFS_AF_INET6) {
        if (optname == MICROS_VFS_IPV6_V6ONLY) {
            if (s->bound) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
            s->v6only = opt_val[0] != 0U;
            return MICROS_VFS_RESULT_OK;
        }
        if (optname == MICROS_VFS_IPV6_UNICAST_HOPS) {
            if (opt_val[0] > 255U) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
            s->ttl = opt_val[0] == 0U ? 64U : (uint8_t)opt_val[0];
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_NO_PROTO_OPT;
}

uint16_t micros_net_socket_poll_mask(
    const struct micros_net_state *state,
    uint32_t handle
)
{
    const struct micros_net_socket *s = net_lookup_socket_const(state, handle);
    uint16_t mask = 0U;

    if (s == NULL) {
        return MICROS_NET_POLL_ERR;
    }
    if (s->sock_type == MICROS_VFS_SOCK_STREAM) {
        if (s->tcp_state == MICROS_TCP_LISTEN) {
            if (s->accept_count > 0U) {
                mask |= MICROS_NET_POLL_IN;
            }
            return mask;
        }
        if (s->tcp_state == MICROS_TCP_SYN_SENT) {
            return 0U;
        }
        if (s->so_error != 0 || s->peer_reset) {
            mask |= MICROS_NET_POLL_ERR | MICROS_NET_POLL_HUP | MICROS_NET_POLL_IN | MICROS_NET_POLL_OUT;
            return mask;
        }
        if (s->rx_len > 0U || s->rx_eof || s->shut_rd) {
            mask |= MICROS_NET_POLL_IN;
        }
        if (s->rx_eof) {
            mask |= MICROS_NET_POLL_RDHUP;
        }
        if (
            !s->shut_wr
            && !s->fin_queued
            && (s->tcp_state == MICROS_TCP_ESTABLISHED || s->tcp_state == MICROS_TCP_CLOSE_WAIT)
            && s->tx_len < MICROS_NET_TCP_BUF_SIZE
        ) {
            mask |= MICROS_NET_POLL_OUT;
        }
        if (s->tcp_state == MICROS_TCP_CLOSED || s->tcp_state == MICROS_TCP_TIME_WAIT) {
            mask |= MICROS_NET_POLL_HUP | MICROS_NET_POLL_IN;
        }
        return mask;
    }

    /* DGRAM / RAW */
    if (s->dg_count > 0U || s->shut_rd) {
        mask |= MICROS_NET_POLL_IN;
    }
    if (!s->shut_wr) {
        mask |= MICROS_NET_POLL_OUT;
    }
    return mask;
}

void micros_net_fill_poll_snapshot(
    const struct micros_net_state *state,
    struct micros_net_poll_snapshot *out
)
{
    if (state == NULL || out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        const struct micros_net_socket *s = &state->sockets[i];

        if (!s->in_use || s->owner_closed || s->parent_slot >= 0) {
            continue;
        }
        uint32_t h = net_make_handle(s->generation, i);

        out->handles[out->count] = h;
        out->events[out->count] = micros_net_socket_poll_mask(state, h);
        ++out->count;
    }
}

void micros_net_fill_info_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_info_snapshot *out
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
    if (caller_ns == 0U) {
        out->flags = (state->cfg.link_up ? MICROS_NET_SNAP_FLAG_LINK_UP : 0U)
            | (state->dhcp.phase == MICROS_DHCP_BOUND ? MICROS_NET_SNAP_FLAG_DHCP_BOUND : 0U);
        out->mtu = state->cfg.mtu != 0U ? state->cfg.mtu : MICROS_NET_MTU_DEFAULT;
        out->ipv4_be = state->cfg.ipv4_be;
        out->netmask_be = state->cfg.netmask_be;
        out->gateway_v4_be = state->cfg.gateway_v4_be;
        out->dns_v4_be = state->cfg.dns_v4_be;
        net_copy(out->mac, state->cfg.mac, 6U);
        out->ipv6_prefix_len = state->cfg.ipv6_prefix_len;
        net_copy(out->ipv6_ll, state->cfg.ipv6_ll, 16U);
        net_copy(out->ipv6_global, state->cfg.ipv6_global, 16U);
        net_copy(out->gateway_v6, state->cfg.gateway_v6, 16U);
        out->rx_packets = state->stats_rx_frames;
        out->rx_bytes = state->stats_rx_bytes;
        out->rx_drops = state->stats_rx_drops;
        out->tx_packets = state->stats_tx_frames;
        out->tx_bytes = state->stats_tx_bytes;
    }
    out->lo_rx_packets = state->netns[caller_ns].lo_rx_packets;
    out->lo_rx_bytes = state->netns[caller_ns].lo_rx_bytes;
    out->lo_tx_packets = state->netns[caller_ns].lo_tx_packets;
    out->lo_tx_bytes = state->netns[caller_ns].lo_tx_bytes;

    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        const struct micros_net_socket *s = &state->sockets[i];

        if (!s->in_use || s->net_ns != caller_ns) {
            continue;
        }
        /* Hide internal unaccepted backlog children until accept(), and skip closed orphans. */
        if (s->parent_slot >= 0 || (s->owner_closed && s->tcp_state == MICROS_TCP_CLOSED)) {
            continue;
        }
        struct micros_net_socket_info *dst = &out->sockets[out->socket_count++];

        dst->domain = (uint8_t)s->domain;
        dst->sock_type = (uint8_t)s->sock_type;
        dst->protocol = s->protocol;
        dst->tcp_state = (uint8_t)s->tcp_state;
        dst->local_port = s->local.port;
        dst->peer_port = s->peer.port;
        net_copy(dst->local_ip, s->local.ip, 16U);
        net_copy(dst->peer_ip, s->peer.ip, 16U);
        dst->rx_queue = s->rx_len;
        dst->tx_queue = s->tx_len;
        dst->flags = (s->bound ? MICROS_NET_SOCK_INFO_BOUND : 0U)
            | (s->listening ? MICROS_NET_SOCK_INFO_LISTENING : 0U)
            | (s->connected ? MICROS_NET_SOCK_INFO_CONNECTED : 0U)
            | (s->owner_closed ? MICROS_NET_SOCK_INFO_ORPHAN : 0U);
    }

    if (caller_ns == 0U) {
        for (uint16_t i = 0; i < MICROS_NET_ARP_CAPACITY && out->arp_count < MICROS_NET_ARP_SNAP_CAPACITY; ++i) {
            const struct micros_net_arp_entry *e = &state->arp[i];

            if (!e->valid || e->ipv4_be == 0U) {
                continue;
            }
            struct micros_net_arp_info *dst = &out->arp[out->arp_count++];

            dst->ipv4_be = e->ipv4_be;
            net_copy(dst->mac, e->mac, 6U);
            dst->flags = (uint16_t)(
                MICROS_NET_ARP_FLAG_COMPLETE | (e->permanent ? MICROS_NET_ARP_FLAG_PERM : 0U)
            );
            dst->reserved = 0U;
        }
    }
}

void micros_net_fill_info_snapshot(
    const struct micros_net_state *state,
    struct micros_net_info_snapshot *out
)
{
    micros_net_fill_info_snapshot_ns(state, 0U, out);
}

enum micros_vfs_result micros_net_config(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req,
    uint32_t *val_out
)
{
    if (val_out != NULL) {
        *val_out = 0U;
    }
    if (state == NULL || !state->initialized || req == NULL) {
        return MICROS_VFS_RESULT_STATE;
    }
    if (req->version != MICROS_NET_PROTOCOL_VERSION) {
        return MICROS_VFS_RESULT_BAD_VERSION;
    }
    if (req->caller_net_ns >= MICROS_NET_NS_MAX || !state->netns[req->caller_net_ns].in_use) {
        return MICROS_VFS_RESULT_PERM;
    }
    switch (req->cmd) {
    case MICROS_NET_CFG_IFACE_SET:
        return net_cfg_iface_set(state, req);
    case MICROS_NET_CFG_ROUTE_ADD:
        return net_cfg_route_add(state, req);
    case MICROS_NET_CFG_ROUTE_DEL:
        return net_cfg_route_del(state, req);
    case MICROS_NET_CFG_ROUTE6_ADD:
        return net_cfg_route6_add(state, req);
    case MICROS_NET_CFG_ROUTE6_DEL:
        return net_cfg_route6_del(state, req);
    case MICROS_NET_CFG_ARP_SET:
        if (req->caller_net_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        return net_cfg_arp_set(state, io, req);
    case MICROS_NET_CFG_ARP_DEL:
        if (req->caller_net_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        return net_cfg_arp_del(state, req);
    case MICROS_NET_CFG_ARP_FLUSH:
        if (req->caller_net_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        return net_cfg_arp_flush(state, req);
    case MICROS_NET_CFG_FW_SET_STATE:
    case MICROS_NET_CFG_FW_RULE_ADD:
    case MICROS_NET_CFG_FW_RULE_DEL:
    case MICROS_NET_CFG_FW_FLUSH:
    case MICROS_NET_CFG_FW_ZERO:
    case MICROS_NET_CFG_CT_FLUSH:
        return net_cfg_fw_dispatch(state, req, val_out);
    case MICROS_NET_CFG_WG_SET_IFACE:
    case MICROS_NET_CFG_WG_SET_PEER:
    case MICROS_NET_CFG_WG_SET_PEER_PSK:
    case MICROS_NET_CFG_WG_ADD_ALLOWED_IP:
    case MICROS_NET_CFG_WG_DEL_PEER:
    case MICROS_NET_CFG_WG_FLUSH:
        if (req->caller_net_ns != 0U) {
            return MICROS_VFS_RESULT_PERM;
        }
        return net_cfg_wg_dispatch(state, io, req, val_out);
    case MICROS_NET_CFG_NETNS_CREATE:
    case MICROS_NET_CFG_NETNS_DESTROY:
    case MICROS_NET_CFG_VETH_ADD:
    case MICROS_NET_CFG_VETH_DEL:
    case MICROS_NET_CFG_VETH_SET:
    case MICROS_NET_CFG_BRIDGE_ADD:
    case MICROS_NET_CFG_BRIDGE_DEL:
    case MICROS_NET_CFG_BRIDGE_SET:
    case MICROS_NET_CFG_NAT_SET:
    case MICROS_NET_CFG_NAT_DNAT_ADD:
    case MICROS_NET_CFG_NAT_DNAT_DEL:
    case MICROS_NET_CFG_NAT_FLUSH:
        return net_cfg_ns_nat_dispatch(state, io, req, val_out);
    default:
        return MICROS_VFS_RESULT_BAD_TYPE;
    }
}
