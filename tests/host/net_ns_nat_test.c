#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "servers/net/net_core.h"
#include "servers/net/net_internal.h"

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                           \
        }                                                                      \
    } while (0)

struct virt_frame {
    uint8_t src_node;
    size_t len;
    uint8_t bytes[MICROS_NET_ETH_FRAME_MAX];
};

struct virt_lan {
    struct micros_net_state nodes[2];
    uint64_t clock_ms;
    struct virt_frame queue[64];
    size_t q_head;
    size_t q_count;
};

struct node_ctx {
    struct virt_lan *lan;
    uint8_t node_idx;
};

static bool lan_tx(void *ctx_p, const uint8_t *frame, size_t len)
{
    struct node_ctx *c = ctx_p;
    struct virt_lan *lan = c->lan;

    if (len == 0U || len > MICROS_NET_ETH_FRAME_MAX || lan->q_count >= 64U) {
        return false;
    }
    size_t idx = (lan->q_head + lan->q_count) % 64U;

    lan->queue[idx].src_node = c->node_idx;
    lan->queue[idx].len = len;
    memcpy(lan->queue[idx].bytes, frame, len);
    ++lan->q_count;
    return true;
}

static uint64_t lan_now(void *ctx_p)
{
    const struct node_ctx *c = ctx_p;

    return c->lan->clock_ms;
}

static void lan_drain(struct virt_lan *lan, const struct micros_net_io io[2])
{
    uint32_t budget = 256U;

    while (lan->q_count > 0U && budget > 0U) {
        size_t cur = lan->q_head;
        struct virt_frame f = lan->queue[cur];

        lan->q_head = (lan->q_head + 1U) % 64U;
        --lan->q_count;
        --budget;
        uint8_t dst = f.src_node == 0U ? 1U : 0U;

        micros_net_rx_frame(&lan->nodes[dst], &io[dst], f.bytes, f.len);
    }
}

static struct micros_net_addr make_v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    struct micros_net_addr r;

    memset(&r, 0, sizeof(r));
    r.family = MICROS_VFS_AF_INET;
    r.port = port;
    r.ip[0] = a; r.ip[1] = b; r.ip[2] = c; r.ip[3] = d;
    return r;
}

static struct micros_net_addr make_v6(const uint8_t ip[16], uint16_t port)
{
    struct micros_net_addr r;

    memset(&r, 0, sizeof(r));
    r.family = MICROS_VFS_AF_INET6;
    r.port = port;
    memcpy(r.ip, ip, 16U);
    return r;
}

static enum micros_vfs_result cfg_netns(
    struct micros_net_state *st, const struct micros_net_io *io, uint32_t cmd, uint8_t ns
)
{
    struct micros_net_config_req req;

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = cmd;
    req.u8_a = ns;
    return micros_net_config(st, io, &req, NULL);
}

static enum micros_vfs_result cfg_veth_add(
    struct micros_net_state *st, const struct micros_net_io *io,
    const char *na, const char *nb, uint8_t ns_b, uint8_t caller_ns
)
{
    struct micros_net_config_req req;

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_VETH_ADD;
    req.caller_net_ns = caller_ns;
    req.u8_a = 0U;
    req.u8_b = ns_b;
    memcpy(&req.key_a[0], na, strlen(na));
    memcpy(&req.key_a[16], nb, strlen(nb));
    return micros_net_config(st, io, &req, NULL);
}

static enum micros_vfs_result cfg_veth_set_v4(
    struct micros_net_state *st, const struct micros_net_io *io,
    uint8_t caller_ns, const char *name, uint32_t ip_be, uint8_t pfx, bool up
)
{
    struct micros_net_config_req req;

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_VETH_SET;
    req.caller_net_ns = caller_ns;
    req.flags = MICROS_NET_VETH_SET_IPV4 | MICROS_NET_VETH_SET_LINK_UP;
    req.u8_a = up ? 1U : 0U;
    req.u8_b = pfx;
    req.ipv4_a = ip_be;
    memcpy(req.ifname, name, strlen(name));
    return micros_net_config(st, io, &req, NULL);
}

static enum micros_vfs_result cfg_veth_set_v6(
    struct micros_net_state *st, const struct micros_net_io *io,
    uint8_t caller_ns, const char *name, const uint8_t ip6[16], uint8_t pfx
)
{
    struct micros_net_config_req req;

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_VETH_SET;
    req.caller_net_ns = caller_ns;
    req.flags = MICROS_NET_VETH_SET_IPV6;
    req.u8_d = pfx;
    memcpy(req.ip_a, ip6, 16U);
    memcpy(req.ifname, name, strlen(name));
    return micros_net_config(st, io, &req, NULL);
}

static enum micros_vfs_result cfg_route_default(
    struct micros_net_state *st, const struct micros_net_io *io,
    uint8_t caller_ns, uint32_t gw_be, const char *ifname
)
{
    struct micros_net_config_req req;

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_ROUTE_ADD;
    req.caller_net_ns = caller_ns;
    req.ipv4_a = 0U;
    req.ipv4_b = 0U;
    req.ipv4_c = gw_be;
    req.id_or_pos = 100U;
    memcpy(req.ifname, ifname, strlen(ifname));
    return micros_net_config(st, io, &req, NULL);
}

static enum micros_vfs_result cfg_nat_set(
    struct micros_net_state *st, const struct micros_net_io *io,
    uint8_t caller_ns, bool fwd, bool masq
)
{
    struct micros_net_config_req req;

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_NAT_SET;
    req.caller_net_ns = caller_ns;
    req.flags = MICROS_NET_NAT_SET_FORWARD | MICROS_NET_NAT_SET_MASQ;
    req.u8_a = fwd ? 1U : 0U;
    req.u8_b = masq ? 1U : 0U;
    return micros_net_config(st, io, &req, NULL);
}

static void init_two_node_lan(
    struct virt_lan *lan,
    struct node_ctx ctx[2],
    struct micros_net_io io[2]
)
{
    static const uint8_t mac0[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x10};
    static const uint8_t mac1[6] = {0x52, 0x54, 0x00, 0xaa, 0xbb, 0x01};
    static const uint8_t v6_0[16] = {0xfd, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x16};
    static const uint8_t v6_1[16] = {0xfd, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02};

    memset(lan, 0, sizeof(*lan));
    lan->clock_ms = 1000U;
    for (uint8_t i = 0U; i < 2U; ++i) {
        ctx[i].lan = lan;
        ctx[i].node_idx = i;
        io[i].context = &ctx[i];
        io[i].tx_frame = lan_tx;
        io[i].now_ms = lan_now;
    }
    micros_net_init(&lan->nodes[0], mac0);
    micros_net_set_ipv4(
        &lan->nodes[0], net_ipv4_make(10, 0, 2, 16), net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 2), net_ipv4_make(10, 0, 2, 3)
    );
    micros_net_set_ipv6(&lan->nodes[0], v6_0, 64U, v6_1);

    micros_net_init(&lan->nodes[1], mac1);
    micros_net_set_ipv4(
        &lan->nodes[1], net_ipv4_make(10, 0, 2, 2), net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 16), 0U
    );
    micros_net_set_ipv6(&lan->nodes[1], v6_1, 64U, v6_0);
}

static void check_invariants(const struct micros_net_state *st)
{
    CHECK(st->netns[0].in_use);
    for (uint8_t i = 0U; i < MICROS_NET_VETH_EP_CAPACITY; ++i) {
        const struct micros_net_veth_ep *ep = &st->veth[i];
        if (!ep->in_use) {
            continue;
        }
        CHECK(ep->net_ns < MICROS_NET_NS_MAX && st->netns[ep->net_ns].in_use);
        CHECK(ep->peer_slot < MICROS_NET_VETH_EP_CAPACITY && ep->peer_slot != i);
        CHECK(st->veth[ep->peer_slot].in_use);
        CHECK(st->veth[ep->peer_slot].peer_slot == i);
        CHECK(ep->name[0] != '\0');
    }
    for (size_t i = 0U; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        if (st->sockets[i].in_use) {
            CHECK(st->sockets[i].net_ns < MICROS_NET_NS_MAX);
            CHECK(st->netns[st->sockets[i].net_ns].in_use);
        }
    }
}

static void test_netns_isolation_and_veth(void)
{
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];

    /* 1. Create netns 1 and netns 2; bind port 8080 simultaneously in all 3 namespaces! */
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 2U) == MICROS_VFS_RESULT_OK);

    uint32_t l0 = 0U, l1 = 0U, l2 = 0U;
    struct micros_net_addr any8080 = make_v4(0, 0, 0, 0, 8080);

    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &l0) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &l1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &l2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, l0, &any8080) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, l1, &any8080) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, l2, &any8080) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(host, l0, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(host, l1, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(host, l2, 4U) == MICROS_VFS_RESULT_OK);

    /* Loopback connect in netns 1 lands ONLY on l1, never l0 or l2! */
    uint32_t c1 = 0U, a1 = 0U;
    struct micros_net_addr lo8080 = make_v4(127, 0, 0, 1, 8080);
    struct micros_net_addr peer_a;

    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &c1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(host, &io[0], c1, &lo8080, false) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_accept(host, l0, &a1, &peer_a) == MICROS_VFS_RESULT_AGAIN);
    CHECK(micros_net_socket_accept(host, l2, &a1, &peer_a) == MICROS_VFS_RESULT_AGAIN);
    CHECK(micros_net_socket_accept(host, l1, &a1, &peer_a) == MICROS_VFS_RESULT_OK);

    size_t sent = 0U, got = 0U;
    uint8_t buf[32] = {0};

    CHECK(micros_net_socket_send(host, &io[0], c1, (const uint8_t *)"NS1_LO", 6U, 0U, NULL, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], a1, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 6U && memcmp(buf, "NS1_LO", 6U) == 0);
    CHECK(micros_net_socket_close(host, &io[0], c1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], a1) == MICROS_VFS_RESULT_OK);

    /* Unrouted connect to external 10.0.2.2 in netns 1 fails immediately with NET_UNREACH. */
    uint32_t c_unr = 0U;
    struct micros_net_addr ext80 = make_v4(10, 0, 2, 2, 80);

    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &c_unr) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(host, &io[0], c_unr, &ext80, false) == MICROS_VFS_RESULT_NET_UNREACH);
    CHECK(micros_net_socket_close(host, &io[0], c_unr) == MICROS_VFS_RESULT_OK);

    /* Snapshot scoping: netns 1 sees only its own sockets (l1 + TIME_WAIT c1), zero host eth0/arp/nat. */
    struct micros_net_info_snapshot isnap;
    struct micros_net_info_snapshot isnap2;
    struct micros_net_nat_snapshot nsnap;

    micros_net_fill_info_snapshot_ns(host, 1U, &isnap);
    CHECK(isnap.ipv4_be == 0U && isnap.arp_count == 0U && isnap.socket_count == 2U);
    micros_net_fill_info_snapshot_ns(host, 2U, &isnap2);
    CHECK(isnap2.ipv4_be == 0U && isnap2.arp_count == 0U && isnap2.socket_count == 1U);
    micros_net_fill_nat_snapshot(host, 1U, lan->clock_ms, &nsnap);
    CHECK(nsnap.ip_forward == 0U && nsnap.dnat_rule_count == 0U);

    /* 2. veth pair: "eth0" reserved in ns 0, allowed in ns 1! */
    CHECK(cfg_veth_add(host, &io[0], "eth0", "veth0p", 1U, 0U) == MICROS_VFS_RESULT_EXISTS);
    CHECK(cfg_veth_add(host, &io[0], "veth0", "eth0", 1U, 1U) == MICROS_VFS_RESULT_PERM);
    CHECK(cfg_veth_add(host, &io[0], "veth0", "eth0", 1U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 0U, "veth0", net_ipv4_make(10, 201, 1, 1), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 1U, "eth0", net_ipv4_make(10, 201, 1, 2), 24U, true) == MICROS_VFS_RESULT_OK);

    /* Cross-namespace TCPv4 over veth0 <-> eth0 */
    uint32_t ch0 = 0U, ah1 = 0U;
    struct micros_net_addr ns1_8080 = make_v4(10, 201, 1, 2, 8080);

    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &ch0) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(host, &io[0], ch0, &ns1_8080, false) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_accept(host, l1, &ah1, &peer_a) == MICROS_VFS_RESULT_OK);
    CHECK(net_ipv4_from_bytes(peer_a.ip) == net_ipv4_make(10, 201, 1, 1));
    CHECK(micros_net_socket_send(host, &io[0], ch0, (const uint8_t *)"VETH_V4", 7U, 0U, NULL, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], ah1, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 7U && memcmp(buf, "VETH_V4", 7U) == 0);
    CHECK(micros_net_socket_close(host, &io[0], ch0) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], ah1) == MICROS_VFS_RESULT_OK);

    /* Cross-namespace UDPv6 over veth0 <-> eth0 */
    static const uint8_t v6_h[16] = {0xfd, 0x01, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    static const uint8_t v6_c[16] = {0xfd, 0x01, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};

    CHECK(cfg_veth_set_v6(host, &io[0], 0U, "veth0", v6_h, 64U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v6(host, &io[0], 1U, "eth0", v6_c, 64U) == MICROS_VFS_RESULT_OK);

    uint32_t u6_s = 0U, u6_c = 0U;
    struct micros_net_addr u6_bind = make_v6(v6_c, 9006);

    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &u6_s) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, u6_s, &u6_bind) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &u6_c) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], u6_c, (const uint8_t *)"VETH_V6", 7U, 0U, &u6_bind, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], u6_s, buf, sizeof(buf), 0U, &got, &peer_a, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 7U && memcmp(buf, "VETH_V6", 7U) == 0 && memcmp(peer_a.ip, v6_h, 16U) == 0);
    CHECK(micros_net_socket_close(host, &io[0], u6_s) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], u6_c) == MICROS_VFS_RESULT_OK);

    /* Non-root netns cannot delete cross-ns veth or configure NAT */
    struct micros_net_config_req dreq;
    memset(&dreq, 0, sizeof(dreq));
    dreq.version = MICROS_NET_PROTOCOL_VERSION;
    dreq.cmd = MICROS_NET_CFG_VETH_DEL;
    dreq.caller_net_ns = 1U;
    memcpy(dreq.ifname, "eth0", 4U);
    CHECK(micros_net_config(host, &io[0], &dreq, NULL) == MICROS_VFS_RESULT_PERM);
    CHECK(cfg_nat_set(host, &io[0], 1U, true, true) == MICROS_VFS_RESULT_PERM);

    /* 3. Inter-container L3 forwarding (netns 1 <-> netns 2 via netns 0) + TTL=1 ICMP Time Exceeded */
    CHECK(cfg_veth_add(host, &io[0], "veth1", "eth0", 2U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 0U, "veth1", net_ipv4_make(10, 201, 2, 1), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 2U, "eth0", net_ipv4_make(10, 201, 2, 2), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_route_default(host, &io[0], 1U, net_ipv4_make(10, 201, 1, 1), "eth0") == MICROS_VFS_RESULT_OK);
    CHECK(cfg_route_default(host, &io[0], 2U, net_ipv4_make(10, 201, 2, 1), "eth0") == MICROS_VFS_RESULT_OK);

    /* With ip_forward=0, container1 -> container2 UDP is dropped */
    uint32_t cu1 = 0U, cu2 = 0U;
    struct micros_net_addr ns2_9000 = make_v4(10, 201, 2, 2, 9000);

    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &cu2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, cu2, &ns2_9000) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &cu1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], cu1, (const uint8_t *)"DROPME", 6U, 0U, &ns2_9000, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], cu2, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_AGAIN);

    /* Enable ip_forward=1 -> container1 -> container2 succeeds with real IP 10.201.1.2! */
    CHECK(cfg_nat_set(host, &io[0], 0U, true, false) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], cu1, (const uint8_t *)"C1_TO_C2", 8U, 0U, &ns2_9000, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], cu2, buf, sizeof(buf), 0U, &got, &peer_a, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 8U && memcmp(buf, "C1_TO_C2", 8U) == 0);
    CHECK(net_ipv4_from_bytes(peer_a.ip) == net_ipv4_make(10, 201, 1, 2));

    /* TTL=1 forwarded packet triggers ICMP Time Exceeded back to netns 1 raw ICMP socket! */
    uint32_t raw_icmp = 0U;
    uint32_t opt_ttl[8] = {1U};

    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMP, true, &raw_icmp) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_setsockopt(host, cu1, MICROS_VFS_IPPROTO_DEFAULT, MICROS_VFS_IP_TTL, opt_ttl, 4U) == MICROS_VFS_RESULT_OK);
    uint64_t drops_before = host->nat.fwd_drops;
    CHECK(micros_net_socket_send(host, &io[0], cu1, (const uint8_t *)"TTL1", 4U, 0U, &ns2_9000, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(host->nat.fwd_drops == drops_before + 1U);
    CHECK(micros_net_socket_recv(host, &io[0], cu2, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_AGAIN);
    uint8_t icmp_rx[128] = {0};
    CHECK(micros_net_socket_recv(host, &io[0], raw_icmp, icmp_rx, sizeof(icmp_rx), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got >= 28U && icmp_rx[20] == NET_ICMP_TIME_EXCEEDED && icmp_rx[21] == 0U);

    /* Destroy netns 1 and netns 2 -> verify full automatic cleanup! */
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], l0) == MICROS_VFS_RESULT_OK);
    check_invariants(host);
    for (uint8_t v = 0U; v < MICROS_NET_VETH_EP_CAPACITY; ++v) {
        CHECK(!host->veth[v].in_use);
    }
    for (size_t s = 0U; s < MICROS_NET_SOCKET_CAPACITY; ++s) {
        if (host->sockets[s].in_use) {
            CHECK(host->sockets[s].net_ns == 0U && host->sockets[s].tcp_state == MICROS_TCP_TIME_WAIT);
        }
    }
    lan->clock_ms += 5000U;
    micros_net_tick(host, &io[0]);
    for (size_t s = 0U; s < MICROS_NET_SOCKET_CAPACITY; ++s) {
        CHECK(!host->sockets[s].in_use);
    }
    free(lan);
}

static void test_stateful_snat_and_dnat(void)
{
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];
    struct micros_net_state *ext = &lan->nodes[1];

    /* Create netns 1 with veth0 (10.201.1.1/24) <-> eth0 (10.201.1.2/24), default gw 10.201.1.1 */
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth0", "eth0", 1U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 0U, "veth0", net_ipv4_make(10, 201, 1, 1), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 1U, "eth0", net_ipv4_make(10, 201, 1, 2), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_route_default(host, &io[0], 1U, net_ipv4_make(10, 201, 1, 1), "eth0") == MICROS_VFS_RESULT_OK);
    CHECK(cfg_nat_set(host, &io[0], 0U, true, true) == MICROS_VFS_RESULT_OK);

    /* 1. SNAT TCP: container (10.201.1.2) -> external peer (10.0.2.2:8080) */
    uint32_t ext_l = 0U, ct_c = 0U, ext_a = 0U;
    struct micros_net_addr ext8080 = make_v4(10, 0, 2, 2, 8080);
    struct micros_net_addr seen_peer;

    CHECK(micros_net_socket_create(ext, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &ext_l) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(ext, ext_l, &ext8080) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(ext, ext_l, 4U) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &ct_c) == MICROS_VFS_RESULT_OK);
    enum micros_vfs_result cr = micros_net_socket_connect(host, &io[0], ct_c, &ext8080, false);
    CHECK(cr == MICROS_VFS_RESULT_AGAIN || cr == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_accept(ext, ext_l, &ext_a, &seen_peer) == MICROS_VFS_RESULT_OK);
    /* External peer MUST see host eth0's masqueraded IP 10.0.2.16 and SNAT port >= 56000! */
    CHECK(net_ipv4_from_bytes(seen_peer.ip) == net_ipv4_make(10, 0, 2, 16));
    CHECK(seen_peer.port >= 56000U);

    size_t sent = 0U, got = 0U;
    uint8_t buf[64] = {0};

    CHECK(micros_net_socket_send(host, &io[0], ct_c, (const uint8_t *)"SNAT_PING", 9U, 0U, NULL, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_recv(ext, &io[1], ext_a, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 9U && memcmp(buf, "SNAT_PING", 9U) == 0);
    CHECK(micros_net_socket_send(ext, &io[1], ext_a, (const uint8_t *)"SNAT_PONG", 9U, 0U, NULL, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_recv(host, &io[0], ct_c, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 9U && memcmp(buf, "SNAT_PONG", 9U) == 0);

    CHECK(micros_net_socket_close(host, &io[0], ct_c) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(ext, &io[1], ext_a) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);

    /* 2. SNAT UDP + ICMP Echo from container -> external 10.0.2.2 */
    uint32_t ext_u = 0U, ct_u = 0U, ct_icmp = 0U;
    struct micros_net_addr ext7777 = make_v4(10, 0, 2, 2, 7777);

    CHECK(micros_net_socket_create(ext, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &ext_u) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(ext, ext_u, &ext7777) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &ct_u) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], ct_u, (const uint8_t *)"UDP_SNAT", 8U, 0U, &ext7777, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_recv(ext, &io[1], ext_u, buf, sizeof(buf), 0U, &got, &seen_peer, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 8U && memcmp(buf, "UDP_SNAT", 8U) == 0 && net_ipv4_from_bytes(seen_peer.ip) == net_ipv4_make(10, 0, 2, 16));
    CHECK(micros_net_socket_send(ext, &io[1], ext_u, (const uint8_t *)"UDP_BACK", 8U, 0U, &seen_peer, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_recv(host, &io[0], ct_u, buf, sizeof(buf), 0U, &got, &seen_peer, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 8U && memcmp(buf, "UDP_BACK", 8U) == 0 && net_ipv4_from_bytes(seen_peer.ip) == net_ipv4_make(10, 0, 2, 2));

    /* ICMP Echo Request -> Reply via SNAT */
    uint8_t echo[12] = {NET_ICMP_ECHO_REQUEST, 0, 0, 0, 0x00, 0x2a, 0x00, 0x01, 'M', 'I', 'C', 'R'};
    net_wr16(&echo[2], net_ipv4_checksum(echo, sizeof(echo)));
    struct micros_net_addr ext_ip = make_v4(10, 0, 2, 2, 0);

    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMP, true, &ct_icmp) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], ct_icmp, echo, sizeof(echo), 0U, &ext_ip, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_recv(host, &io[0], ct_icmp, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 20U + sizeof(echo) && buf[20] == NET_ICMP_ECHO_REPLY && net_rd16(&buf[24]) == 0x002aU);

    /* 3. DNAT TCP & UDP port forwarding: 10.0.2.16:18080 -> 10.201.1.2:8080 */
    struct micros_net_config_req dnat;
    memset(&dnat, 0, sizeof(dnat));
    dnat.version = MICROS_NET_PROTOCOL_VERSION;
    dnat.cmd = MICROS_NET_CFG_NAT_DNAT_ADD;
    dnat.u8_a = MICROS_VFS_IPPROTO_TCP;
    dnat.u16_a = 18080U;
    dnat.ipv4_a = net_ipv4_make(10, 201, 1, 2);
    dnat.u16_b = 8080U;
    CHECK(micros_net_config(host, &io[0], &dnat, NULL) == MICROS_VFS_RESULT_OK);
    /* Duplicate rejected */
    CHECK(micros_net_config(host, &io[0], &dnat, NULL) == MICROS_VFS_RESULT_EXISTS);

    uint32_t ct_l = 0U, ext_c = 0U, ct_a = 0U;
    struct micros_net_addr ct8080 = make_v4(0, 0, 0, 0, 8080);
    struct micros_net_addr host18080 = make_v4(10, 0, 2, 16, 18080);

    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &ct_l) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, ct_l, &ct8080) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(host, ct_l, 4U) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(ext, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &ext_c) == MICROS_VFS_RESULT_OK);
    cr = micros_net_socket_connect(ext, &io[1], ext_c, &host18080, false);
    CHECK(cr == MICROS_VFS_RESULT_AGAIN || cr == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_accept(host, ct_l, &ct_a, &seen_peer) == MICROS_VFS_RESULT_OK);
    CHECK(net_ipv4_from_bytes(seen_peer.ip) == net_ipv4_make(10, 0, 2, 2));

    CHECK(micros_net_socket_send(ext, &io[1], ext_c, (const uint8_t *)"DNAT_REQ", 8U, 0U, NULL, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_recv(host, &io[0], ct_a, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 8U && memcmp(buf, "DNAT_REQ", 8U) == 0);
    CHECK(micros_net_socket_send(host, &io[0], ct_a, (const uint8_t *)"DNAT_OK!", 8U, 0U, NULL, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan, io);
    CHECK(micros_net_socket_recv(ext, &io[1], ext_c, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 8U && memcmp(buf, "DNAT_OK!", 8U) == 0);

    /* Verify NAT snapshot counters & timeout expiration */
    struct micros_net_nat_snapshot nsnap;
    micros_net_fill_nat_snapshot(host, 0U, lan->clock_ms, &nsnap);
    CHECK(nsnap.ip_forward == 1U && nsnap.masquerade == 1U);
    CHECK(nsnap.snat_packets >= 4U && nsnap.dnat_packets >= 4U && nsnap.dnat_rule_count == 1U);
    CHECK(nsnap.entry_count >= 3U);

    lan->clock_ms += 120000U;
    micros_net_tick(host, &io[0]);
    micros_net_fill_nat_snapshot(host, 0U, lan->clock_ms, &nsnap);
    CHECK(nsnap.entry_count == 0U);

    /* Delete DNAT rule and flush */
    memset(&dnat, 0, sizeof(dnat));
    dnat.version = MICROS_NET_PROTOCOL_VERSION;
    dnat.cmd = MICROS_NET_CFG_NAT_DNAT_DEL;
    dnat.id_or_pos = 1U;
    CHECK(micros_net_config(host, &io[0], &dnat, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_config(host, &io[0], &dnat, NULL) == MICROS_VFS_RESULT_NOT_FOUND);

    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    check_invariants(host);
    free(lan);
}

static uint32_t prng_next(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void test_randomized_netns_nat_model(void)
{
    const uint32_t seed = UINT32_C(0x5a170251);
    uint32_t rng = seed;
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];
    uint32_t handles[8] = {0};

    for (uint32_t step = 0U; step < 1000U; ++step) {
        uint32_t op = prng_next(&rng) % 10U;
        uint8_t ns = (uint8_t)(1U + (prng_next(&rng) % (MICROS_NET_NS_MAX - 1U)));

        switch (op) {
        case 0:
            (void)cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, ns);
            break;
        case 1:
            (void)cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, ns);
            break;
        case 2: {
            char na[12], nb[12];
            (void)snprintf(na, sizeof(na), "vh%u", (unsigned)(prng_next(&rng) % 5U));
            (void)snprintf(nb, sizeof(nb), "vc%u", (unsigned)(prng_next(&rng) % 5U));
            (void)cfg_veth_add(host, &io[0], na, nb, ns, 0U);
            break;
        }
        case 3: {
            char na[12];
            (void)snprintf(na, sizeof(na), "vh%u", (unsigned)(prng_next(&rng) % 5U));
            (void)cfg_veth_set_v4(
                host, &io[0], 0U, na, net_ipv4_make(10, 202, ns, 1), 24U, (prng_next(&rng) & 1U) != 0U
            );
            break;
        }
        case 4: {
            struct micros_net_config_req req;
            memset(&req, 0, sizeof(req));
            req.version = MICROS_NET_PROTOCOL_VERSION;
            req.cmd = MICROS_NET_CFG_VETH_DEL;
            (void)snprintf(req.ifname, sizeof(req.ifname), "vh%u", (unsigned)(prng_next(&rng) % 5U));
            (void)micros_net_config(host, &io[0], &req, NULL);
            break;
        }
        case 5:
            (void)cfg_nat_set(
                host, &io[0], 0U, (prng_next(&rng) & 1U) != 0U, (prng_next(&rng) & 1U) != 0U
            );
            break;
        case 6: {
            struct micros_net_config_req req;
            memset(&req, 0, sizeof(req));
            req.version = MICROS_NET_PROTOCOL_VERSION;
            req.cmd = MICROS_NET_CFG_NAT_DNAT_ADD;
            req.u8_a = (prng_next(&rng) & 1U) != 0U ? MICROS_VFS_IPPROTO_TCP : MICROS_VFS_IPPROTO_UDP;
            req.u16_a = (uint16_t)(18000U + (prng_next(&rng) % 8U));
            req.ipv4_a = net_ipv4_make(10, 202, ns, 2);
            req.u16_b = 8080U;
            (void)micros_net_config(host, &io[0], &req, NULL);
            break;
        }
        case 7: {
            size_t slot = prng_next(&rng) % 8U;
            if (handles[slot] != 0U) {
                (void)micros_net_socket_close(host, &io[0], handles[slot]);
                handles[slot] = 0U;
            } else {
                uint8_t sns = (uint8_t)(prng_next(&rng) % MICROS_NET_NS_MAX);
                if (micros_net_socket_create_ns(
                        host, sns, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &handles[slot]
                    ) != MICROS_VFS_RESULT_OK) {
                    handles[slot] = 0U;
                }
            }
            break;
        }
        case 8: {
            size_t slot = prng_next(&rng) % 8U;
            if (handles[slot] != 0U) {
                struct micros_net_addr dst = make_v4(10, 0, 2, 2, 7777);
                size_t snt = 0U;
                (void)micros_net_socket_send(
                    host, &io[0], handles[slot], (const uint8_t *)"RND", 3U, 0U, &dst, &snt
                );
                lan_drain(lan, io);
            }
            break;
        }
        default:
            lan->clock_ms += 5000U;
            micros_net_tick(host, &io[0]);
            break;
        }
        check_invariants(host);
    }

    for (uint8_t ns = 1U; ns < MICROS_NET_NS_MAX; ++ns) {
        (void)cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, ns);
    }
    for (size_t i = 0U; i < 8U; ++i) {
        if (handles[i] != 0U) {
            (void)micros_net_socket_close(host, &io[0], handles[i]);
        }
    }
    check_invariants(host);
    (void)printf("net-ns-nat randomized model: seed=0x%08x steps=1000 OK\n", seed);
    free(lan);
}

static void test_pass1_review_regressions(void)
{
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];
    struct micros_net_state *ext = &lan->nodes[1];

    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth0", "eth0", 1U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth1", "eth0", 2U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 0U, "veth0", net_ipv4_make(10, 201, 1, 1), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 1U, "eth0", net_ipv4_make(10, 201, 1, 2), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 0U, "veth1", net_ipv4_make(10, 201, 2, 1), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 2U, "eth0", net_ipv4_make(10, 201, 2, 2), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_route_default(host, &io[0], 1U, net_ipv4_make(10, 201, 1, 1), "eth0") == MICROS_VFS_RESULT_OK);
    CHECK(cfg_route_default(host, &io[0], 2U, net_ipv4_make(10, 201, 2, 1), "eth0") == MICROS_VFS_RESULT_OK);

    /* 1. Atomic VETH_SET: failed SET_IPV4 (loopback) combined with DEL_IPV4 & SET_NETNS leaves ep untouched! */
    {
        struct micros_net_config_req bad;
        memset(&bad, 0, sizeof(bad));
        bad.version = MICROS_NET_PROTOCOL_VERSION;
        bad.cmd = MICROS_NET_CFG_VETH_SET;
        bad.flags = MICROS_NET_VETH_SET_NETNS | MICROS_NET_VETH_DEL_IPV4 | MICROS_NET_VETH_SET_IPV4;
        bad.u8_c = 2U;
        bad.ipv4_a = net_ipv4_make(127, 0, 0, 5);
        bad.u8_b = 24U;
        memcpy(bad.ifname, "veth0", 5U);
        CHECK(micros_net_config(host, &io[0], &bad, NULL) == MICROS_VFS_RESULT_MALFORMED);
        CHECK(host->veth[0].net_ns == 0U && host->veth[0].link_up
              && host->veth[0].ipv4_be == net_ipv4_make(10, 201, 1, 1));
    }

    /* 2. Reduced veth MTU (900 bytes): TCP > 1.2 KiB transfer succeeds without stalling! */
    {
        struct micros_net_config_req mreq;
        memset(&mreq, 0, sizeof(mreq));
        mreq.version = MICROS_NET_PROTOCOL_VERSION;
        mreq.cmd = MICROS_NET_CFG_VETH_SET;
        mreq.flags = MICROS_NET_VETH_SET_MTU;
        mreq.mtu = 900U;
        memcpy(mreq.ifname, "veth0", 5U);
        CHECK(micros_net_config(host, &io[0], &mreq, NULL) == MICROS_VFS_RESULT_OK);
        mreq.caller_net_ns = 1U;
        memset(mreq.ifname, 0, sizeof(mreq.ifname));
        memcpy(mreq.ifname, "eth0", 4U);
        CHECK(micros_net_config(host, &io[0], &mreq, NULL) == MICROS_VFS_RESULT_OK);

        uint32_t ls = 0U, cs = 0U, as = 0U;
        struct micros_net_addr a8888 = make_v4(10, 201, 1, 2, 8888);
        CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &ls) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_bind(host, ls, &a8888) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_listen(host, ls, 4U) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &cs) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_connect(host, &io[0], cs, &a8888, false) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_accept(host, ls, &as, NULL) == MICROS_VFS_RESULT_OK);

        uint8_t big_tx[1200], big_rx[1200];
        for (size_t i = 0U; i < sizeof(big_tx); ++i) big_tx[i] = (uint8_t)(i * 7U + 3U);
        size_t sent = 0U, total_got = 0U;
        CHECK(micros_net_socket_send(host, &io[0], cs, big_tx, sizeof(big_tx), 0U, NULL, &sent) == MICROS_VFS_RESULT_OK
              && sent == sizeof(big_tx));
        while (total_got < sizeof(big_rx)) {
            size_t g = 0U;
            CHECK(micros_net_socket_recv(host, &io[0], as, big_rx + total_got, sizeof(big_rx) - total_got, 0U, &g, NULL, NULL) == MICROS_VFS_RESULT_OK);
            CHECK(g > 0U);
            total_got += g;
        }
        CHECK(memcmp(big_tx, big_rx, sizeof(big_tx)) == 0);
        CHECK(micros_net_socket_close(host, &io[0], cs) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_close(host, &io[0], as) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_close(host, &io[0], ls) == MICROS_VFS_RESULT_OK);
    }

    /* 3. Cross-container NAT spoof rejection + padded UDP checksum + non-SNAT ICMP Echo Reply */
    CHECK(cfg_nat_set(host, &io[0], 0U, true, true) == MICROS_VFS_RESULT_OK);
    {
        uint32_t ext_u = 0U, c1_u = 0U;
        struct micros_net_addr ext7778 = make_v4(10, 0, 2, 2, 7778);
        struct micros_net_addr seen_p;
        size_t sent = 0U, got = 0U;
        uint8_t buf[64] = {0};

        CHECK(micros_net_socket_create(ext, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &ext_u) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_bind(ext, ext_u, &ext7778) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &c1_u) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_send(host, &io[0], c1_u, (const uint8_t *)"HELLO", 5U, 0U, &ext7778, &sent) == MICROS_VFS_RESULT_OK);
        lan_drain(lan, io);
        CHECK(micros_net_socket_recv(ext, &io[1], ext_u, buf, sizeof(buf), 0U, &got, &seen_p, NULL) == MICROS_VFS_RESULT_OK);
        uint16_t snat_port = seen_p.port;

        /* Sibling container (veth1, rx_iface != ETH0) spoofs reverse-SNAT reply from 10.0.2.2:7778 -> 10.0.2.16:snat_port! */
        uint8_t spoof[32];
        memset(spoof, 0, sizeof(spoof));
        spoof[0] = 0x45U;
        net_wr16(&spoof[2], 32U);
        spoof[8] = 64U;
        spoof[9] = MICROS_VFS_IPPROTO_UDP;
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 2), &spoof[12]);
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 16), &spoof[16]);
        net_wr16(&spoof[10], net_ipv4_checksum(spoof, 20U));
        net_wr16(&spoof[20], 7778U);
        net_wr16(&spoof[22], snat_port);
        net_wr16(&spoof[24], 12U);
        memcpy(&spoof[28], "EVIL", 4U);
        net_wr16(&spoof[26], net_ipv4_l4_checksum(net_ipv4_make(10, 0, 2, 2), net_ipv4_make(10, 0, 2, 16), MICROS_VFS_IPPROTO_UDP, &spoof[20], 12U));
        /* Deliver directly as arriving on veth1 (MICROS_NET_IFACE_VETH_BASE + 2) -> MUST NOT reverse-SNAT into c1_u! */
        CHECK(!net_nat_prerouting_v4(host, &io[0], (uint8_t)(MICROS_NET_IFACE_VETH_BASE + 2U), spoof, sizeof(spoof)));
        CHECK(micros_net_socket_recv(host, &io[0], c1_u, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_AGAIN);

        /* Padded UDP packet (ip total_len = 36, udp ulen = 12, 4 bytes trailing pad) on ETH0 -> valid checksum in c1_u! */
        uint8_t padded[36];
        memset(padded, 0, sizeof(padded));
        memcpy(padded, spoof, 32U);
        net_wr16(&padded[2], 36U);
        padded[10] = 0U; padded[11] = 0U;
        net_wr16(&padded[10], net_ipv4_checksum(padded, 20U));
        memcpy(&padded[28], "GOOD", 4U);
        padded[32] = 0xdeU; padded[33] = 0xadU; padded[34] = 0xbeU; padded[35] = 0xefU;
        padded[26] = 0U; padded[27] = 0U;
        net_wr16(&padded[26], net_ipv4_l4_checksum(net_ipv4_make(10, 0, 2, 2), net_ipv4_make(10, 0, 2, 16), MICROS_VFS_IPPROTO_UDP, &padded[20], 12U));
        CHECK(net_nat_prerouting_v4(host, &io[0], MICROS_NET_IFACE_ETH0, padded, sizeof(padded)));
        CHECK(micros_net_socket_recv(host, &io[0], c1_u, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
        CHECK(got == 4U && memcmp(buf, "GOOD", 4U) == 0);

        /* Outbound ICMP Echo Reply must NOT be SNAT'd (dropped cleanly with nat_drops++) */
        uint8_t bogus_reply[28];
        memset(bogus_reply, 0, sizeof(bogus_reply));
        bogus_reply[0] = 0x45U;
        net_wr16(&bogus_reply[2], 28U);
        bogus_reply[8] = 64U;
        bogus_reply[9] = MICROS_VFS_IPPROTO_ICMP;
        net_ipv4_to_bytes(net_ipv4_make(10, 201, 1, 2), &bogus_reply[12]);
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 2), &bogus_reply[16]);
        net_wr16(&bogus_reply[10], net_ipv4_checksum(bogus_reply, 20U));
        bogus_reply[20] = NET_ICMP_ECHO_REPLY;
        net_wr16(&bogus_reply[24], 0x1234U);
        net_wr16(&bogus_reply[22], net_ipv4_checksum(&bogus_reply[20], 8U));
        uint64_t nd_before = host->nat.nat_drops;
        CHECK(net_nat_forward_v4(host, &io[0], 0U, MICROS_NET_IFACE_VETH_BASE, bogus_reply, sizeof(bogus_reply)));
        CHECK(host->nat.nat_drops == nd_before + 1U);

        /* Pass 2 regression: container spoofing host eth0 IP (10.0.2.16) must be dropped, NOT forwarded bypassing SNAT! */
        uint8_t host_spoof[32];
        memset(host_spoof, 0, sizeof(host_spoof));
        host_spoof[0] = 0x45U;
        net_wr16(&host_spoof[2], 32U);
        host_spoof[8] = 64U;
        host_spoof[9] = MICROS_VFS_IPPROTO_UDP;
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 16), &host_spoof[12]);
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 2), &host_spoof[16]);
        net_wr16(&host_spoof[10], net_ipv4_checksum(host_spoof, 20U));
        net_wr16(&host_spoof[20], 53U);
        net_wr16(&host_spoof[22], 7778U);
        net_wr16(&host_spoof[24], 12U);
        memcpy(&host_spoof[28], "SPOF", 4U);
        net_wr16(&host_spoof[26], net_ipv4_l4_checksum(net_ipv4_make(10, 0, 2, 16), net_ipv4_make(10, 0, 2, 2), MICROS_VFS_IPPROTO_UDP, &host_spoof[20], 12U));
        uint64_t fd_before = host->nat.fwd_drops;
        CHECK(net_nat_forward_v4(host, &io[0], 0U, MICROS_NET_IFACE_VETH_BASE, host_spoof, sizeof(host_spoof)));
        CHECK(host->nat.fwd_drops == fd_before + 1U);
        lan_drain(lan, io);
        CHECK(micros_net_socket_recv(ext, &io[1], ext_u, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_AGAIN);

        /* Pass 2 regression: DNAT rule rejects non-unicast dst_ip, and inbound martian src=127.0.0.1 is dropped! */
        struct micros_net_config_req dreq;
        memset(&dreq, 0, sizeof(dreq));
        dreq.version = MICROS_NET_PROTOCOL_VERSION;
        dreq.cmd = MICROS_NET_CFG_NAT_DNAT_ADD;
        dreq.u8_a = MICROS_VFS_IPPROTO_UDP;
        dreq.u16_a = 18088U;
        dreq.ipv4_a = net_ipv4_make(127, 0, 0, 1);
        dreq.u16_b = 8088U;
        CHECK(micros_net_config(host, &io[0], &dreq, NULL) == MICROS_VFS_RESULT_MALFORMED);
        dreq.ipv4_a = net_ipv4_make(10, 201, 1, 2);
        CHECK(micros_net_config(host, &io[0], &dreq, NULL) == MICROS_VFS_RESULT_OK);
        uint8_t martian_dnat[32];
        memcpy(martian_dnat, spoof, 32U);
        net_ipv4_to_bytes(net_ipv4_make(127, 0, 0, 1), &martian_dnat[12]);
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 16), &martian_dnat[16]);
        martian_dnat[10] = 0U; martian_dnat[11] = 0U;
        net_wr16(&martian_dnat[10], net_ipv4_checksum(martian_dnat, 20U));
        net_wr16(&martian_dnat[22], 18088U);
        martian_dnat[26] = 0U; martian_dnat[27] = 0U;
        net_wr16(&martian_dnat[26], net_ipv4_l4_checksum(net_ipv4_make(127, 0, 0, 1), net_ipv4_make(10, 0, 2, 16), MICROS_VFS_IPPROTO_UDP, &martian_dnat[20], 12U));
        fd_before = host->nat.fwd_drops;
        CHECK(net_nat_prerouting_v4(host, &io[0], MICROS_NET_IFACE_ETH0, martian_dnat, sizeof(martian_dnat)));
        CHECK(host->nat.fwd_drops == fd_before + 1U);
    }

    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 2U) == MICROS_VFS_RESULT_OK);
    check_invariants(host);
    free(lan);
}

static void test_l2_virtual_bridge_and_fdb(void)
{
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];

    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth1", "eth0", 1U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth2", "eth0", 2U, 0U) == MICROS_VFS_RESULT_OK);

    /* Create br0 in netns 0 with 10.202.0.1/24 & fd02::1/64 and bring UP. */
    struct micros_net_config_req req;
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_ADD;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_EXISTS);

    uint8_t br_v6[16] = {0xfd, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t c1_v6[16] = {0xfd, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
    uint8_t c2_v6[16] = {0xfd, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3};

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_SET;
    req.flags = MICROS_NET_VETH_SET_LINK_UP | MICROS_NET_VETH_SET_IPV4 | MICROS_NET_VETH_SET_IPV6;
    req.u8_a = 1U;
    req.ipv4_a = net_ipv4_make(10, 202, 0, 1);
    req.u8_b = 24U;
    memcpy(req.ip_a, br_v6, 16U);
    req.u8_d = 64U;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    /* Attach veth1 & veth2 to master br0 and bring UP. */
    const char *ports[2] = {"veth1", "veth2"};
    for (int i = 0; i < 2; ++i) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_VETH_SET;
        req.flags = MICROS_NET_VETH_SET_MASTER | MICROS_NET_VETH_SET_LINK_UP;
        req.u8_a = 1U;
        memcpy(req.ifname, ports[i], 5U);
        memcpy(req.key_a, "br0", 4U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }

    /* Configure Container 1 (10.202.0.2/24, fd02::2/64) and Container 2 (10.202.0.3/24, fd02::3/64). */
    CHECK(cfg_veth_set_v4(host, &io[0], 1U, "eth0", net_ipv4_make(10, 202, 0, 2), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 2U, "eth0", net_ipv4_make(10, 202, 0, 3), 24U, true) == MICROS_VFS_RESULT_OK);
    for (uint8_t ns = 1U; ns <= 2U; ++ns) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.caller_net_ns = ns;
        req.cmd = MICROS_NET_CFG_VETH_SET;
        req.flags = MICROS_NET_VETH_SET_IPV6;
        memcpy(req.ip_a, ns == 1U ? c1_v6 : c2_v6, 16U);
        req.u8_d = 64U;
        memcpy(req.ifname, "eth0", 4U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }

    /* Notice ip_forward == 0 and ipv6_forward == 0: L2 bridge switches C1 <-> C2 directly! */
    CHECK(!host->netns[0].ip_forward && !host->netns[0].ipv6_forward);

    /* 1. IPv4 UDP C1 -> C2 (initial flood, learns C1 MAC) and C2 -> C1 (learns C2 MAC, FDB hit!). */
    uint32_t u1 = 0U, u2 = 0U;
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &u1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &u2) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr a1 = make_v4(0, 0, 0, 0, 5001U);
    struct micros_net_addr a2 = make_v4(0, 0, 0, 0, 5002U);
    CHECK(micros_net_socket_bind(host, u1, &a1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, u2, &a2) == MICROS_VFS_RESULT_OK);

    struct micros_net_addr d2 = make_v4(10, 202, 0, 3, 5002U);
    struct micros_net_addr d1 = make_v4(10, 202, 0, 2, 5001U);
    size_t sent = 0U, got = 0U;
    uint8_t buf[64];
    CHECK(micros_net_socket_send(host, &io[0], u1, (const uint8_t *)"BR-V4-1", 7U, 0U, &d2, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], u2, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 7U && memcmp(buf, "BR-V4-1", 7U) == 0);

    CHECK(micros_net_socket_send(host, &io[0], u2, (const uint8_t *)"BR-V4-2", 7U, 0U, &d1, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], u1, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 7U && memcmp(buf, "BR-V4-2", 7U) == 0);

    /* 2. IPv6 UDP C1 -> C2 over br0 (both MACs already in FDB -> pure unicast FDB hits!). */
    uint32_t v6_1 = 0U, v6_2 = 0U;
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &v6_1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &v6_2) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr b6_1, b6_2, dst6_2;
    memset(&b6_1, 0, sizeof(b6_1)); b6_1.family = MICROS_VFS_AF_INET6; b6_1.port = 6001U;
    memset(&b6_2, 0, sizeof(b6_2)); b6_2.family = MICROS_VFS_AF_INET6; b6_2.port = 6002U;
    memset(&dst6_2, 0, sizeof(dst6_2)); dst6_2.family = MICROS_VFS_AF_INET6; dst6_2.port = 6002U; memcpy(dst6_2.ip, c2_v6, 16U);
    CHECK(micros_net_socket_bind(host, v6_1, &b6_1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, v6_2, &b6_2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], v6_1, (const uint8_t *)"BR-V6", 5U, 0U, &dst6_2, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], v6_2, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 5U && memcmp(buf, "BR-V6", 5U) == 0);

    /* 3. Host netns 0 <-> Container 1 via br0 L3 IPv4 address (10.202.0.1). */
    uint32_t hu = 0U;
    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &hu) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr ha = make_v4(0, 0, 0, 0, 5050U);
    CHECK(micros_net_socket_bind(host, hu, &ha) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], hu, (const uint8_t *)"HOST-BR", 7U, 0U, &d1, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], u1, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 7U && memcmp(buf, "HOST-BR", 7U) == 0);

    struct micros_net_bridge_snapshot bsnap;
    micros_net_fill_bridge_snapshot(host, 0U, lan->clock_ms, &bsnap);
    CHECK(bsnap.bridge_count == 1U
          && bsnap.bridges[0].port_count == 2U
          && bsnap.bridges[0].fdb_count == 2U
          && bsnap.bridges[0].flood_packets >= 1U
          && bsnap.bridges[0].fdb_hits >= 3U);

    /* 4. FDB aging after 31s clears stale entries cleanly. */
    lan->clock_ms += 31000U;
    micros_net_tick(host, &io[0]);
    micros_net_fill_bridge_snapshot(host, 0U, lan->clock_ms, &bsnap);
    CHECK(bsnap.bridges[0].fdb_count == 0U);

    /* 5. nomaster detach + bridge del + netns destroy leave zero dangling state. */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_VETH_SET;
    req.flags = MICROS_NET_VETH_DEL_MASTER;
    memcpy(req.ifname, "veth1", 5U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(host->veth[0].master_bridge == MICROS_NET_BRIDGE_NONE);

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_DEL;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(!host->bridges[0].in_use && host->veth[2].master_bridge == MICROS_NET_BRIDGE_NONE);

    CHECK(micros_net_socket_close(host, &io[0], u1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], u2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], v6_1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], v6_2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], hu) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 2U) == MICROS_VFS_RESULT_OK);
    check_invariants(host);
    free(lan);
}

static void test_ipv6_forwarding_and_routing(void)
{
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];

    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth1", "eth0", 1U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth2", "eth0", 2U, 0U) == MICROS_VFS_RESULT_OK);

    /* Two distinct IPv6 subnets: fd01:1::/64 (netns 1) and fd01:2::/64 (netns 2) via host netns 0. */
    uint8_t h1[16] = {0xfd, 0x01, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t c1[16] = {0xfd, 0x01, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
    uint8_t h2[16] = {0xfd, 0x01, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t c2[16] = {0xfd, 0x01, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
    struct micros_net_config_req req;

    const struct { uint8_t ns; const char *name; const uint8_t *ip; } v6cfg[4] = {
        {0U, "veth1", h1}, {1U, "eth0", c1}, {0U, "veth2", h2}, {2U, "eth0", c2},
    };
    for (int i = 0; i < 4; ++i) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.caller_net_ns = v6cfg[i].ns;
        req.cmd = MICROS_NET_CFG_VETH_SET;
        req.flags = MICROS_NET_VETH_SET_LINK_UP | MICROS_NET_VETH_SET_IPV6;
        req.u8_a = 1U;
        memcpy(req.ip_a, v6cfg[i].ip, 16U);
        req.u8_d = 64U;
        memcpy(req.ifname, v6cfg[i].name, strlen(v6cfg[i].name));
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }

    /* Add static IPv6 default routes ::/0 via h1/h2 inside netns 1 and netns 2. */
    for (uint8_t ns = 1U; ns <= 2U; ++ns) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.caller_net_ns = ns;
        req.cmd = MICROS_NET_CFG_ROUTE6_ADD;
        req.u8_b = 0U; /* ::/0 */
        memcpy(req.ip_b, ns == 1U ? h1 : h2, 16U);
        memcpy(req.ifname, "eth0", 4U);
        req.id_or_pos = 100U;
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }

    struct micros_net_route6_snapshot r6s;
    micros_net_fill_route6_snapshot_ns(host, 1U, &r6s);
    CHECK(r6s.count >= 3U); /* ::1/128, fd01:1::/64, ::/0 */

    /* With ipv6_forward == 0, C1 -> C2 MUST NOT forward. */
    uint32_t s1 = 0U, s2 = 0U;
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &s1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &s2) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr b1, b2, dst2;
    memset(&b1, 0, sizeof(b1)); b1.family = MICROS_VFS_AF_INET6; b1.port = 7001U;
    memset(&b2, 0, sizeof(b2)); b2.family = MICROS_VFS_AF_INET6; b2.port = 7002U;
    memset(&dst2, 0, sizeof(dst2)); dst2.family = MICROS_VFS_AF_INET6; dst2.port = 7002U; memcpy(dst2.ip, c2, 16U);
    CHECK(micros_net_socket_bind(host, s1, &b1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, s2, &b2) == MICROS_VFS_RESULT_OK);

    size_t sent = 0U, got = 0U;
    uint8_t buf[160];
    CHECK(micros_net_socket_send(host, &io[0], s1, (const uint8_t *)"DROP6", 5U, 0U, &dst2, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], s2, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_AGAIN);

    /* Enable ipv6_forward in netns 0 -> C1 <-> C2 IPv6 UDP forwards cleanly across subnets! */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_NAT_SET;
    req.flags = MICROS_NET_NAT_SET_FORWARD6;
    req.u8_c = 1U;
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_send(host, &io[0], s1, (const uint8_t *)"FWD6-OK", 7U, 0U, &dst2, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], s2, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 7U && memcmp(buf, "FWD6-OK", 7U) == 0);

    /* Hop-limit == 1 -> dropped with RFC 4443 ICMPv6 Time Exceeded (Type 3, Code 0) delivered to C1! */
    uint32_t raw1 = 0U;
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMPV6, true, &raw1) == MICROS_VFS_RESULT_OK);
    uint8_t hl1_pkt[48];
    memset(hl1_pkt, 0, sizeof(hl1_pkt));
    hl1_pkt[0] = 0x60U;
    net_wr16(&hl1_pkt[4], 8U);
    hl1_pkt[6] = MICROS_VFS_IPPROTO_ICMPV6;
    hl1_pkt[7] = 1U; /* hop_limit = 1 */
    memcpy(&hl1_pkt[8], c1, 16U);
    memcpy(&hl1_pkt[24], c2, 16U);
    hl1_pkt[40] = NET_ICMPV6_ECHO_REQUEST;
    net_wr16(&hl1_pkt[42], net_ipv6_l4_checksum(c1, c2, MICROS_VFS_IPPROTO_ICMPV6, &hl1_pkt[40], 8U));
    CHECK(net_ipv6_forward(host, &io[0], 0U, MICROS_NET_IFACE_VETH_BASE, hl1_pkt, sizeof(hl1_pkt)));
    CHECK(micros_net_socket_recv(host, &io[0], raw1, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got >= 48U && buf[0] == NET_ICMPV6_TIME_EXCEEDED && buf[1] == 0U);

    struct micros_net_nat_snapshot nsnap;
    micros_net_fill_nat_snapshot(host, 0U, lan->clock_ms, &nsnap);
    CHECK(nsnap.ipv6_forward == 1U && nsnap.v6_fwd_packets >= 1U && nsnap.v6_fwd_drops >= 1U);

    /* Delete static route6 cleanly. */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 1U;
    req.cmd = MICROS_NET_CFG_ROUTE6_DEL;
    req.u8_b = 0U;
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_close(host, &io[0], s1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], s2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], raw1) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 2U) == MICROS_VFS_RESULT_OK);
    check_invariants(host);
    free(lan);
}

static void test_symmetric_per_netns_fw_and_host_boundaries(void)
{
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];

    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth1", "eth0", 1U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "veth2", "eth0", 2U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 0U, "veth1", net_ipv4_make(10, 203, 1, 1), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 1U, "eth0", net_ipv4_make(10, 203, 1, 2), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 0U, "veth2", net_ipv4_make(10, 203, 2, 1), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 2U, "eth0", net_ipv4_make(10, 203, 2, 2), 24U, true) == MICROS_VFS_RESULT_OK);

    /* 1. Enable FW inside netns 1 and add drop rule on netns 1's veth named "eth0" for UDP dport 9001. */
    struct micros_net_config_req req;
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 1U;
    req.cmd = MICROS_NET_CFG_FW_SET_STATE;
    req.flags = MICROS_NET_FW_SET_ENABLED;
    req.u8_a = 1U;
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 1U;
    req.cmd = MICROS_NET_CFG_FW_RULE_ADD;
    req.u8_a = MICROS_NET_FW_DIR_IN;
    req.u8_b = MICROS_NET_FW_ACT_DROP;
    req.u8_c = MICROS_NET_FW_AF_IPV4;
    req.u8_d = MICROS_VFS_IPPROTO_UDP;
    req.u16_c = 9001U;
    req.u16_d = 9001U;
    memcpy(req.ifname, "eth0", 4U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    /* Host netns 0 and netns 2 FW remain disabled & empty; netns 1 has 1 rule on its veth! */
    struct micros_net_fw_snapshot fws0, fws1, fws2;
    micros_net_fill_fw_snapshot_ns(host, 0U, lan->clock_ms, &fws0);
    micros_net_fill_fw_snapshot_ns(host, 1U, lan->clock_ms, &fws1);
    micros_net_fill_fw_snapshot_ns(host, 2U, lan->clock_ms, &fws2);
    CHECK(fws0.enabled == 0U && fws0.rule_count == 0U);
    CHECK(fws1.enabled == 1U && fws1.rule_count == 1U && MICROS_NET_IFACE_IS_VETH(fws1.rules[0].iface));
    CHECK(fws2.enabled == 0U && fws2.rule_count == 0U);

    /* Verify UDP 9001 into netns 1 is DROPPED while UDP 9001 into netns 2 SUCCEEDS! */
    uint32_t hs = 0U, s1 = 0U, s2 = 0U;
    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &hs) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 1U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &s1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &s2) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr b = make_v4(0, 0, 0, 0, 9001U);
    CHECK(micros_net_socket_bind(host, s1, &b) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(host, s2, &b) == MICROS_VFS_RESULT_OK);

    struct micros_net_addr d1 = make_v4(10, 203, 1, 2, 9001U);
    struct micros_net_addr d2 = make_v4(10, 203, 2, 2, 9001U);
    size_t sent = 0U, got = 0U;
    uint8_t buf[32];
    CHECK(micros_net_socket_send(host, &io[0], hs, (const uint8_t *)"BLK", 3U, 0U, &d1, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], s1, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_AGAIN);
    CHECK(micros_net_socket_send(host, &io[0], hs, (const uint8_t *)"OK2", 3U, 0U, &d2, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], s2, buf, sizeof(buf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 3U && memcmp(buf, "OK2", 3U) == 0);

    micros_net_fill_fw_snapshot_ns(host, 1U, lan->clock_ms, &fws1);
    CHECK(fws1.rules[0].packets == 1U);

    /* 2. Host-only physical NIC / VPN / NAT boundaries stay strictly PERM from netns 1! */
    const enum micros_net_config_cmd host_only_cmds[] = {
        MICROS_NET_CFG_ARP_SET,
        MICROS_NET_CFG_ARP_DEL,
        MICROS_NET_CFG_ARP_FLUSH,
        MICROS_NET_CFG_WG_FLUSH,
        MICROS_NET_CFG_NAT_DNAT_ADD,
        MICROS_NET_CFG_NAT_FLUSH,
        MICROS_NET_CFG_VETH_ADD,
    };
    for (size_t i = 0U; i < sizeof(host_only_cmds) / sizeof(host_only_cmds[0]); ++i) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.caller_net_ns = 1U;
        req.cmd = (uint32_t)host_only_cmds[i];
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_PERM);
    }
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 1U;
    req.cmd = MICROS_NET_CFG_NAT_SET;
    req.flags = MICROS_NET_NAT_SET_MASQ;
    req.u8_b = 1U;
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_PERM);

    /* 3. Destroying netns 1 resets its firewall cleanly. */
    CHECK(micros_net_socket_close(host, &io[0], hs) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], s1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], s2) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(!host->fw[1].enabled && host->fw[1].rule_count == 0U);
    check_invariants(host);
    free(lan);
}

static void test_adr_0255_review_regressions(void)
{
    struct virt_lan *lan = calloc(1U, sizeof(*lan));
    struct node_ctx ctx[2];
    struct micros_net_io io[2];

    CHECK(lan != NULL);
    init_two_node_lan(lan, ctx, io);
    struct micros_net_state *host = &lan->nodes[0];
    struct micros_net_config_req req;

    /* 1. Finding 1: reject enslaving both ends of same-ns veth to same bridge,
     *    and bound synchronous recursion across a 2-bridge loop (br0 <-> br1). */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_ADD;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_ADD;
    memcpy(req.ifname, "br1", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    for (int b = 0; b < 2; ++b) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_BRIDGE_SET;
        req.flags = MICROS_NET_VETH_SET_LINK_UP | MICROS_NET_VETH_SET_IPV4;
        req.u8_a = 1U;
        req.ipv4_a = net_ipv4_make(10, 204, (uint8_t)b, 1);
        req.u8_b = 24U;
        memcpy(req.ifname, b == 0 ? "br0" : "br1", 3U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }

    CHECK(cfg_veth_add(host, &io[0], "la0", "lb0", 0U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "la1", "lb1", 0U, 0U) == MICROS_VFS_RESULT_OK);
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_VETH_SET;
    req.flags = MICROS_NET_VETH_SET_MASTER | MICROS_NET_VETH_SET_LINK_UP;
    req.u8_a = 1U;
    memcpy(req.ifname, "la0", 3U);
    memcpy(req.key_a, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    /* Peer lb0 onto same br0 MUST be rejected! */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_VETH_SET;
    req.flags = MICROS_NET_VETH_SET_MASTER;
    memcpy(req.ifname, "lb0", 3U);
    memcpy(req.key_a, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_MALFORMED);

    /* Wire a 2-bridge loop: la0->br0, lb0->br1, la1->br0, lb1->br1 plus member targets on both
     * bridges so bridge_find_dst_member_mac matches and exercises the exact L2 flood loop! */
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "lt0", "eth0", 1U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_add(host, &io[0], "lt1", "eth0", 2U, 0U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 1U, "eth0", net_ipv4_make(10, 204, 0, 99), 24U, true) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_veth_set_v4(host, &io[0], 2U, "eth0", net_ipv4_make(10, 204, 0, 99), 24U, true) == MICROS_VFS_RESULT_OK);
    const struct { const char *ep; const char *br; } loop_links[5] = {
        {"lb0", "br1"}, {"la1", "br0"}, {"lb1", "br1"}, {"lt0", "br0"}, {"lt1", "br1"},
    };
    for (int i = 0; i < 5; ++i) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_VETH_SET;
        req.flags = MICROS_NET_VETH_SET_MASTER | MICROS_NET_VETH_SET_LINK_UP;
        req.u8_a = 1U;
        memcpy(req.ifname, loop_links[i].ep, 3U);
        memcpy(req.key_a, loop_links[i].br, 3U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }
    uint32_t hu = 0U;
    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &hu) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr loop_dst = make_v4(10, 204, 0, 99, 7000U);
    size_t sent = 0U, got = 0U;
    CHECK(micros_net_socket_send(host, &io[0], hu, (const uint8_t *)"LOOP", 4U, 0U, &loop_dst, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(host->bridge_tx_depth == 0U);
    CHECK(host->bridges[0].rx_drops > 0U || host->bridges[1].rx_drops > 0U);

    /* Clean up loop topology. */
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 2U) == MICROS_VFS_RESULT_OK);
    for (int i = 0; i < 2; ++i) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_VETH_DEL;
        memcpy(req.ifname, i == 0 ? "la0" : "la1", 3U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_BRIDGE_DEL;
        memcpy(req.ifname, i == 0 ? "br0" : "br1", 3U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }

    /* 2. Finding 2 + 6 + 7: 3-port bridge flood with synchronous reply from port 0 does not
     *    corrupt flooded payload to port 2; IPv6 link-local works over UP bridge and drops on DOWN bridge;
     *    bridge MTU 1280 returns MSG_SIZE for oversized IPv4 & IPv6 UDP datagrams. */
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_CREATE, 3U) == MICROS_VFS_RESULT_OK);
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_ADD;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    uint8_t br_v6[16] = {0xfd, 0x04, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_SET;
    req.flags = MICROS_NET_VETH_SET_LINK_UP | MICROS_NET_VETH_SET_IPV4
        | MICROS_NET_VETH_SET_IPV6 | MICROS_NET_VETH_SET_MTU;
    req.u8_a = 1U;
    req.ipv4_a = net_ipv4_make(10, 205, 0, 1);
    req.u8_b = 24U;
    memcpy(req.ip_a, br_v6, 16U);
    req.u8_d = 64U;
    req.mtu = 1280U;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    const char *vnames[3] = {"v1", "v2", "v3"};
    for (uint8_t ns = 1U; ns <= 3U; ++ns) {
        uint8_t cv6[16] = {0xfd, 0x04, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, (uint8_t)(ns + 1U)};

        CHECK(cfg_veth_add(host, &io[0], vnames[ns - 1U], "eth0", ns, 0U) == MICROS_VFS_RESULT_OK);
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_VETH_SET;
        req.flags = MICROS_NET_VETH_SET_MASTER | MICROS_NET_VETH_SET_LINK_UP;
        req.u8_a = 1U;
        memcpy(req.ifname, vnames[ns - 1U], 2U);
        memcpy(req.key_a, "br0", 3U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.caller_net_ns = ns;
        req.cmd = MICROS_NET_CFG_VETH_SET;
        req.flags = MICROS_NET_VETH_SET_LINK_UP | MICROS_NET_VETH_SET_IPV4 | MICROS_NET_VETH_SET_IPV6;
        req.u8_a = 1U;
        req.ipv4_a = net_ipv4_make(10, 205, 0, (uint8_t)(ns + 1U));
        req.u8_b = 24U;
        memcpy(req.ip_a, cv6, 16U);
        req.u8_d = 64U;
        memcpy(req.ifname, "eth0", 4U);
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }

    /* Enable FW REJECT on ns 1 so port 0 generates a synchronous ICMP/TCP reply during flood! */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 1U;
    req.cmd = MICROS_NET_CFG_FW_SET_STATE;
    req.flags = MICROS_NET_FW_SET_ENABLED | MICROS_NET_FW_SET_IN_POLICY;
    req.u8_a = 1U;
    req.u8_b = MICROS_NET_FW_ACT_REJECT;
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    /* Flood from host to ns 3 (FDB empty -> floods v1, v2, v3): ns 3 MUST receive exact payload! */
    uint32_t u3 = 0U;
    CHECK(micros_net_socket_create_ns(host, 3U, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &u3) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr b9003 = make_v4(0, 0, 0, 0, 9003U);
    CHECK(micros_net_socket_bind(host, u3, &b9003) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr d3 = make_v4(10, 205, 0, 4, 9003U);
    static const uint8_t flood_msg[] = "FLOOD-INTEGRITY-OK-1234567890";
    uint8_t rxbuf[64];
    CHECK(micros_net_socket_send(host, &io[0], hu, flood_msg, sizeof(flood_msg) - 1U, 0U, &d3, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], u3, rxbuf, sizeof(rxbuf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == sizeof(flood_msg) - 1U && memcmp(rxbuf, flood_msg, got) == 0);

    /* Finding 7: bridge MTU 1280 returns MSG_SIZE for oversized IPv4 & IPv6 UDP sends. */
    uint8_t big[1300];
    memset(big, 0x5a, sizeof(big));
    CHECK(micros_net_socket_send(host, &io[0], hu, big, 1260U, 0U, &d3, &sent) == MICROS_VFS_RESULT_MSG_SIZE);
    uint32_t hu6 = 0U;
    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &hu6) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr d3_v6 = {0};
    d3_v6.family = MICROS_VFS_AF_INET6;
    d3_v6.port = 9003U;
    d3_v6.ip[0] = 0xfd; d3_v6.ip[1] = 0x04; d3_v6.ip[15] = 4U;
    CHECK(micros_net_socket_send(host, &io[0], hu6, big, 1240U, 0U, &d3_v6, &sent) == MICROS_VFS_RESULT_MSG_SIZE);

    /* Finding 6: IPv6 link-local ping host br0 -> ns 2 AND ns 2 -> ns 3 succeeds over UP bridge. */
    uint32_t hr6 = 0U, r2 = 0U;
    CHECK(micros_net_socket_create_ns(host, 0U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMPV6, true, &hr6) == MICROS_VFS_RESULT_OK);
    uint8_t echo6[12] = {128U, 0U, 0U, 0U, 0U, 7U, 0U, 1U, 'L', 'L', 'O', 'K'};
    struct micros_net_addr ns2_ll = {0}, ns3_ll = {0};
    ns2_ll.family = MICROS_VFS_AF_INET6;
    memcpy(ns2_ll.ip, host->veth[3].ipv6_ll, 16U); /* v2 peer is slot 3 (ns 2 eth0) */
    ns3_ll.family = MICROS_VFS_AF_INET6;
    memcpy(ns3_ll.ip, host->veth[5].ipv6_ll, 16U); /* v3 peer is slot 5 (ns 3 eth0) */
    CHECK(micros_net_socket_send(host, &io[0], hr6, echo6, sizeof(echo6), 0U, &ns2_ll, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], hr6, rxbuf, sizeof(rxbuf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got >= 12U && rxbuf[0] == 129U && memcmp(&rxbuf[8], "LLOK", 4U) == 0);
    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMPV6, true, &r2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(host, &io[0], r2, echo6, sizeof(echo6), 0U, &ns3_ll, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], r2, rxbuf, sizeof(rxbuf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got >= 12U && rxbuf[0] == 129U && memcmp(&rxbuf[8], "LLOK", 4U) == 0);

    /* Taking br0 DOWN must NOT fall through to direct veth TX for link-local! */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_SET;
    req.flags = MICROS_NET_VETH_SET_LINK_UP;
    req.u8_a = 0U;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(net_route6_peek_iface(host, 0U, ns2_ll.ip) != (uint8_t)(MICROS_NET_IFACE_VETH_BASE + 2U));

    /* 3. Finding 5: numeric u8_a pointing to foreign/unused veth or bridge rejected in route6_add. */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 2U;
    req.cmd = MICROS_NET_CFG_ROUTE6_ADD;
    req.u8_a = (uint8_t)(MICROS_NET_IFACE_VETH_BASE + 0U); /* v1 belongs to ns 0! */
    req.u8_b = 64U;
    req.ip_a[0] = 0xfd; req.ip_a[1] = 0x09;
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_NOT_FOUND);
    req.u8_a = (uint8_t)(MICROS_NET_IFACE_BRIDGE_BASE + 0U); /* br0 belongs to ns 0! */
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_NOT_FOUND);

    /* 4. Finding 3: deleting bridge or veth purges stale FW rules & conntrack entries in state->fw[ns]. */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 0U;
    req.cmd = MICROS_NET_CFG_FW_RULE_ADD;
    req.u8_a = MICROS_NET_FW_DIR_IN;
    req.u8_b = MICROS_NET_FW_ACT_DROP;
    req.u8_c = MICROS_NET_FW_AF_IPV4;
    req.u8_d = MICROS_VFS_IPPROTO_ICMP;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 0U;
    req.cmd = MICROS_NET_CFG_FW_RULE_ADD;
    req.u8_a = MICROS_NET_FW_DIR_IN;
    req.u8_b = MICROS_NET_FW_ACT_DROP;
    req.u8_c = MICROS_NET_FW_AF_IPV4;
    req.u8_d = MICROS_VFS_IPPROTO_UDP;
    memcpy(req.ifname, "v1", 2U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(host->fw[0].rule_count == 2U);

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_BRIDGE_DEL;
    memcpy(req.ifname, "br0", 3U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(host->fw[0].rule_count == 1U); /* br0 rule purged, v1 rule remains */

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_VETH_DEL;
    memcpy(req.ifname, "v1", 2U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(host->fw[0].rule_count == 0U); /* v1 rule purged! */

    /* 5. RFC 4443 ICMPv6 Packet Too Big (Type 2, Code 0, MTU=1280) on L3 IPv6 forwarding. */
    uint8_t r6_h2[16] = {0xfd, 0x05, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t r6_c2[16] = {0xfd, 0x05, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
    uint8_t r6_h3[16] = {0xfd, 0x05, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t r6_c3[16] = {0xfd, 0x05, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};

    const struct { uint8_t ns; const char *name; const uint8_t *ip; uint32_t mtu; } ptb_cfg[4] = {
        {0U, "v2", r6_h2, 1500U}, {2U, "eth0", r6_c2, 1500U},
        {0U, "v3", r6_h3, 1280U}, {3U, "eth0", r6_c3, 1280U},
    };
    for (int i = 0; i < 4; ++i) {
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.caller_net_ns = ptb_cfg[i].ns;
        req.cmd = MICROS_NET_CFG_VETH_SET;
        req.flags = MICROS_NET_VETH_SET_LINK_UP | MICROS_NET_VETH_SET_IPV6 | MICROS_NET_VETH_SET_MTU;
        req.u8_a = 1U;
        memcpy(req.ip_a, ptb_cfg[i].ip, 16U);
        req.u8_d = 64U;
        req.mtu = ptb_cfg[i].mtu;
        memcpy(req.ifname, ptb_cfg[i].name, strlen(ptb_cfg[i].name));
        CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);
    }
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.caller_net_ns = 2U;
    req.cmd = MICROS_NET_CFG_ROUTE6_ADD;
    req.u8_b = 0U;
    memcpy(req.ip_b, r6_h2, 16U);
    memcpy(req.ifname, "eth0", 4U);
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_NAT_SET;
    req.flags = MICROS_NET_NAT_SET_FORWARD6;
    req.u8_c = 1U;
    CHECK(micros_net_config(host, &io[0], &req, NULL) == MICROS_VFS_RESULT_OK);

    uint32_t u2_v6 = 0U;
    CHECK(micros_net_socket_create_ns(host, 2U, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &u2_v6) == MICROS_VFS_RESULT_OK);
    struct micros_net_addr d_c3 = {0};
    d_c3.family = MICROS_VFS_AF_INET6;
    d_c3.port = 9999U;
    memcpy(d_c3.ip, r6_c3, 16U);
    /* 1300-byte UDP payload (1348-byte IPv6 pkt) fits on ns 2 (1500) but exceeds v3 (1280) -> PTB! */
    CHECK(micros_net_socket_send(host, &io[0], u2_v6, big, 1300U, 0U, &d_c3, &sent) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_recv(host, &io[0], r2, rxbuf, sizeof(rxbuf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got >= 8U && rxbuf[0] == 2U && rxbuf[1] == 0U);
    uint32_t ptb_mtu = ((uint32_t)rxbuf[4] << 24) | ((uint32_t)rxbuf[5] << 16)
        | ((uint32_t)rxbuf[6] << 8) | (uint32_t)rxbuf[7];
    CHECK(ptb_mtu == 1280U);

    CHECK(micros_net_socket_close(host, &io[0], hu) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], hu6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], hr6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], r2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], u3) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(host, &io[0], u2_v6) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 1U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 2U) == MICROS_VFS_RESULT_OK);
    CHECK(cfg_netns(host, &io[0], MICROS_NET_CFG_NETNS_DESTROY, 3U) == MICROS_VFS_RESULT_OK);
    check_invariants(host);
    free(lan);
}

int main(void)
{
    test_netns_isolation_and_veth();
    test_stateful_snat_and_dnat();
    test_pass1_review_regressions();
    test_l2_virtual_bridge_and_fdb();
    test_ipv6_forwarding_and_routing();
    test_symmetric_per_netns_fw_and_host_boundaries();
    test_adr_0255_review_regressions();
    test_randomized_netns_nat_model();
    (void)printf("net_ns_nat_test: ALL PASS\n");
    return 0;
}
