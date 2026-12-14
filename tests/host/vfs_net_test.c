#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/net.h"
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
    if (msg->type == MICROS_NET_MESSAGE_CLOSE) {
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

        res = micros_net_socket_create(
            &h->net, (uint16_t)handle, (uint16_t)(arg0 & 0xffU),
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

    return micros_net_config(&h->net, &nio, req, val_out);
}

static bool init_harness(struct vfs_net_harness *h)
{
    static const uint8_t mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };

    memset(h, 0, sizeof(*h));
    CHECK(vfs_core_test_initialize_full(&h->vfs));
    h->vfs.state.net_endpoint = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 7U);
    h->vfs.fixture.net_endpoint = h->vfs.state.net_endpoint;
    h->io = h->vfs.fixture.io;
    h->io.net_call = harness_net_call;
    h->io.query_net_info = harness_query_net_info;
    h->io.query_net_routes = harness_query_net_routes;
    h->io.query_net_fw = harness_query_net_fw;
    h->io.query_net_conntrack = harness_query_net_conntrack;
    h->io.query_net_wg = harness_query_net_wg;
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
    CHECK(net_ipv4_tx(&h.net, &nio, 0U, net_ipv4_make(127, 0, 0, 1), MICROS_VFS_IPPROTO_ICMP, 64U, echo, sizeof(echo)));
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
        h.io.query_net_routes = harness_query_net_routes_fail;
        CHECK(read_proc_file(&h, root_ep, "/proc/net/route", text, sizeof(text)));
        const char *hdr = strstr(text, "Iface Destination Gateway");
        CHECK(hdr != NULL && strstr(hdr + 1, "Iface Destination Gateway") == NULL);
        h.io.query_net_routes = orig_qr;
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
    printf("vfs-net: ALL PASSED\n");
    return 0;
}
