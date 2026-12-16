#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/net.h"
#include "micros/perf.h"
#include "micros/rs.h"
#include "micros/vfs.h"
#include "servers/net/net_core.h"
#include "servers/net/net_internal.h"
#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_service_core.h"
#include "tests/host/vfs_core_test_fixture.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

struct vfs_net_harness {
    struct vfs_core_test_context vfs;
    struct micros_net_state net;
    struct micros_vfs_io io;
    uint64_t clock_ms;
    uint32_t net_calls;
    uint32_t net_close_calls;
    bool fail_next_net_call;
    bool fail_next_socket_call;
    bool force_poll_in;
    micros_endpoint_t ds_net_endpoint;
    uint32_t net_fault_injected;
    uint32_t perf_fault_injected;
    uint8_t xfer[MICROS_VFS_TRANSFER_MAX];
};

static uint16_t bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t rd32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void wr32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static bool harness_net_tx(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    (void)frame;
    (void)len;
    return true;
}

static uint64_t harness_net_now_ms(void *ctx)
{
    struct vfs_net_harness *h = (struct vfs_net_harness *)ctx;

    return h->clock_ms;
}

static void wire_to_net(const struct micros_vfs_socket_addr_wire *w, struct micros_net_addr *a)
{
    memset(a, 0, sizeof(*a));
    a->family = w->family;
    a->port = bswap16(w->port);
    if (w->family == MICROS_VFS_AF_INET) {
        net_ipv4_to_bytes(w->ipv4, a->ip);
    } else if (w->family == MICROS_VFS_AF_INET6) {
        a->flowinfo = w->ipv4;
        a->scope_id = w->reserved;
        memcpy(a->ip, w->path, 16U);
    }
}

static void net_to_wire(const struct micros_net_addr *a, struct micros_vfs_socket_addr_wire *w)
{
    memset(w, 0, sizeof(*w));
    w->family = a->family;
    w->port = bswap16(a->port);
    if (a->family == MICROS_VFS_AF_INET) {
        w->ipv4 = net_ipv4_from_bytes(a->ip);
    } else if (a->family == MICROS_VFS_AF_INET6) {
        w->ipv4 = a->flowinfo;
        w->reserved = a->scope_id;
        memcpy(w->path, a->ip, 16U);
    }
}

static struct vfs_net_harness *g_active_harness = NULL;

static bool harness_net_call(void *context, struct micros_ipc_message *msg)
{
    (void)context;
    struct vfs_net_harness *h = g_active_harness;
    struct micros_net_io nio = {
        .context = h,
        .tx_frame = harness_net_tx,
        .now_ms = harness_net_now_ms,
    };
    struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)h->xfer;

    ++h->net_calls;
    if (h->fail_next_net_call) {
        h->fail_next_net_call = false;
        return false;
    }
    if (h->fail_next_socket_call && msg->type == MICROS_NET_MESSAGE_SOCKET) {
        h->fail_next_socket_call = false;
        return false;
    }
    if (msg->type == MICROS_NET_MESSAGE_CLOSE) {
        ++h->net_close_calls;
        uint32_t handle = rd32_le(&msg->payload[4]);
        enum micros_vfs_result r = micros_net_socket_close(&h->net, &nio, handle);

        memset(msg, 0, sizeof(*msg));
        msg->type = MICROS_NET_MESSAGE_RESULT;
        wr32_le(&msg->payload[0], MICROS_NET_PROTOCOL_VERSION);
        wr32_le(&msg->payload[4], (uint32_t)(int32_t)r);
        return true;
    }
    if (msg->type == MICROS_NET_MESSAGE_POLL_MASKS) {
        struct micros_net_poll_snapshot snap;

        micros_net_fill_poll_snapshot(&h->net, &snap);
        if (h->force_poll_in) {
            h->force_poll_in = false;
            for (uint32_t k = 0U; k < snap.count; ++k) {
                snap.events[k] |= MICROS_NET_POLL_IN;
            }
        }
        memcpy(h->vfs.state.client_page, &snap, sizeof(snap));
        memset(msg, 0, sizeof(*msg));
        msg->type = MICROS_NET_MESSAGE_RESULT;
        wr32_le(&msg->payload[0], MICROS_NET_PROTOCOL_VERSION);
        wr32_le(&msg->payload[4], (uint32_t)(int32_t)MICROS_VFS_RESULT_OK);
        wr32_le(&msg->payload[8], snap.count);
        return true;
    }
    if (msg->type != MICROS_NET_MESSAGE_SOCKET) {
        return false;
    }

    uint32_t cmd = rd32_le(&msg->payload[4]);
    uint32_t handle = rd32_le(&msg->payload[8]);
    uint32_t arg0 = rd32_le(&msg->payload[12]);
    uint32_t arg1 = rd32_le(&msg->payload[16]);
    uint32_t grant = rd32_le(&msg->payload[20]);
    uint32_t grant_len = rd32_le(&msg->payload[24]);
    enum micros_vfs_result res = MICROS_VFS_RESULT_OK;
    uint32_t v0 = 0U;
    uint32_t v1 = 0U;

    switch (cmd) {
    case MICROS_NET_SOCK_CREATE: {
        uint32_t nh = 0U;

        res = micros_net_socket_create_ns(
            &h->net, (uint8_t)arg1, (uint16_t)handle, (uint16_t)(arg0 & 0xffU),
            (uint8_t)((arg0 >> 16) & 0xffU), (arg0 & 0x8000U) != 0U, &nh
        );
        v0 = nh;
        v1 = res == MICROS_VFS_RESULT_OK ? ((uint32_t)micros_net_socket_poll_mask(&h->net, nh) << 16) : 0U;
        break;
    }
    case MICROS_NET_SOCK_BIND: {
        struct micros_net_addr addr;

        memcpy(wire, h->vfs.state.client_page, sizeof(*wire));
        wire_to_net(&wire->addr, &addr);
        res = micros_net_socket_bind(&h->net, handle, &addr);
        v1 = (uint32_t)micros_net_socket_poll_mask(&h->net, handle) << 16;
        break;
    }
    case MICROS_NET_SOCK_LISTEN:
        res = micros_net_socket_listen(&h->net, handle, arg0);
        v1 = (uint32_t)micros_net_socket_poll_mask(&h->net, handle) << 16;
        break;
    case MICROS_NET_SOCK_ACCEPT: {
        uint32_t nh = 0U;
        struct micros_net_addr peer;

        memset(&peer, 0, sizeof(peer));
        res = micros_net_socket_accept(&h->net, handle, &nh, &peer);
        if (res == MICROS_VFS_RESULT_OK && grant != MICROS_GRANT_NONE) {
            memset(wire, 0, sizeof(*wire));
            net_to_wire(&peer, &wire->addr);
            memcpy(h->vfs.state.client_page, wire, sizeof(*wire));
        }
        v0 = nh;
        uint16_t lpm = micros_net_socket_poll_mask(&h->net, handle);

        v1 = res == MICROS_VFS_RESULT_OK
            ? (((uint32_t)micros_net_socket_poll_mask(&h->net, nh) << 16) | lpm)
            : ((uint32_t)lpm << 16);
        break;
    }
    case MICROS_NET_SOCK_CONNECT: {
        struct micros_net_addr addr;

        memcpy(wire, h->vfs.state.client_page, sizeof(*wire));
        wire_to_net(&wire->addr, &addr);
        res = micros_net_socket_connect(&h->net, &nio, handle, &addr, arg0 != 0U);
        v1 = (uint32_t)micros_net_socket_poll_mask(&h->net, handle) << 16;
        break;
    }
    case MICROS_NET_SOCK_SEND: {
        size_t sent = 0U;
        struct micros_net_addr dst;
        const struct micros_net_addr *dst_ptr = NULL;

        memcpy(h->xfer, h->vfs.state.client_page, grant_len);
        if (wire->addr.family != MICROS_VFS_AF_UNSPEC) {
            wire_to_net(&wire->addr, &dst);
            dst_ptr = &dst;
        }
        res = micros_net_socket_send(
            &h->net, &nio, handle, h->xfer + sizeof(*wire), arg1, arg0, dst_ptr, &sent
        );
        v0 = (uint32_t)sent;
        v1 = (uint32_t)micros_net_socket_poll_mask(&h->net, handle) << 16;
        break;
    }
    case MICROS_NET_SOCK_RECV: {
        size_t got = 0U;
        struct micros_net_addr src;
        uint32_t oflags = 0U;

        memset(wire, 0, sizeof(*wire));
        memset(&src, 0, sizeof(src));
        res = micros_net_socket_recv(
            &h->net, &nio, handle, h->xfer + sizeof(*wire), arg1, arg0, &got, &src, &oflags
        );
        if (res == MICROS_VFS_RESULT_OK) {
            size_t cb = got < arg1 ? got : arg1;

            net_to_wire(&src, &wire->addr);
            wire->data_len = (uint32_t)got;
            wire->flags = oflags;
            memcpy(h->vfs.state.client_page, h->xfer, sizeof(*wire) + cb);
        }
        v0 = (uint32_t)got;
        v1 = (oflags & 0xffffU) | ((uint32_t)micros_net_socket_poll_mask(&h->net, handle) << 16);
        break;
    }
    case MICROS_NET_SOCK_SHUTDOWN:
        res = micros_net_socket_shutdown(&h->net, &nio, handle, arg0);
        v1 = (uint32_t)micros_net_socket_poll_mask(&h->net, handle) << 16;
        break;
    case MICROS_NET_SOCK_GETSOCKNAME:
    case MICROS_NET_SOCK_GETPEERNAME: {
        struct micros_net_addr addr;

        memset(&addr, 0, sizeof(addr));
        res = cmd == MICROS_NET_SOCK_GETSOCKNAME
            ? micros_net_socket_getsockname(&h->net, handle, &addr)
            : micros_net_socket_getpeername(&h->net, handle, &addr);
        if (res == MICROS_VFS_RESULT_OK) {
            memset(wire, 0, sizeof(*wire));
            net_to_wire(&addr, &wire->addr);
            memcpy(h->vfs.state.client_page, wire, sizeof(*wire));
        }
        break;
    }
    case MICROS_NET_SOCK_GETSOCKOPT: {
        uint32_t olen = 0U;

        memset(wire, 0, sizeof(*wire));
        res = micros_net_socket_getsockopt(&h->net, handle, arg0, arg1, wire->opt_val, &olen);
        if (res == MICROS_VFS_RESULT_OK) {
            wire->data_len = olen;
            memcpy(h->vfs.state.client_page, wire, sizeof(*wire));
        }
        v0 = olen;
        break;
    }
    case MICROS_NET_SOCK_SETSOCKOPT:
        memcpy(wire, h->vfs.state.client_page, sizeof(*wire));
        res = micros_net_socket_setsockopt(&h->net, handle, arg0, arg1, wire->opt_val, wire->data_len);
        break;
    default:
        res = MICROS_VFS_RESULT_BAD_TYPE;
        break;
    }

    memset(msg, 0, sizeof(*msg));
    msg->type = MICROS_NET_MESSAGE_RESULT;
    wr32_le(&msg->payload[0], MICROS_NET_PROTOCOL_VERSION);
    wr32_le(&msg->payload[4], (uint32_t)(int32_t)res);
    wr32_le(&msg->payload[8], v0);
    wr32_le(&msg->payload[12], v1);
    return true;
}

static bool harness_query_net_info(void *ctx, struct micros_net_info_snapshot *out)
{
    (void)ctx;
    micros_net_fill_info_snapshot(&g_active_harness->net, out);
    return true;
}

static bool harness_query_net_routes(void *ctx, struct micros_net_route_snapshot *out)
{
    (void)ctx;
    micros_net_fill_route_snapshot(&g_active_harness->net, out);
    return true;
}

static bool harness_query_net_routes_fail(void *ctx, struct micros_net_route_snapshot *out)
{
    (void)ctx;
    (void)out;
    return false;
}

static bool harness_query_net_fw(void *ctx, struct micros_net_fw_snapshot *out)
{
    (void)ctx;
    micros_net_fill_fw_snapshot(&g_active_harness->net, g_active_harness->clock_ms, out);
    return true;
}

static bool harness_query_net_conntrack(void *ctx, struct micros_net_conntrack_snapshot *out)
{
    (void)ctx;
    micros_net_fill_conntrack_snapshot(&g_active_harness->net, g_active_harness->clock_ms, out);
    return true;
}

static bool harness_query_net_wg(void *ctx, struct micros_net_wg_snapshot *out)
{
    (void)ctx;
    micros_net_fill_wg_snapshot(&g_active_harness->net, out);
    return true;
}

static bool harness_query_net_info_ns(void *ctx, uint8_t ns, struct micros_net_info_snapshot *out)
{
    (void)ctx;
    micros_net_fill_info_snapshot_ns(&g_active_harness->net, ns, out);
    return true;
}

static bool harness_query_net_routes_ns(void *ctx, uint8_t ns, struct micros_net_route_snapshot *out)
{
    (void)ctx;
    micros_net_fill_route_snapshot_ns(&g_active_harness->net, ns, out);
    return true;
}

static bool harness_query_net_netns(void *ctx, uint8_t ns, struct micros_net_netns_snapshot *out)
{
    (void)ctx;
    micros_net_fill_netns_snapshot(&g_active_harness->net, ns, out);
    return true;
}

static bool harness_query_net_nat(void *ctx, uint8_t ns, struct micros_net_nat_snapshot *out)
{
    (void)ctx;
    micros_net_fill_nat_snapshot(&g_active_harness->net, ns, g_active_harness->clock_ms, out);
    return true;
}

static bool harness_query_net_routes6_ns(void *ctx, uint8_t ns, struct micros_net_route6_snapshot *out)
{
    (void)ctx;
    micros_net_fill_route6_snapshot_ns(&g_active_harness->net, ns, out);
    return true;
}

static bool harness_query_net_fw_ns(void *ctx, uint8_t ns, struct micros_net_fw_snapshot *out)
{
    (void)ctx;
    micros_net_fill_fw_snapshot_ns(&g_active_harness->net, ns, g_active_harness->clock_ms, out);
    return true;
}

static bool harness_query_net_conntrack_ns(void *ctx, uint8_t ns, struct micros_net_conntrack_snapshot *out)
{
    (void)ctx;
    micros_net_fill_conntrack_snapshot_ns(&g_active_harness->net, ns, g_active_harness->clock_ms, out);
    return true;
}

static bool harness_query_net_bridge(void *ctx, uint8_t ns, struct micros_net_bridge_snapshot *out)
{
    (void)ctx;
    micros_net_fill_bridge_snapshot(&g_active_harness->net, ns, g_active_harness->clock_ms, out);
    return true;
}

static micros_endpoint_t harness_net_refresh(void *ctx, bool force_refresh)
{
    (void)ctx;
    (void)force_refresh;
    struct vfs_net_harness *h = g_active_harness;

    if (h->ds_net_endpoint != 0U) {
        h->vfs.fixture.net_endpoint = h->ds_net_endpoint;
        return h->ds_net_endpoint;
    }
    return h->vfs.state.net_endpoint;
}

static enum micros_vfs_result harness_perf_control(
    void *ctx,
    const struct micros_perf_control_req *req
)
{
    (void)ctx;
    struct vfs_net_harness *h = g_active_harness;

    if (req->op == MICROS_PERF_CTL_INJECT_FAULT) {
        ++h->perf_fault_injected;
        return MICROS_VFS_RESULT_OK;
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result harness_net_config(
    void *ctx,
    const struct micros_net_config_req *req,
    uint32_t *val_out
)
{
    (void)ctx;
    struct vfs_net_harness *h = g_active_harness;
    struct micros_net_io nio = {
        .context = h,
        .tx_frame = harness_net_tx,
        .now_ms = harness_net_now_ms,
    };

    if (req->cmd == MICROS_NET_CFG_INJECT_FAULT) {
        ++h->net_fault_injected;
        return MICROS_VFS_RESULT_OK;
    }
    return micros_net_config(&h->net, &nio, req, val_out);
}

static bool init_harness(struct vfs_net_harness *h)
{
    static const uint8_t mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };

    memset(h, 0, sizeof(*h));
    CHECK(vfs_core_test_initialize_full(&h->vfs));
    h->vfs.state.net_endpoint = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 7U);
    h->vfs.state.rs_endpoint = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 10U);
    h->vfs.fixture.net_endpoint = h->vfs.state.net_endpoint;
    h->ds_net_endpoint = h->vfs.state.net_endpoint;
    h->io = h->vfs.fixture.io;
    h->io.net_call = harness_net_call;
    h->io.net_refresh_endpoint = harness_net_refresh;
    h->io.perf_control = harness_perf_control;
    h->io.query_net_info = harness_query_net_info;
    h->io.query_net_routes = harness_query_net_routes;
    h->io.query_net_fw = harness_query_net_fw;
    h->io.query_net_conntrack = harness_query_net_conntrack;
    h->io.query_net_wg = harness_query_net_wg;
    h->io.query_net_info_ns = harness_query_net_info_ns;
    h->io.query_net_routes_ns = harness_query_net_routes_ns;
    h->io.query_net_routes6_ns = harness_query_net_routes6_ns;
    h->io.query_net_fw_ns = harness_query_net_fw_ns;
    h->io.query_net_conntrack_ns = harness_query_net_conntrack_ns;
    h->io.query_net_netns = harness_query_net_netns;
    h->io.query_net_nat = harness_query_net_nat;
    h->io.query_net_bridge = harness_query_net_bridge;
    h->io.net_config = harness_net_config;
    micros_net_init(&h->net, mac);
    h->clock_ms = 1000U;
    g_active_harness = h;
    return true;
}

static bool vfs_dispatch(
    struct vfs_net_harness *h,
    const struct micros_vfs_request *req,
    struct micros_vfs_result_action *act
)
{
    return micros_vfs_handle_request(&h->vfs.state, req, &h->io, act) == MICROS_VFS_CORE_OK;
}

static bool add_grant(
    struct vfs_net_harness *h,
    micros_endpoint_t ep,
    const void *data,
    size_t len,
    uint32_t perm,
    micros_grant_t *out
)
{
    micros_grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, ep, perm, (const uint8_t *)data, len
    );

    if (g == MICROS_GRANT_NONE) {
        return false;
    }
    *out = g;
    return true;
}

static bool test_vfs_net_tcp_ipv6_raw_and_unix(void)
{
    static struct vfs_net_harness h;
    struct micros_vfs_result_action act;
    struct micros_vfs_socket_wire w;
    uint8_t buf[MICROS_VFS_TRANSFER_MAX];
    micros_endpoint_t p1;
    micros_endpoint_t p2 = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 10U);
    enum micros_vfs_trusted_result trusted = MICROS_VFS_TRUSTED_OK;

    CHECK(init_harness(&h));
    p1 = h.vfs.application_endpoint;
    CHECK(micros_vfs_attach_console(&h.vfs.state, p2, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);

    /* 1. IPv6 TCP listen -> blocking accept -> connect -> notification wakes accept -> write/read */
    struct micros_vfs_request req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = MICROS_VFS_AF_INET6;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_STREAM;
    CHECK(vfs_dispatch(&h, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    uint32_t srv_fd = act.descriptor;

    /* Set IPV6_V6ONLY = 1 and read it back */
    memset(&w, 0, sizeof(w));
    w.opt_val[0] = 1U;
    w.data_len = 4U;
    micros_grant_t g = MICROS_GRANT_NONE;
    CHECK(add_grant(&h, p1, &w, sizeof(w), MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = srv_fd;
    req.command = MICROS_VFS_SOCKET_SETSOCKOPT;
    req.argument = ((uint32_t)MICROS_VFS_IPPROTO_IPV6 << 16) | MICROS_VFS_IPV6_V6ONLY;
    req.grant = g;
    req.count = sizeof(w);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    memset(&w, 0, sizeof(w));
    CHECK(add_grant(&h, p1, &w, sizeof(w), MICROS_GRANT_PERMISSION_WRITE, &g));
    req.command = MICROS_VFS_SOCKET_GETSOCKOPT;
    req.grant = g;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    memcpy(&w, vfs_test_fixture_application_bytes(&h.vfs.fixture, g), sizeof(w));
    CHECK(w.opt_val[0] == 1U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    /* Bind ::1:7000 and listen */
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_INET6;
    w.addr.port = bswap16(7000U);
    w.addr.path[15] = 1U;
    CHECK(add_grant(&h, p1, &w, sizeof(w), MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = srv_fd;
    req.command = MICROS_VFS_SOCKET_BIND;
    req.grant = g;
    req.count = sizeof(w);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = srv_fd;
    req.command = MICROS_VFS_SOCKET_LISTEN;
    req.argument = 4U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Blocking accept from p1 -> queues waiter (act.active == false) */
    memset(&w, 0, sizeof(w));
    micros_grant_t acc_grant = MICROS_GRANT_NONE;
    CHECK(add_grant(&h, p1, &w, sizeof(w), MICROS_GRANT_PERMISSION_WRITE, &acc_grant));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = srv_fd;
    req.command = MICROS_VFS_SOCKET_ACCEPT;
    req.grant = acc_grant;
    req.count = sizeof(w);
    CHECK(vfs_dispatch(&h, &req, &act) && !act.active);

    /* p2 creates AF_INET6 STREAM socket and connects to ::1:7000 */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p2;
    req.descriptor = MICROS_VFS_AF_INET6;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_STREAM;
    CHECK(vfs_dispatch(&h, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    uint32_t cli_fd = act.descriptor;

    struct micros_vfs_socket_wire cw;
    memset(&cw, 0, sizeof(cw));
    cw.addr.family = MICROS_VFS_AF_INET6;
    cw.addr.port = bswap16(7000U);
    cw.addr.path[15] = 1U;
    CHECK(add_grant(&h, p2, &cw, sizeof(cw), MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p2;
    req.descriptor = cli_fd;
    req.command = MICROS_VFS_SOCKET_CONNECT;
    req.grant = g;
    req.count = sizeof(cw);
    CHECK(vfs_dispatch(&h, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    /* Deliver NET readiness notification -> wakes p1's blocked accept! */
    h.vfs.fixture.async_reply_count = 0;
    CHECK(micros_vfs_handle_net_notification(&h.vfs.state, &h.io) == MICROS_VFS_CORE_OK);
    CHECK(h.vfs.fixture.async_reply_count == 1
          && h.vfs.fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);
    uint32_t acc_fd = h.vfs.fixture.async_replies[0].descriptor;
    memcpy(&w, vfs_test_fixture_application_bytes(&h.vfs.fixture, acc_grant), sizeof(w));
    CHECK(w.addr.family == MICROS_VFS_AF_INET6 && w.addr.path[15] == 1U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, acc_grant));

    /* p2 writes "hello-v6" via VFS WRITE, p1 reads via VFS READ */
    static const uint8_t payload[] = "hello-v6";
    CHECK(add_grant(&h, p2, payload, 8U, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_WRITE);
    req.source = p2;
    req.descriptor = cli_fd;
    req.grant = g;
    req.count = 8U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 8U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    memset(buf, 0, sizeof(buf));
    CHECK(add_grant(&h, p1, buf, 16U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_READ);
    req.source = p1;
    req.descriptor = acc_fd;
    req.grant = g;
    req.count = 16U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK
          && act.transferred_count == 8U
          && memcmp(vfs_test_fixture_application_bytes(&h.vfs.fixture, g), "hello-v6", 8U) == 0);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    /* 2. SOCK_RAW ICMPv4 loopback echo via VFS */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = MICROS_VFS_AF_INET;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_RAW | ((uint32_t)MICROS_VFS_IPPROTO_ICMP << 16);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    uint32_t raw_fd = act.descriptor;

    memset(buf, 0, sizeof(buf));
    struct micros_vfs_socket_wire *sw = (struct micros_vfs_socket_wire *)buf;
    sw->addr.family = MICROS_VFS_AF_INET;
    sw->addr.ipv4 = 0x0100007fU; /* 127.0.0.1 in LE network order */
    sw->data_len = 8U;
    uint8_t *icmp = buf + sizeof(*sw);
    icmp[0] = 8U; /* Echo Request */
    icmp[4] = 0x12U;
    icmp[5] = 0x34U;
    icmp[6] = 0x00U;
    icmp[7] = 0x01U;
    uint16_t csum = net_ipv4_checksum(icmp, 8U);
    icmp[2] = (uint8_t)(csum >> 8);
    icmp[3] = (uint8_t)csum;
    CHECK(add_grant(&h, p1, buf, sizeof(*sw) + 8U, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = raw_fd;
    req.command = MICROS_VFS_SOCKET_SEND;
    req.grant = g;
    req.count = (uint32_t)(sizeof(*sw) + 8U);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 8U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    memset(buf, 0, sizeof(buf));
    CHECK(add_grant(&h, p1, buf, sizeof(*sw) + 64U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = raw_fd;
    req.command = MICROS_VFS_SOCKET_RECV;
    req.argument = MICROS_VFS_MSG_DONTWAIT;
    req.grant = g;
    req.count = (uint32_t)(sizeof(*sw) + 64U);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 28U);
    memcpy(buf, vfs_test_fixture_application_bytes(&h.vfs.fixture, g), sizeof(*sw) + 28U);
    CHECK(buf[sizeof(*sw) + 20U] == 8U); /* First packet on loopback: echoed Echo Request (type 8) */
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    memset(buf, 0, sizeof(buf));
    CHECK(add_grant(&h, p1, buf, sizeof(*sw) + 64U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req.grant = g;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 28U);
    memcpy(buf, vfs_test_fixture_application_bytes(&h.vfs.fixture, g), sizeof(*sw) + 28U);
    CHECK(buf[sizeof(*sw) + 20U] == 0U); /* Second packet on loopback: ICMP Echo Reply (type 0) */
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    /* 3. AF_UNIX remains local in VFS even when NET is active */
    uint32_t net_calls_before = h.net_calls;
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = MICROS_VFS_AF_UNIX;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_STREAM;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    uint32_t unix_fd = act.descriptor;
    CHECK(h.net_calls == net_calls_before);

    /* 4. Review regressions:
     *    (a) NET socket ops + notification wakeups while TTY holds backend_page
     *    (b) RECV with max_fds > 0 (recvmsg with msg_control) + bad write grant non-destructive
     *    (c) CREATE rejects proto > 255 with PROTO_NO_SUPPORT */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = MICROS_VFS_AF_INET;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_STREAM | (UINT32_C(256) << 16);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_PROTO_NO_SUPPORT);

    /* Start a real pending async TTY console read from p3 that retains state->backend_page */
    micros_endpoint_t p3 = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 11U);
    uint8_t tty_buf[16];
    micros_grant_t tty_grant = MICROS_GRANT_NONE;

    CHECK(micros_vfs_attach_console(&h.vfs.state, p3, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    memset(tty_buf, 0, sizeof(tty_buf));
    CHECK(add_grant(&h, p3, tty_buf, sizeof(tty_buf), MICROS_GRANT_PERMISSION_WRITE, &tty_grant));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_READ);
    req.source = p3;
    req.descriptor = 0U; /* stdin console */
    req.grant = tty_grant;
    req.count = sizeof(tty_buf);
    CHECK(vfs_dispatch(&h, &req, &act) && !act.active);
    CHECK(h.vfs.state.backend_page_owner == MICROS_VFS_PAGE_TTY_READ);
    h.vfs.state.backend_page[0] = 0xA5U;

    static const uint8_t msg2[] = "tty-live";
    CHECK(add_grant(&h, p2, msg2, 8U, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_WRITE);
    req.source = p2;
    req.descriptor = cli_fd;
    req.grant = g;
    req.count = 8U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 8U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    /* Pre-validated bad (READ-only) write grant on RECV must fail GRANT without consuming "tty-live"! */
    memset(buf, 0, sizeof(buf));
    CHECK(add_grant(&h, p1, buf, sizeof(*sw) + 16U, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = p1;
    req.descriptor = acc_fd;
    req.command = MICROS_VFS_SOCKET_RECV;
    req.argument = MICROS_VFS_MSG_DONTWAIT | (UINT32_C(4) << 16); /* max_fds = 4 (recvmsg) */
    req.grant = g;
    req.count = (uint32_t)(sizeof(*sw) + 16U);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_GRANT);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    /* Valid WRITE grant with max_fds = 4 still reads intact "tty-live" and leaves backend_page untouched! */
    memset(buf, 0, sizeof(buf));
    CHECK(add_grant(&h, p1, buf, sizeof(*sw) + 16U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req.grant = g;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 8U);
    memcpy(buf, vfs_test_fixture_application_bytes(&h.vfs.fixture, g), sizeof(*sw) + 8U);
    CHECK(memcmp(buf + sizeof(*sw), "tty-live", 8U) == 0);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
    CHECK(micros_vfs_handle_net_notification(&h.vfs.state, &h.io) == MICROS_VFS_CORE_OK);
    CHECK(h.vfs.state.backend_page_owner == MICROS_VFS_PAGE_TTY_READ
          && h.vfs.state.backend_page[0] == 0xA5U);

    /* Detach p3 cleanly (cancels pending TTY read and releases backend_page) */
    CHECK(micros_vfs_detach(&h.vfs.state, p3, &h.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, tty_grant));

    /* Close all descriptors and validate VFS invariants */
    uint32_t p1_fds[4] = { srv_fd, acc_fd, raw_fd, unix_fd };
    for (size_t i = 0; i < 4U; ++i) {
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
        req.source = p1;
        req.descriptor = p1_fds[i];
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = p2;
    req.descriptor = cli_fd;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(micros_vfs_detach(&h.vfs.state, p2, &h.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool dispatch_path_req(
    struct vfs_net_harness *h,
    micros_endpoint_t ep,
    uint32_t msg_type,
    const char *path,
    uint32_t open_flags,
    uint32_t mode,
    struct micros_vfs_result_action *act
)
{
    micros_grant_t pg = MICROS_GRANT_NONE;
    size_t plen = strlen(path) + 1U;

    CHECK(add_grant(h, ep, path, plen, MICROS_GRANT_PERMISSION_READ, &pg));
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, msg_type);
    req.source = ep;
    req.grant = pg;
    req.path_length = (uint32_t)plen;
    req.open_flags = open_flags;
    req.mode = mode;
    bool ok = vfs_dispatch(h, &req, act);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, pg));
    return ok;
}

static bool read_proc_file(
    struct vfs_net_harness *h,
    micros_endpoint_t ep,
    const char *path,
    char *out,
    size_t cap
)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    micros_grant_t g = MICROS_GRANT_NONE;

    CHECK(dispatch_path_req(h, ep, MICROS_VFS_MESSAGE_OPEN, path, MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    uint32_t fd = act.descriptor;

    memset(out, 0, cap);
    CHECK(add_grant(h, ep, out, cap - 1U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_READ);
    req.source = ep;
    req.descriptor = fd;
    req.grant = g;
    req.count = (uint32_t)(cap - 1U);
    CHECK(vfs_dispatch(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    size_t n = (size_t)act.transferred_count;
    memcpy(out, vfs_test_fixture_application_bytes(&h->vfs.fixture, g), n);
    out[n] = '\0';
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));

    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = ep;
    req.descriptor = fd;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool write_net_ctl(
    struct vfs_net_harness *h,
    micros_endpoint_t ep,
    const char *cmd,
    enum micros_vfs_result expect_res
)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    micros_grant_t g = MICROS_GRANT_NONE;

    CHECK(dispatch_path_req(
        h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/ctl",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC, 0U, &act
    ) && act.result == MICROS_VFS_RESULT_OK);
    uint32_t fd = act.descriptor;

    size_t len = strlen(cmd);
    CHECK(add_grant(h, ep, cmd, len, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_WRITE);
    req.source = ep;
    req.descriptor = fd;
    req.grant = g;
    req.count = (uint32_t)len;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == expect_res);
    if (expect_res == MICROS_VFS_RESULT_OK) {
        CHECK(act.transferred_count == len);
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));

    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = ep;
    req.descriptor = fd;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool test_proc_net_ctl_and_telemetry(void)
{
    static struct vfs_net_harness h;
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    char text[2048];
    micros_endpoint_t root_ep;
    micros_endpoint_t user_ep = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 12U);
    enum micros_vfs_trusted_result trusted = MICROS_VFS_TRUSTED_OK;

    CHECK(init_harness(&h));
    root_ep = h.vfs.application_endpoint;
    CHECK(micros_vfs_attach_console(&h.vfs.state, user_ep, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    /* Drop user_ep to unprivileged uid 1000 */
    for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
        if (h.vfs.state.processes[i].endpoint == user_ep) {
            h.vfs.state.processes[i].ruid = 1000U;
            h.vfs.state.processes[i].euid = 1000U;
        }
    }

    /* 1. Permission boundaries on /proc/net/ctl */
    CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/ctl", MICROS_VFS_OPEN_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);

    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/ctl", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);

    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/net/ctl", 0U, MICROS_VFS_W_OK, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/net/ctl", 0U, MICROS_VFS_W_OK, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);

    /* Root opens /proc/net/ctl, drops euid to 1000 -> write() must fail with EPERM */
    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/ctl", MICROS_VFS_OPEN_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    uint32_t ctl_fd = act.descriptor;
    size_t root_slot = 0U;
    for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
        if (h.vfs.state.processes[i].endpoint == root_ep) {
            root_slot = i;
            h.vfs.state.processes[i].euid = 1000U;
        }
    }
    micros_grant_t g = MICROS_GRANT_NONE;
    CHECK(add_grant(&h, root_ep, "fw enable\n", 10U, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_WRITE);
    req.source = root_ep;
    req.descriptor = ctl_fd;
    req.grant = g;
    req.count = 10U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
    h.vfs.state.processes[root_slot].euid = 0U;
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = root_ep;
    req.descriptor = ctl_fd;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 2. Interface, route, ARP, and firewall mutations via /proc/net/ctl reflect live in procfs */
    CHECK(write_net_ctl(&h, root_ep, "iface eth0 mtu 1400\n", MICROS_VFS_RESULT_OK));
    CHECK(read_proc_file(&h, root_ep, "/proc/net/dev", text, sizeof(text)));
    CHECK(strstr(text, "eth0 UP 1400 ") != NULL);

    CHECK(write_net_ctl(&h, root_ep, "route add 192.168.77.0 255.255.255.0 10.0.2.2 25 eth0\n", MICROS_VFS_RESULT_OK));
    CHECK(read_proc_file(&h, root_ep, "/proc/net/route", text, sizeof(text)));
    CHECK(strstr(text, "eth0 192.168.77.0 10.0.2.2 0003 0 0 25 255.255.255.0 1400") != NULL);

    CHECK(write_net_ctl(&h, root_ep, "arp set 10.0.2.88 52:54:00:aa:bb:cc\n", MICROS_VFS_RESULT_OK));
    CHECK(read_proc_file(&h, root_ep, "/proc/net/arp", text, sizeof(text)));
    CHECK(strstr(text, "10.0.2.88 0x1 0x6 52:54:00:aa:bb:cc * eth0") != NULL);

    CHECK(write_net_ctl(&h, root_ep, "fw enable\n", MICROS_VFS_RESULT_OK));
    CHECK(write_net_ctl(&h, root_ep, "fw policy in drop\n", MICROS_VFS_RESULT_OK));
    CHECK(write_net_ctl(&h, root_ep, "fw add 0 in allow ipv4 tcp eth0 10.0.2.0/24 any any 8080:8080 syn\n", MICROS_VFS_RESULT_OK));
    CHECK(write_net_ctl(&h, root_ep, "fw add 0 in allow ipv6 tcp eth0 fd00::/64 any any 8081:8081 none\n", MICROS_VFS_RESULT_OK));
    CHECK(read_proc_file(&h, root_ep, "/proc/net/fw", text, sizeof(text)));
    CHECK(strstr(text, "fw enabled=1 in_policy=drop out_policy=allow skip_lo=1 rules=2 ") != NULL);
    CHECK(strstr(text, "1 in allow ipv4 tcp eth0 10.0.2.0/24 any any 8080:8080 syn ") != NULL);
    CHECK(strstr(text, "2 in allow ipv6 tcp eth0 fd00::/64 any any 8081:8081 none ") != NULL);

    /* Trigger a loopback conntrack flow with skip_lo=0 and verify /proc/net/conntrack */
    CHECK(write_net_ctl(&h, root_ep, "fw skip-lo 0\n", MICROS_VFS_RESULT_OK));
    CHECK(write_net_ctl(&h, root_ep, "fw add 0 in allow ipv4 icmp lo any any any any none\n", MICROS_VFS_RESULT_OK));
    uint8_t echo[8] = {8U, 0U, 0U, 0U, 0x00U, 0x42U, 0x00U, 0x01U};
    uint16_t ck = net_ipv4_checksum(echo, sizeof(echo));
    echo[2] = (uint8_t)(ck >> 8);
    echo[3] = (uint8_t)ck;
    struct micros_net_io nio = { .context = &h, .tx_frame = harness_net_tx, .now_ms = harness_net_now_ms };
    CHECK(net_ipv4_tx(&h.net, &nio, 0U, 0U, net_ipv4_make(127, 0, 0, 1), MICROS_VFS_IPPROTO_ICMP, 64U, echo, sizeof(echo)));
    CHECK(read_proc_file(&h, root_ep, "/proc/net/conntrack", text, sizeof(text)));
    CHECK(strstr(text, "ipv4 icmp ESTABLISHED lo 127.0.0.1:66 127.0.0.1:0") != NULL);

    /* Malformed commands rejected cleanly with MALFORMED */
    CHECK(write_net_ctl(&h, root_ep, "bogus command\n", MICROS_VFS_RESULT_MALFORMED));
    CHECK(write_net_ctl(&h, root_ep, "fw add 0 in allow ipv4 tcp eth0 bad/99 any any 80 none\n", MICROS_VFS_RESULT_MALFORMED));

    /* 3. Stage N9: WireGuard /proc/net/wg + /proc/net/ctl wg commands + secret non-disclosure */
    {
        /* RFC 7748 Alice private key & Bob public key in canonical Base64 */
        const char *alice_sk_b64 = "dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=";
        const char *alice_pk_b64 = "hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=";
        const char *bob_pk_b64 = "3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=";
        const char *psk_b64 = "WlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlo=";
        char cmd[240];

        CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/wg", MICROS_VFS_OPEN_WRITE, 0U, &act)
              && act.result == MICROS_VFS_RESULT_READ_ONLY);

        snprintf(cmd, sizeof(cmd), "wg iface privkey %s port 51820\n", alice_sk_b64);
        CHECK(write_net_ctl(&h, root_ep, cmd, MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "iface wg0 addr 10.200.0.2 mask 255.255.255.0 mtu 1420 up\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "wg ipv6 fd10:200::2/64\n", MICROS_VFS_RESULT_OK));
        snprintf(cmd, sizeof(cmd), "wg peer %s endpoint 10.0.2.2:51820 keepalive 25 replace-allowed\n", bob_pk_b64);
        CHECK(write_net_ctl(&h, root_ep, cmd, MICROS_VFS_RESULT_OK));
        snprintf(cmd, sizeof(cmd), "wg psk %s %s\n", bob_pk_b64, psk_b64);
        CHECK(write_net_ctl(&h, root_ep, cmd, MICROS_VFS_RESULT_OK));
        snprintf(cmd, sizeof(cmd), "wg allow %s 10.200.0.0/24\n", bob_pk_b64);
        CHECK(write_net_ctl(&h, root_ep, cmd, MICROS_VFS_RESULT_OK));
        snprintf(cmd, sizeof(cmd), "wg allow %s fd10:200::/64\n", bob_pk_b64);
        CHECK(write_net_ctl(&h, root_ep, cmd, MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "fw add 0 in allow ipv4 icmp wg0 any any any any none\n", MICROS_VFS_RESULT_OK));

        /* Unprivileged user can read public /proc/net/wg, which MUST NEVER disclose privkey or PSK */
        CHECK(read_proc_file(&h, user_ep, "/proc/net/wg", text, sizeof(text)));
        CHECK(strstr(text, "wg0 UP port=51820 mtu=1420 pub=") != NULL);
        CHECK(strstr(text, alice_pk_b64) != NULL);
        CHECK(strstr(text, bob_pk_b64) != NULL);
        CHECK(strstr(text, "endpoint=10.0.2.2:51820 psk=yes ") != NULL);
        CHECK(strstr(text, "allowed=10.200.0.0/24,fd10:200::/64") != NULL);
        CHECK(strstr(text, alice_sk_b64) == NULL);
        CHECK(strstr(text, psk_b64) == NULL);

        /* wg0 appears in /proc/net/dev, /proc/net/route, and /proc/net/fw */
        CHECK(read_proc_file(&h, root_ep, "/proc/net/dev", text, sizeof(text)));
        CHECK(strstr(text, "wg0 UP 1420 00:00:00:00:00:00 10.200.0.2 255.255.255.0") != NULL);
        CHECK(read_proc_file(&h, root_ep, "/proc/net/route", text, sizeof(text)));
        CHECK(strstr(text, "wg0 10.200.0.0 0.0.0.0 0001 ") != NULL);
        CHECK(read_proc_file(&h, root_ep, "/proc/net/fw", text, sizeof(text)));
        CHECK(strstr(text, " wg0 ") != NULL);

        /* Review regression F4: VFS state invariant holds while /proc/net/wg is open */
        CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/wg", MICROS_VFS_OPEN_READ, 0U, &act)
              && act.result == MICROS_VFS_RESULT_OK);
        uint32_t wg_fd = act.descriptor;

        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
        req.source = user_ep;
        req.descriptor = wg_fd;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        /* Malformed wg Base64, endpoint, and IPv6 /0 rejected cleanly */
        CHECK(write_net_ctl(&h, root_ep, "wg iface privkey not_a_valid_key\n", MICROS_VFS_RESULT_MALFORMED));
        CHECK(write_net_ctl(&h, root_ep, "wg ipv6 fd10:200::2/0\n", MICROS_VFS_RESULT_MALFORMED));
        CHECK(write_net_ctl(&h, root_ep, "wg peer 3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08= endpoint 10.0.2.2:0\n", MICROS_VFS_RESULT_MALFORMED));
        CHECK(write_net_ctl(&h, root_ep, "wg flush\n", MICROS_VFS_RESULT_OK));
    }

    /* Review regression: failed query_net_routes falls back without duplicating /proc/net/route header */
    {
        bool (*orig_qr)(void *, struct micros_net_route_snapshot *) = h.io.query_net_routes;
        bool (*orig_qr_ns)(void *, uint8_t, struct micros_net_route_snapshot *) = h.io.query_net_routes_ns;
        h.io.query_net_routes_ns = NULL;
        h.io.query_net_routes = harness_query_net_routes_fail;
        CHECK(read_proc_file(&h, root_ep, "/proc/net/route", text, sizeof(text)));
        const char *hdr = strstr(text, "Iface Destination Gateway");
        CHECK(hdr != NULL && strstr(hdr + 1, "Iface Destination Gateway") == NULL);
        h.io.query_net_routes = orig_qr;
        h.io.query_net_routes_ns = orig_qr_ns;
    }

    /* Stage N14: netns UNSHARE_NET, veth pair, namespace-scoped /proc/net, and NAT via /proc/net/ctl */
    {
        micros_endpoint_t ct_ep = (micros_endpoint_t)((3U << MICROS_ENDPOINT_SLOT_BITS) | 9U);
        CHECK(micros_vfs_attach_console(&h.vfs.state, ct_ep, 0U, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
        struct micros_vfs_control_request ureq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 91U,
            .lifecycle_token = MICROS_VFS_CONTAINER_UNSHARE_NET | ((uint64_t)ct_ep << 32),
        };
        struct micros_vfs_control_result_action cact = {0};

        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK && cact.descriptor_token == 1U);

        /* Host creates veth0 <-> eth0 in netns 1, configures IPv4 & NAT via /proc/net/ctl */
        CHECK(write_net_ctl(&h, root_ep, "veth add veth0 eth0 netns 1\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "veth set veth0 ip 10.201.1.1/24 up\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, ct_ep, "iface eth0 addr 10.201.1.2 mask 255.255.255.0 up\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, ct_ep, "route add 0.0.0.0 0.0.0.0 10.201.1.1 100 eth0\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "nat forward on\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "nat masq on\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "nat dnat add tcp 18080 10.201.1.2:8080\n", MICROS_VFS_RESULT_OK));

        /* Container root denied host-only NAT and veth add */
        CHECK(write_net_ctl(&h, ct_ep, "nat masq off\n", MICROS_VFS_RESULT_PERM));
        CHECK(write_net_ctl(&h, ct_ep, "veth add a b\n", MICROS_VFS_RESULT_PERM));

        /* Host /proc/net/dev sees lo, eth0, wg0, veth0; container /proc/net/dev sees lo & container eth0 (10.201.1.2), NOT host 10.0.2.15 or veth0! */
        CHECK(read_proc_file(&h, root_ep, "/proc/net/dev", text, sizeof(text)));
        CHECK(strstr(text, "veth0 UP ") != NULL && strstr(text, "10.201.1.1") != NULL);
        CHECK(read_proc_file(&h, ct_ep, "/proc/net/dev", text, sizeof(text)));
        CHECK(strstr(text, "eth0 UP ") != NULL && strstr(text, "10.201.1.2") != NULL);
        CHECK(strstr(text, "veth0") == NULL && strstr(text, "wg0") == NULL);

        /* /proc/net/netns and /proc/net/nat telemetry */
        CHECK(read_proc_file(&h, root_ep, "/proc/net/netns", text, sizeof(text)));
        CHECK(strstr(text, "ns id=1 ") != NULL && strstr(text, "name=veth0 ns=0 peer=eth0 peer_ns=1") != NULL);
        CHECK(read_proc_file(&h, root_ep, "/proc/net/nat", text, sizeof(text)));
        CHECK(strstr(text, "nat ip_forward=1 masquerade=1 ") != NULL
              && strstr(text, "dnat 1 id=1 proto=tcp ext_port=18080 dst=10.201.1.2:8080") != NULL);
        /* Container /proc/net/nat hides host NAT rules */
        CHECK(read_proc_file(&h, ct_ep, "/proc/net/nat", text, sizeof(text)));
        CHECK(strstr(text, "ip_forward=0 masquerade=0") != NULL && strstr(text, "18080") == NULL);

        /* Container /proc/net/route shows custom container veth name "eth0" */
        CHECK(read_proc_file(&h, ct_ep, "/proc/net/route", text, sizeof(text)));
        CHECK(strstr(text, "eth0 0.0.0.0 10.201.1.1") != NULL);

        /* Detach ct_ep -> netns 1 and veth0 automatically reaped! */
        CHECK(micros_vfs_detach(&h.vfs.state, ct_ep, &h.io, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
        CHECK((h.vfs.state.net_ns_used_mask & UINT8_C(0x02)) == 0U);
        CHECK(!h.net.netns[1].in_use && !h.net.veth[0].in_use);
        CHECK(write_net_ctl(&h, root_ep, "nat flush all\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "nat masq off\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, root_ep, "nat forward off\n", MICROS_VFS_RESULT_OK));
    }

    /* Stage N14 regression: open NET socket (and accepted child) pins net_ns after process exits! */
    {
        micros_endpoint_t ep_srv = (micros_endpoint_t)((4U << MICROS_ENDPOINT_SLOT_BITS) | 10U);
        micros_endpoint_t ep_keep = (micros_endpoint_t)((4U << MICROS_ENDPOINT_SLOT_BITS) | 11U);
        struct micros_vfs_control_result_action cact = {0};

        CHECK(micros_vfs_attach_console(&h.vfs.state, ep_srv, 0U, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
        CHECK(micros_vfs_attach_console(&h.vfs.state, ep_keep, 0U, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);

        /* ep_srv unshares into netns 1, creates/binds/listens a TCP socket;
         * ep_keep joins netns 1, connects, ep_srv accepts child afd -> ep_keep exits,
         * ep_srv returns to netns 0 and closes listener sfd -> afd STILL pins netns 1! */
        struct micros_vfs_control_request ureq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 95U,
            .lifecycle_token = MICROS_VFS_CONTAINER_UNSHARE_NET | ((uint64_t)ep_srv << 32),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK && cact.descriptor_token == 1U);

        ureq.lifecycle_token = MICROS_VFS_CONTAINER_SET_NET_NS | ((uint64_t)ep_keep << 32);
        ureq.semantic_pid = 1U;
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

        struct micros_vfs_request sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        struct micros_vfs_result_action sact = {0};
        sreq.source = ep_srv;
        sreq.descriptor = MICROS_VFS_AF_INET;
        sreq.command = MICROS_VFS_SOCKET_CREATE;
        sreq.argument = MICROS_VFS_SOCK_STREAM;
        CHECK(vfs_dispatch(&h, &sreq, &sact) && sact.result == MICROS_VFS_RESULT_OK);
        uint32_t sfd = sact.descriptor;

        struct micros_vfs_socket_wire w = {0};
        micros_grant_t g = MICROS_GRANT_NONE;
        w.addr.family = MICROS_VFS_AF_INET;
        w.addr.port = bswap16(7123U);
        w.addr.path[0] = 127U;
        w.addr.path[3] = 1U;
        CHECK(add_grant(&h, ep_srv, &w, sizeof(w), MICROS_GRANT_PERMISSION_READ, &g));
        sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        sreq.source = ep_srv;
        sreq.descriptor = sfd;
        sreq.command = MICROS_VFS_SOCKET_BIND;
        sreq.grant = g;
        sreq.count = sizeof(w);
        CHECK(vfs_dispatch(&h, &sreq, &sact) && sact.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

        sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        sreq.source = ep_srv;
        sreq.descriptor = sfd;
        sreq.command = MICROS_VFS_SOCKET_LISTEN;
        sreq.argument = 4U;
        CHECK(vfs_dispatch(&h, &sreq, &sact) && sact.result == MICROS_VFS_RESULT_OK);

        sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        sreq.source = ep_keep;
        sreq.descriptor = MICROS_VFS_AF_INET;
        sreq.command = MICROS_VFS_SOCKET_CREATE;
        sreq.argument = MICROS_VFS_SOCK_STREAM;
        CHECK(vfs_dispatch(&h, &sreq, &sact) && sact.result == MICROS_VFS_RESULT_OK);
        uint32_t cfd = sact.descriptor;

        CHECK(add_grant(&h, ep_keep, &w, sizeof(w), MICROS_GRANT_PERMISSION_READ, &g));
        sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        sreq.source = ep_keep;
        sreq.descriptor = cfd;
        sreq.command = MICROS_VFS_SOCKET_CONNECT;
        sreq.grant = g;
        sreq.count = sizeof(w);
        CHECK(vfs_dispatch(&h, &sreq, &sact) && sact.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

        /* ep_srv returns to netns 0 BEFORE accept -> accepted child MUST inherit listener's netns 1! */
        ureq.lifecycle_token = MICROS_VFS_CONTAINER_SET_NET_NS | ((uint64_t)ep_srv << 32);
        ureq.semantic_pid = 0U;
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

        memset(&w, 0, sizeof(w));
        CHECK(add_grant(&h, ep_srv, &w, sizeof(w), MICROS_GRANT_PERMISSION_WRITE, &g));
        sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        sreq.source = ep_srv;
        sreq.descriptor = sfd;
        sreq.command = MICROS_VFS_SOCKET_ACCEPT;
        sreq.grant = g;
        sreq.count = sizeof(w);
        CHECK(vfs_dispatch(&h, &sreq, &sact) && sact.active && sact.result == MICROS_VFS_RESULT_OK);
        uint32_t afd = sact.descriptor;
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

        /* Detach ep_keep (closes cfd + leaves netns 1) and close listener sfd -> afd STILL pins netns 1! */
        CHECK(micros_vfs_detach(&h.vfs.state, ep_keep, &h.io, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
        struct micros_vfs_request creq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
        creq.source = ep_srv;
        creq.descriptor = sfd;
        CHECK(vfs_dispatch(&h, &creq, &sact) && sact.result == MICROS_VFS_RESULT_OK);
        CHECK((h.vfs.state.net_ns_used_mask & UINT8_C(0x02)) != 0U && h.net.netns[1].in_use);
        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

        /* Closing accepted child afd drops last reference to netns 1 -> netns 1 immediately reaped! */
        creq.descriptor = afd;
        CHECK(vfs_dispatch(&h, &creq, &sact) && sact.result == MICROS_VFS_RESULT_OK);
        CHECK((h.vfs.state.net_ns_used_mask & UINT8_C(0x02)) == 0U && !h.net.netns[1].in_use);
        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

        CHECK(micros_vfs_detach(&h.vfs.state, ep_srv, &h.io, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
    }

    /* Consistency closure regressions:
     * (1) Open /proc/net/netns and /proc/net/nat fds pass micros_vfs_state_validate()
     * (2) /proc/net/{wg,fw,conntrack} in netns 1 emit exact canonical schemas
     * (3) "route add ... any" in netns 1 resolves to container's non-eth0 veth */
    {
        micros_endpoint_t ep_c = (micros_endpoint_t)((5U << MICROS_ENDPOINT_SLOT_BITS) | 10U);
        struct micros_vfs_control_result_action cact = {0};

        CHECK(micros_vfs_attach_console(&h.vfs.state, ep_c, 0U, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
        struct micros_vfs_control_request ureq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 98U,
            .lifecycle_token = MICROS_VFS_CONTAINER_UNSHARE_NET | ((uint64_t)ep_c << 32),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK && cact.descriptor_token == 1U);

        /* Hold both /proc/net/netns and /proc/net/nat open simultaneously and validate full VFS state! */
        struct micros_vfs_result_action oact = {0};
        CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/netns",
                                MICROS_VFS_OPEN_READ, 0U, &oact)
              && oact.result == MICROS_VFS_RESULT_OK);
        uint32_t fd_nns = oact.descriptor;
        CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/net/nat",
                                MICROS_VFS_OPEN_READ, 0U, &oact)
              && oact.result == MICROS_VFS_RESULT_OK);
        uint32_t fd_nat = oact.descriptor;

        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

        struct micros_vfs_request creq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
        creq.source = root_ep;
        creq.descriptor = fd_nns;
        CHECK(vfs_dispatch(&h, &creq, &oact) && oact.result == MICROS_VFS_RESULT_OK);
        creq.descriptor = fd_nat;
        CHECK(vfs_dispatch(&h, &creq, &oact) && oact.result == MICROS_VFS_RESULT_OK);

        /* Canonical /proc/net/{wg,fw,conntrack} schema check in netns 1 */
        char pbuf[2048];
        CHECK(read_proc_file(&h, ep_c, "/proc/net/wg", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "ipv4=0.0.0.0 ") != NULL && strstr(pbuf, "ipv6=- ") != NULL
              && strstr(pbuf, "rx_pkts=0 ") != NULL && strstr(pbuf, "tx_bytes=0 ") != NULL);
        CHECK(read_proc_file(&h, ep_c, "/proc/net/fw", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "in_policy=allow out_policy=allow ") != NULL
              && strstr(pbuf, "conntrack=0 in_def_pkts=0 ") != NULL
              && strstr(pbuf, "\nid dir action af proto iface ") != NULL);
        CHECK(read_proc_file(&h, ep_c, "/proc/net/conntrack", pbuf, sizeof(pbuf)));
        CHECK(strcmp(pbuf, "id af proto state iface orig reply ttl_ms pkts bytes\n") == 0);

        /* "route add ... any" inside netns 1 resolves to container's non-eth0 veth ("veth_c") */
        CHECK(write_net_ctl(&h, root_ep, "veth add veth_h veth_c netns 1\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, ep_c, "veth set veth_c ip 10.205.1.2/24 up\n", MICROS_VFS_RESULT_OK));
        CHECK(write_net_ctl(&h, ep_c, "route add 0.0.0.0 0.0.0.0 10.205.1.1 50 any\n", MICROS_VFS_RESULT_OK));
        CHECK(read_proc_file(&h, ep_c, "/proc/net/route", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "veth_c 0.0.0.0 10.205.1.1 0003 ") != NULL);

        /* Review regression: "iface any up" rejected at parser boundary, and veth named "any" reserved! */
        CHECK(write_net_ctl(&h, root_ep, "iface any up\n", MICROS_VFS_RESULT_MALFORMED));
        CHECK(write_net_ctl(&h, root_ep, "veth add any p0\n", MICROS_VFS_RESULT_EXISTS));

        CHECK(micros_vfs_detach(&h.vfs.state, ep_c, &h.io, &trusted) == MICROS_VFS_CORE_OK
              && trusted == MICROS_VFS_TRUSTED_OK);
        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    }

    CHECK(micros_vfs_detach(&h.vfs.state, user_ep, &h.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool write_proc_ctl(
    struct vfs_net_harness *h,
    micros_endpoint_t ep,
    const char *path,
    const char *cmd,
    enum micros_vfs_result expected
)
{
    struct micros_vfs_result_action act;
    struct micros_vfs_request req;
    micros_grant_t g = MICROS_GRANT_NONE;
    size_t clen = strlen(cmd);

    CHECK(dispatch_path_req(h, ep, MICROS_VFS_MESSAGE_OPEN, path,
                            MICROS_VFS_OPEN_WRITE, 0U, &act));
    if (act.result != MICROS_VFS_RESULT_OK) {
        CHECK(act.result == expected);
        return true;
    }
    uint32_t fd = act.descriptor;

    CHECK(add_grant(h, ep, cmd, clen, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_WRITE);
    req.source = ep;
    req.descriptor = fd;
    req.grant = g;
    req.count = (uint32_t)clen;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == expected);
    if (expected == MICROS_VFS_RESULT_OK) {
        CHECK(act.transferred_count == clen);
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));

    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = ep;
    req.descriptor = fd;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool test_vfs_net_reincarnation_and_fault_ctl(void)
{
    static const uint8_t mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    static struct vfs_net_harness h;
    enum micros_vfs_trusted_result trusted = MICROS_VFS_TRUSTED_OK;
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    struct micros_vfs_socket_wire sw;
    micros_grant_t g = MICROS_GRANT_NONE;
    micros_endpoint_t root_ep;
    micros_endpoint_t user_ep;
    micros_endpoint_t net_gen1;
    micros_endpoint_t net_gen2;
    micros_endpoint_t net_gen3;
    micros_endpoint_t net_gen4;
    micros_endpoint_t net_gen5;

    CHECK(init_harness(&h));
    root_ep = h.vfs.application_endpoint;
    user_ep = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 12U);
    net_gen1 = h.vfs.state.net_endpoint;
    net_gen2 = (micros_endpoint_t)((2U << MICROS_ENDPOINT_SLOT_BITS) | 7U);
    net_gen3 = (micros_endpoint_t)((3U << MICROS_ENDPOINT_SLOT_BITS) | 7U);
    net_gen4 = (micros_endpoint_t)((4U << MICROS_ENDPOINT_SLOT_BITS) | 7U);
    net_gen5 = (micros_endpoint_t)((5U << MICROS_ENDPOINT_SLOT_BITS) | 7U);

    CHECK(micros_vfs_attach_console(&h.vfs.state, user_ep, 0U, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    for (size_t i = 0U; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
        if (h.vfs.state.processes[i].endpoint == user_ep) {
            h.vfs.state.processes[i].euid = 1000U;
            h.vfs.state.processes[i].egid = 1000U;
        }
    }

    /* 1. Open listening TCP socket (with blocked accept waiter), AF_INET6 socket, and SOCK_RAW socket. */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = MICROS_VFS_AF_INET;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_STREAM;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    uint32_t tcp_fd = act.descriptor;

    memset(&sw, 0, sizeof(sw));
    sw.addr.family = MICROS_VFS_AF_INET;
    sw.addr.port = bswap16(9090U);
    sw.addr.ipv4 = UINT32_C(0x0100007f);
    CHECK(add_grant(&h, root_ep, &sw, sizeof(sw), MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = tcp_fd;
    req.command = MICROS_VFS_SOCKET_BIND;
    req.grant = g;
    req.count = sizeof(sw);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = tcp_fd;
    req.command = MICROS_VFS_SOCKET_LISTEN;
    req.argument = 4U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Create AF_INET6 and SOCK_RAW sockets as well to verify validator invariants post-reset. */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = MICROS_VFS_AF_INET6;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_DGRAM;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    uint32_t v6_fd = act.descriptor;

    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = MICROS_VFS_AF_INET;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_RAW | (UINT32_C(1) << 16);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    uint32_t raw_fd = act.descriptor;

    /* Block root_ep in accept() on tcp_fd. */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = tcp_fd;
    req.command = MICROS_VFS_SOCKET_ACCEPT;
    req.reply_token = 555U;
    CHECK(vfs_dispatch(&h, &req, &act) && !act.active);

    /* 2. Simulate NET reincarnation to gen 2: fresh NET state + rotated notification arrives at VFS! */
    micros_net_init(&h.net, mac);
    h.ds_net_endpoint = net_gen2;
    h.vfs.fixture.net_endpoint = net_gen2;
    {
        struct micros_ipc_message nmsg;
        struct micros_vfs_service_reply_action ract;

        memset(&nmsg, 0, sizeof(nmsg));
        nmsg.type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION;
        nmsg.source = net_gen2;
        nmsg.payload[0] = (uint8_t)MICROS_VFS_NET_EVENT_READY;
        CHECK(
            micros_vfs_service_handle_message(&h.vfs.state, &nmsg, &h.io, &ract)
                == MICROS_VFS_SERVICE_OK
        );
        CHECK(h.vfs.state.net_endpoint == net_gen2);
        CHECK(h.vfs.fixture.async_reply_count == 1U
              && h.vfs.fixture.async_replies[0].reply_token == 555U
              && h.vfs.fixture.async_replies[0].result == MICROS_VFS_RESULT_CONN_RESET);
        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

        /* Superseded gen-1 notification must be silently ignored without panicking VFS. */
        nmsg.source = net_gen1;
        CHECK(
            micros_vfs_service_handle_message(&h.vfs.state, &nmsg, &h.io, &ract)
                == MICROS_VFS_SERVICE_OK
        );
        CHECK(h.vfs.state.net_endpoint == net_gen2);
    }

    /* Stale sockets report SO_ERROR == CONN_RESET (cleared on read) and ECONNRESET on I/O. */
    memset(&sw, 0, sizeof(sw));
    CHECK(add_grant(&h, root_ep, &sw, sizeof(sw), MICROS_GRANT_PERMISSION_WRITE, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = tcp_fd;
    req.command = MICROS_VFS_SOCKET_GETSOCKOPT;
    req.argument = ((uint32_t)MICROS_VFS_SOL_SOCKET << 16) | MICROS_VFS_SO_ERROR;
    req.grant = g;
    req.count = sizeof(sw);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    memcpy(&sw, vfs_test_fixture_application_bytes(&h.vfs.fixture, g), sizeof(sw));
    CHECK((int32_t)sw.opt_val[0] == MICROS_VFS_RESULT_CONN_RESET);
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    memcpy(&sw, vfs_test_fixture_application_bytes(&h.vfs.fixture, g), sizeof(sw));
    CHECK(sw.opt_val[0] == 0U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    {
        uint8_t b = 1U;

        CHECK(add_grant(&h, root_ep, &b, 1U, MICROS_GRANT_PERMISSION_READ, &g));
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_WRITE);
        req.source = root_ep;
        req.descriptor = tcp_fd;
        req.grant = g;
        req.count = 1U;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_CONN_RESET);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
    }

    /* Closing all 3 stale sockets must NOT issue MICROS_NET_MESSAGE_CLOSE to new NET (no handle aliasing!). */
    uint32_t closes_before = h.net_close_calls;
    uint32_t stale_fds[3] = { tcp_fd, v6_fd, raw_fd };
    for (size_t i = 0U; i < 3U; ++i) {
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
        req.source = root_ep;
        req.descriptor = stale_fds[i];
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    CHECK(h.net_close_calls == closes_before);

    /* 3. RS RESTART notification rotates VFS net_endpoint cleanly to gen 3 without panicking. */
    h.ds_net_endpoint = net_gen3;
    {
        struct micros_ipc_message rsmsg;
        struct micros_vfs_service_reply_action ract;

        memset(&rsmsg, 0, sizeof(rsmsg));
        rsmsg.type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION;
        rsmsg.source = h.vfs.state.rs_endpoint;
        rsmsg.payload[0] = (uint8_t)MICROS_RS_EVENT_RESTART;
        CHECK(
            micros_vfs_service_handle_message(&h.vfs.state, &rsmsg, &h.io, &ract)
                == MICROS_VFS_SERVICE_OK
        );
        CHECK(h.vfs.state.net_endpoint == net_gen3);
    }

    /* 4. Mid-call NET crash: existing socket returns CONN_RESET (no retry), fresh socket() rotates & succeeds! */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = MICROS_VFS_AF_INET;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_DGRAM;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    uint32_t udp_fd = act.descriptor;

    h.ds_net_endpoint = net_gen4;
    h.fail_next_net_call = true;
    {
        uint8_t b = 2U;

        CHECK(add_grant(&h, root_ep, &b, 1U, MICROS_GRANT_PERMISSION_READ, &g));
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_WRITE);
        req.source = root_ep;
        req.descriptor = udp_fd;
        req.grant = g;
        req.count = 1U;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_CONN_RESET);
        CHECK(h.vfs.state.net_endpoint == net_gen4);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
    }
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = root_ep;
    req.descriptor = udp_fd;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Fresh socket() hitting stale gen 4 transparently rotates to gen 5 and succeeds on first call! */
    h.ds_net_endpoint = net_gen5;
    h.fail_next_net_call = true;
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
    req.source = root_ep;
    req.descriptor = MICROS_VFS_AF_INET;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = MICROS_VFS_SOCK_DGRAM;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(h.vfs.state.net_endpoint == net_gen5);
    uint32_t fresh_fd = act.descriptor;

    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = root_ep;
    req.descriptor = fresh_fd;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 4.5. Regression (Finding 2): NET dies mid-vnet_wake_socket_waiters() on a blocked ACCEPT
     * waiter -> must NOT double-unlink (&sockets[-1] OOB write) or double-reply! */
    {
        micros_endpoint_t net_gen6 = (micros_endpoint_t)((6U << MICROS_ENDPOINT_SLOT_BITS) | 7U);

        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        req.source = root_ep;
        req.descriptor = MICROS_VFS_AF_INET;
        req.command = MICROS_VFS_SOCKET_CREATE;
        req.argument = MICROS_VFS_SOCK_STREAM;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        uint32_t wfd = act.descriptor;

        memset(&sw, 0, sizeof(sw));
        sw.addr.family = MICROS_VFS_AF_INET;
        sw.addr.port = bswap16(9091U);
        sw.addr.ipv4 = UINT32_C(0x0100007f);
        CHECK(add_grant(&h, root_ep, &sw, sizeof(sw), MICROS_GRANT_PERMISSION_READ, &g));
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        req.source = root_ep;
        req.descriptor = wfd;
        req.command = MICROS_VFS_SOCKET_BIND;
        req.grant = g;
        req.count = sizeof(sw);
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        req.source = root_ep;
        req.descriptor = wfd;
        req.command = MICROS_VFS_SOCKET_LISTEN;
        req.argument = 4U;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        req.source = root_ep;
        req.descriptor = wfd;
        req.command = MICROS_VFS_SOCKET_ACCEPT;
        req.reply_token = 777U;
        CHECK(vfs_dispatch(&h, &req, &act) && !act.active);

        size_t replies_before = h.vfs.fixture.async_reply_count;
        h.ds_net_endpoint = net_gen6;
        h.force_poll_in = true;
        h.fail_next_socket_call = true;
        CHECK(micros_vfs_handle_net_notification(&h.vfs.state, &h.io) == MICROS_VFS_CORE_OK);
        CHECK(h.vfs.state.net_endpoint == net_gen6);
        CHECK(h.vfs.fixture.async_reply_count == replies_before + 1U
              && h.vfs.fixture.async_replies[replies_before].reply_token == 777U
              && h.vfs.fixture.async_replies[replies_before].result == MICROS_VFS_RESULT_CONN_RESET);
        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
        req.source = root_ep;
        req.descriptor = wfd;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    /* 5. /proc/net/ctl and /proc/perf/ctl root-only "crash" parsing & container permission checks. */
    CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "crash\n", MICROS_VFS_RESULT_OK));
    CHECK(h.net_fault_injected == 1U);
    CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "crash extra\n", MICROS_VFS_RESULT_MALFORMED));
    CHECK(write_proc_ctl(&h, user_ep, "/proc/net/ctl", "crash\n", MICROS_VFS_RESULT_ACCESS));
    CHECK(h.net_fault_injected == 1U);

    CHECK(write_proc_ctl(&h, root_ep, "/proc/perf/ctl", "crash\n", MICROS_VFS_RESULT_OK));
    CHECK(h.perf_fault_injected == 1U);
    CHECK(write_proc_ctl(&h, root_ep, "/proc/perf/ctl", "crash extra\n", MICROS_VFS_RESULT_MALFORMED));
    CHECK(write_proc_ctl(&h, user_ep, "/proc/perf/ctl", "crash\n", MICROS_VFS_RESULT_ACCESS));
    CHECK(h.perf_fault_injected == 1U);

    /* Root in a non-root PID namespace must be denied "crash" on both /proc/net/ctl and /proc/perf/ctl. */
    {
        size_t root_slot = 0U;

        for (size_t i = 0U; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            if (h.vfs.state.processes[i].endpoint == root_ep) {
                root_slot = i;
                break;
            }
        }
        h.vfs.state.container[root_slot].pid_ns = 1U;
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "crash\n", MICROS_VFS_RESULT_PERM));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/perf/ctl", "crash\n", MICROS_VFS_RESULT_PERM));
        CHECK(h.net_fault_injected == 1U && h.perf_fault_injected == 1U);
        h.vfs.state.container[root_slot].pid_ns = 0U;
    }

    /* 6. ADR-0255: /proc/net/{bridge,ipv6_route,dev,nat,fw,ctl} symmetric per-netns tests. */
    {
        size_t root_slot = 0U;
        char pbuf[2048];

        for (size_t i = 0U; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            if (h.vfs.state.processes[i].endpoint == root_ep) {
                root_slot = i;
                break;
            }
        }
        struct micros_net_config_req nreq;
        memset(&nreq, 0, sizeof(nreq));
        nreq.version = MICROS_NET_PROTOCOL_VERSION;
        nreq.cmd = MICROS_NET_CFG_NETNS_CREATE;
        nreq.u8_a = 1U;
        CHECK(harness_net_config(&h, &nreq, NULL) == MICROS_VFS_RESULT_OK);

        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "bridge add br0\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "bridge set br0 up ip 10.202.0.1/24 ip6 fd02::1/64\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "veth add veth1 eth0 netns 1\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "veth set veth1 master br0 up\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "nat forward6 on\n", MICROS_VFS_RESULT_OK));

        CHECK(read_proc_file(&h, root_ep, "/proc/net/bridge", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "bridge slot=0 name=br0 ns=0 state=UP") != NULL
              && strstr(pbuf, "ip=10.202.0.1/24") != NULL
              && strstr(pbuf, "ip6=fd02::1/64") != NULL
              && strstr(pbuf, "ports=1") != NULL);
        CHECK(read_proc_file(&h, root_ep, "/proc/net/dev", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "\nbr0 UP 1500 ") != NULL);
        CHECK(read_proc_file(&h, root_ep, "/proc/net/nat", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "ipv6_forward=1") != NULL);

        /* Switch caller to netns 1: add IPv6 route & per-netns FW rule on netns 1's veth "eth0"! */
        h.vfs.state.container[root_slot].net_ns = 1U;
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "veth set eth0 up ip6 fd02::2/64\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "route6 add ::/0 fd02::1 100 eth0\n", MICROS_VFS_RESULT_OK));
        CHECK(read_proc_file(&h, root_ep, "/proc/net/ipv6_route", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "eth0 :: 0 fd02::1 ") != NULL && strstr(pbuf, "fd02:: 64 ") != NULL);

        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "fw enable\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "fw add 0 in drop ipv4 icmp eth0 any any any any none\n", MICROS_VFS_RESULT_OK));
        CHECK(read_proc_file(&h, root_ep, "/proc/net/fw", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "fw enabled=1 ") != NULL && strstr(pbuf, "1 in drop ipv4 icmp eth0 ") != NULL);

        /* Back to host netns 0: host FW stays completely untouched (enabled=0 rules=0)! */
        h.vfs.state.container[root_slot].net_ns = 0U;
        CHECK(read_proc_file(&h, root_ep, "/proc/net/fw", pbuf, sizeof(pbuf)));
        CHECK(strstr(pbuf, "fw enabled=0 ") != NULL && strstr(pbuf, "rules=0 ") != NULL);

        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "veth set veth1 nomaster\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "bridge del br0\n", MICROS_VFS_RESULT_OK));
        CHECK(write_proc_ctl(&h, root_ep, "/proc/net/ctl", "nat forward6 off\n", MICROS_VFS_RESULT_OK));
        nreq.cmd = MICROS_NET_CFG_NETNS_DESTROY;
        CHECK(harness_net_config(&h, &nreq, NULL) == MICROS_VFS_RESULT_OK);
    }

    CHECK(micros_vfs_detach(&h.vfs.state, user_ep, &h.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

int main(void)
{
    if (!test_vfs_net_tcp_ipv6_raw_and_unix()) {
        return 1;
    }
    if (!test_proc_net_ctl_and_telemetry()) {
        return 1;
    }
    if (!test_vfs_net_reincarnation_and_fault_ctl()) {
        return 1;
    }
    printf("vfs-net: ALL PASSED\n");
    return 0;
}
