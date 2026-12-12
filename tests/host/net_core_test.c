#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "servers/net/net_core.h"
#include "servers/net/net_internal.h"

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            return 1;                                                          \
        }                                                                      \
    } while (0)

enum { WIRE_QUEUE_CAP = 64 };

struct wire_frame {
    uint8_t to_node;
    size_t len;
    uint8_t data[MICROS_NET_ETH_FRAME_MAX];
};

struct virtual_lan {
    struct micros_net_state nodes[2];
    struct micros_net_io ios[2];
    uint64_t clock_ms;
    struct wire_frame q[WIRE_QUEUE_CAP];
    size_t q_head;
    size_t q_count;
    uint32_t drop_next_ethertype_count;
    uint16_t drop_ethertype;
    uint32_t drop_countdown;
    bool duplicate_next;
};

struct node_ctx {
    struct virtual_lan *lan;
    uint8_t id;
};

static struct node_ctx g_nctx[2];

static uint64_t lan_now_ms(void *ctx)
{
    struct node_ctx *nc = ctx;

    return nc->lan->clock_ms;
}

static bool lan_tx(void *ctx, const uint8_t *frame, size_t len)
{
    struct node_ctx *nc = ctx;
    struct virtual_lan *lan = nc->lan;
    uint16_t etype = len >= 14U ? net_rd16(&frame[12]) : 0U;

    if (lan->drop_next_ethertype_count > 0U && etype == lan->drop_ethertype) {
        if (lan->drop_countdown > 0U) {
            --lan->drop_countdown;
        } else {
            --lan->drop_next_ethertype_count;
            return true; /* simulated packet loss on the wire */
        }
    }
    if (lan->q_count >= WIRE_QUEUE_CAP || len > MICROS_NET_ETH_FRAME_MAX) {
        return false;
    }
    size_t idx = (lan->q_head + lan->q_count) % WIRE_QUEUE_CAP;

    lan->q[idx].to_node = (uint8_t)(1U - nc->id);
    lan->q[idx].len = len;
    memcpy(lan->q[idx].data, frame, len);
    ++lan->q_count;
    if (lan->duplicate_next && lan->q_count < WIRE_QUEUE_CAP) {
        lan->duplicate_next = false;
        size_t idx2 = (lan->q_head + lan->q_count) % WIRE_QUEUE_CAP;

        lan->q[idx2] = lan->q[idx];
        ++lan->q_count;
    }
    return true;
}

static void lan_drain(struct virtual_lan *lan)
{
    size_t guard = 0U;

    while (lan->q_count > 0U && guard++ < 512U) {
        struct wire_frame f = lan->q[lan->q_head];

        lan->q_head = (lan->q_head + 1U) % WIRE_QUEUE_CAP;
        --lan->q_count;
        micros_net_rx_frame(&lan->nodes[f.to_node], &lan->ios[f.to_node], f.data, f.len);
    }
}

static void lan_init(struct virtual_lan *lan)
{
    static const uint8_t mac0[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x01};
    static const uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x02};
    static const uint8_t v6_0[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x15};
    static const uint8_t v6_1[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02};

    memset(lan, 0, sizeof(*lan));
    lan->clock_ms = 1000U;
    micros_net_init(&lan->nodes[0], mac0);
    micros_net_init(&lan->nodes[1], mac1);
    micros_net_set_ipv4(
        &lan->nodes[0],
        net_ipv4_make(10, 0, 2, 15),
        net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 2),
        net_ipv4_make(10, 0, 2, 3)
    );
    micros_net_set_ipv4(
        &lan->nodes[1],
        net_ipv4_make(10, 0, 2, 2),
        net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 15),
        net_ipv4_make(10, 0, 2, 3)
    );
    micros_net_set_ipv6(&lan->nodes[0], v6_0, 64U, v6_1);
    micros_net_set_ipv6(&lan->nodes[1], v6_1, 64U, v6_0);
    for (uint8_t i = 0; i < 2U; ++i) {
        g_nctx[i].lan = lan;
        g_nctx[i].id = i;
        lan->ios[i] = (struct micros_net_io){
            .context = &g_nctx[i],
            .tx_frame = lan_tx,
            .now_ms = lan_now_ms,
        };
    }
}

static struct micros_net_addr make_v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    struct micros_net_addr addr;

    memset(&addr, 0, sizeof(addr));
    addr.family = MICROS_VFS_AF_INET;
    addr.port = port;
    addr.ip[0] = a;
    addr.ip[1] = b;
    addr.ip[2] = c;
    addr.ip[3] = d;
    return addr;
}

static struct micros_net_addr make_v6(const uint8_t ip[16], uint16_t port)
{
    struct micros_net_addr addr;

    memset(&addr, 0, sizeof(addr));
    addr.family = MICROS_VFS_AF_INET6;
    addr.port = port;
    memcpy(addr.ip, ip, 16U);
    return addr;
}

static int test_arp_and_raw_icmpv4(struct virtual_lan *lan)
{
    uint32_t raw_h = 0U;
    uint32_t unpriv_h = 0U;
    struct micros_net_addr dst = make_v4(10, 0, 2, 2, 0);
    uint8_t echo[16];
    uint8_t rbuf[128];
    size_t sent = 0U;
    size_t got = 0U;
    struct micros_net_addr src;
    uint32_t oflags = 0U;

    /* Non-root SOCK_RAW must fail with EPERM */
    CHECK(micros_net_socket_create(
              &lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMP,
              false, &unpriv_h
          ) == MICROS_VFS_RESULT_PERM);

    CHECK(micros_net_socket_create(
              &lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMP,
              true, &raw_h
          ) == MICROS_VFS_RESULT_OK);

    memset(echo, 0, sizeof(echo));
    echo[0] = NET_ICMP_ECHO_REQUEST;
    echo[4] = 0x12;
    echo[5] = 0x34;
    echo[6] = 0x00;
    echo[7] = 0x01;
    memcpy(&echo[8], "PINGv4!!", 8);
    net_wr16(&echo[2], net_ipv4_checksum(echo, sizeof(echo)));

    /* First packet triggers ARP Request -> ARP Reply -> queued ICMP flush -> ICMP Echo Reply! */
    CHECK(micros_net_socket_send(
              &lan->nodes[0], &lan->ios[0], raw_h, echo, sizeof(echo), 0U, &dst, &sent
          ) == MICROS_VFS_RESULT_OK && sent == sizeof(echo));
    lan_drain(lan);

    CHECK(micros_net_socket_recv(
              &lan->nodes[0], &lan->ios[0], raw_h, rbuf, sizeof(rbuf), 0U, &got, &src, &oflags
          ) == MICROS_VFS_RESULT_OK);
    CHECK(got == 20U + sizeof(echo)); /* IPv4 header + ICMP Echo Reply */
    CHECK(src.family == MICROS_VFS_AF_INET && src.ip[0] == 10 && src.ip[3] == 2);
    CHECK(rbuf[20] == NET_ICMP_ECHO_REPLY);
    CHECK(memcmp(&rbuf[28], "PINGv4!!", 8) == 0);

    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], raw_h) == MICROS_VFS_RESULT_OK);
    return 0;
}

static int test_ndp_and_raw_icmpv6(struct virtual_lan *lan)
{
    uint32_t raw6 = 0U;
    static const uint8_t peer_v6[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02};
    struct micros_net_addr dst = make_v6(peer_v6, 0);
    uint8_t echo[16];
    uint8_t rbuf[128];
    size_t sent = 0U;
    size_t got = 0U;
    struct micros_net_addr src;
    uint32_t oflags = 0U;

    CHECK(micros_net_socket_create(
              &lan->nodes[0], MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMPV6,
              true, &raw6
          ) == MICROS_VFS_RESULT_OK);

    memset(echo, 0, sizeof(echo));
    echo[0] = NET_ICMPV6_ECHO_REQUEST;
    echo[4] = 0xab;
    echo[5] = 0xcd;
    echo[6] = 0x00;
    echo[7] = 0x07;
    memcpy(&echo[8], "PINGv6!!", 8);

    CHECK(micros_net_socket_send(
              &lan->nodes[0], &lan->ios[0], raw6, echo, sizeof(echo), 0U, &dst, &sent
          ) == MICROS_VFS_RESULT_OK && sent == sizeof(echo));
    lan_drain(lan);

    /* First raw ICMPv6 packet received is the NDP Neighbor Advertisement (type 136, 32 B)
     * followed by the ICMPv6 Echo Reply (type 129, 16 B)! */
    bool saw_na = false;
    bool saw_echo_reply = false;

    for (int tries = 0; tries < 4 && !saw_echo_reply; ++tries) {
        CHECK(micros_net_socket_recv(
                  &lan->nodes[0], &lan->ios[0], raw6, rbuf, sizeof(rbuf), 0U, &got, &src, &oflags
              ) == MICROS_VFS_RESULT_OK);
        if (got >= 24U && rbuf[0] == NET_ICMPV6_NEIGHBOR_ADV) {
            saw_na = true;
        } else if (got == sizeof(echo) && rbuf[0] == NET_ICMPV6_ECHO_REPLY) {
            CHECK(src.family == MICROS_VFS_AF_INET6 && memcmp(src.ip, peer_v6, 16) == 0);
            CHECK(memcmp(&rbuf[8], "PINGv6!!", 8) == 0);
            saw_echo_reply = true;
        }
    }
    CHECK(saw_na && saw_echo_reply);

    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], raw6) == MICROS_VFS_RESULT_OK);
    return 0;
}

static int test_udp_v4_v6_and_dualstack(struct virtual_lan *lan)
{
    uint32_t s_srv = 0U;
    uint32_t s_cli = 0U;
    struct micros_net_addr any6;
    struct micros_net_addr dst4 = make_v4(10, 0, 2, 2, 7007);
    uint8_t buf[64];
    size_t sent = 0U;
    size_t got = 0U;
    struct micros_net_addr from;
    uint32_t oflags = 0U;

    /* Dual-stack AF_INET6 UDP socket (IPV6_V6ONLY == 0) receives IPv4 datagram as ::ffff:10.0.2.15 */
    memset(&any6, 0, sizeof(any6));
    any6.family = MICROS_VFS_AF_INET6;
    any6.port = 7007;

    CHECK(micros_net_socket_create(
              &lan->nodes[1], MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0, false, &s_srv
          ) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[1], s_srv, &any6) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(
              &lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0, false, &s_cli
          ) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_send(
              &lan->nodes[0], &lan->ios[0], s_cli, (const uint8_t *)"hello-dual", 10, 0, &dst4, &sent
          ) == MICROS_VFS_RESULT_OK && sent == 10);
    lan_drain(lan);

    CHECK(micros_net_socket_recv(
              &lan->nodes[1], &lan->ios[1], s_srv, buf, sizeof(buf), 0, &got, &from, &oflags
          ) == MICROS_VFS_RESULT_OK && got == 10 && memcmp(buf, "hello-dual", 10) == 0);
    CHECK(from.family == MICROS_VFS_AF_INET6 && net_ipv6_is_v4mapped(from.ip));
    CHECK(net_extract_v4mapped(from.ip) == net_ipv4_make(10, 0, 2, 15));

    /* Reply from IPv6 dual-stack socket back to ::ffff:10.0.2.15 arrives on IPv4 client! */
    CHECK(micros_net_socket_send(
              &lan->nodes[1], &lan->ios[1], s_srv, (const uint8_t *)"pong-dual!", 10, 0, &from, &sent
          ) == MICROS_VFS_RESULT_OK && sent == 10);
    lan_drain(lan);
    CHECK(micros_net_socket_recv(
              &lan->nodes[0], &lan->ios[0], s_cli, buf, sizeof(buf), 0, &got, &from, &oflags
          ) == MICROS_VFS_RESULT_OK && got == 10 && memcmp(buf, "pong-dual!", 10) == 0);

    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], s_cli) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], s_srv) == MICROS_VFS_RESULT_OK);
    return 0;
}

static int test_tcp_v4_v6_streaming_and_retrans(struct virtual_lan *lan)
{
    uint32_t ls = 0U;
    uint32_t cli = 0U;
    uint32_t acc = 0U;
    struct micros_net_addr srv_addr = make_v4(10, 0, 2, 2, 8080);
    struct micros_net_addr peer_out;
    uint8_t send_pat[6000];
    uint8_t recv_pat[6000];
    size_t sent_total = 0U;
    size_t recv_total = 0U;

    for (size_t i = 0; i < sizeof(send_pat); ++i) {
        send_pat[i] = (uint8_t)((i * 73U + 19U) & 0xffU);
    }

    CHECK(micros_net_socket_create(
              &lan->nodes[1], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0, false, &ls
          ) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[1], ls, &srv_addr) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(&lan->nodes[1], ls, 4U) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(
              &lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0, false, &cli
          ) == MICROS_VFS_RESULT_OK);

    /* Drop initial SYN to prove SYN retransmission works! */
    lan->drop_ethertype = NET_ETHERTYPE_IPV4;
    lan->drop_countdown = 0U;
    lan->drop_next_ethertype_count = 1U;

    CHECK(micros_net_socket_connect(&lan->nodes[0], &lan->ios[0], cli, &srv_addr, true)
        == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK((micros_net_socket_poll_mask(&lan->nodes[0], cli) & MICROS_NET_POLL_OUT) == 0U);

    /* Advance clock past initial RTO (200ms) -> SYN retransmits -> handshake completes! */
    lan->clock_ms += 250U;
    micros_net_tick(&lan->nodes[0], &lan->ios[0]);
    lan_drain(lan);

    CHECK((micros_net_socket_poll_mask(&lan->nodes[0], cli) & MICROS_NET_POLL_OUT) != 0U);
    CHECK((micros_net_socket_poll_mask(&lan->nodes[1], ls) & MICROS_NET_POLL_IN) != 0U);
    CHECK(micros_net_socket_accept(&lan->nodes[1], ls, &acc, &peer_out) == MICROS_VFS_RESULT_OK);
    CHECK(peer_out.family == MICROS_VFS_AF_INET && peer_out.ip[3] == 15);

    /* Drop one data segment & duplicate another during 6000-byte stream (> 4 KiB window)! */
    lan->drop_ethertype = NET_ETHERTYPE_IPV4;
    lan->drop_countdown = 1U;
    lan->drop_next_ethertype_count = 1U;
    lan->duplicate_next = true;

    for (uint32_t iter = 0; iter < 64U && recv_total < sizeof(send_pat); ++iter) {
        if (sent_total < sizeof(send_pat)) {
            size_t n = 0U;
            enum micros_vfs_result sr = micros_net_socket_send(
                &lan->nodes[0],
                &lan->ios[0],
                cli,
                send_pat + sent_total,
                sizeof(send_pat) - sent_total,
                0U,
                NULL,
                &n
            );

            if (sr == MICROS_VFS_RESULT_OK) {
                sent_total += n;
            }
        }
        lan_drain(lan);
        {
            size_t got = 0U;
            uint32_t of = 0U;
            enum micros_vfs_result rr = micros_net_socket_recv(
                &lan->nodes[1],
                &lan->ios[1],
                acc,
                recv_pat + recv_total,
                sizeof(recv_pat) - recv_total,
                0U,
                &got,
                NULL,
                &of
            );

            if (rr == MICROS_VFS_RESULT_OK && got > 0U) {
                recv_total += got;
            }
        }
        lan_drain(lan);
        lan->clock_ms += 250U;
        micros_net_tick(&lan->nodes[0], &lan->ios[0]);
        micros_net_tick(&lan->nodes[1], &lan->ios[1]);
        lan_drain(lan);
    }
    CHECK(sent_total == sizeof(send_pat));
    CHECK(recv_total == sizeof(send_pat));
    CHECK(memcmp(send_pat, recv_pat, sizeof(send_pat)) == 0);

    /* Graceful FIN half-close + EOF check */
    CHECK(micros_net_socket_shutdown(&lan->nodes[0], &lan->ios[0], cli, MICROS_VFS_SHUT_WR)
        == MICROS_VFS_RESULT_OK);
    lan_drain(lan);
    {
        uint8_t dummy[8];
        size_t got = 99U;
        uint32_t of = 0U;

        CHECK(micros_net_socket_recv(
                  &lan->nodes[1], &lan->ios[1], acc, dummy, sizeof(dummy), 0U, &got, NULL, &of
              ) == MICROS_VFS_RESULT_OK && got == 0U);
    }

    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], cli) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], acc) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], ls) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);
    lan->clock_ms += MICROS_NET_TCP_TIMEWAIT_MS + 100U;
    micros_net_tick(&lan->nodes[0], &lan->ios[0]);
    micros_net_tick(&lan->nodes[1], &lan->ios[1]);

    /* Verify RST -> ECONNREFUSED on closed port */
    {
        uint32_t c_ref = 0U;
        struct micros_net_addr closed_dst = make_v4(10, 0, 2, 2, 9999);
        uint32_t opt[8] = {0};
        uint32_t olen = 0U;

        CHECK(micros_net_socket_create(
                  &lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0, false, &c_ref
              ) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_connect(&lan->nodes[0], &lan->ios[0], c_ref, &closed_dst, true)
            == MICROS_VFS_RESULT_IN_PROGRESS);
        lan_drain(lan);
        CHECK((micros_net_socket_poll_mask(&lan->nodes[0], c_ref) & MICROS_NET_POLL_ERR) != 0U);
        CHECK(micros_net_socket_getsockopt(
                  &lan->nodes[0], c_ref, MICROS_VFS_SOL_SOCKET, MICROS_VFS_SO_ERROR, opt, &olen
              ) == MICROS_VFS_RESULT_OK
            && (int32_t)opt[0] == MICROS_VFS_RESULT_CONN_REFUSED);
        CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], c_ref) == MICROS_VFS_RESULT_OK);
    }

    /* TCPv6 end-to-end handshake + data + loopback ::1 */
    {
        static const uint8_t v6_srv[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02};
        static const uint8_t v6_lo[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        struct micros_net_addr a6 = make_v6(v6_srv, 8443);
        struct micros_net_addr alo = make_v6(v6_lo, 8444);
        uint32_t l6 = 0U, c6 = 0U, ac6 = 0U;
        uint8_t msg[32];
        size_t sn = 0U, rn = 0U;
        uint32_t of = 0U;

        CHECK(micros_net_socket_create(
                  &lan->nodes[1], MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_STREAM, 0, false, &l6
              ) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_bind(&lan->nodes[1], l6, &a6) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_listen(&lan->nodes[1], l6, 4U) == MICROS_VFS_RESULT_OK);

        CHECK(micros_net_socket_create(
                  &lan->nodes[0], MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_STREAM, 0, false, &c6
              ) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_connect(&lan->nodes[0], &lan->ios[0], c6, &a6, true)
            == MICROS_VFS_RESULT_IN_PROGRESS);
        lan_drain(lan);
        CHECK(micros_net_socket_accept(&lan->nodes[1], l6, &ac6, &peer_out) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_send(
                  &lan->nodes[0], &lan->ios[0], c6, (const uint8_t *)"TCPv6-OK", 8, 0, NULL, &sn
              ) == MICROS_VFS_RESULT_OK && sn == 8);
        lan_drain(lan);
        CHECK(micros_net_socket_recv(
                  &lan->nodes[1], &lan->ios[1], ac6, msg, sizeof(msg), 0, &rn, NULL, &of
              ) == MICROS_VFS_RESULT_OK && rn == 8 && memcmp(msg, "TCPv6-OK", 8) == 0);
        CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], c6) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], ac6) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], l6) == MICROS_VFS_RESULT_OK);
        lan_drain(lan);

        /* Synchronous ::1 IPv6 loopback TCP 3-way handshake! */
        CHECK(micros_net_socket_create(
                  &lan->nodes[0], MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_STREAM, 0, false, &l6
              ) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_bind(&lan->nodes[0], l6, &alo) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_listen(&lan->nodes[0], l6, 4U) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_create(
                  &lan->nodes[0], MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_STREAM, 0, false, &c6
              ) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_connect(&lan->nodes[0], &lan->ios[0], c6, &alo, false)
            == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_accept(&lan->nodes[0], l6, &ac6, &peer_out) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_send(
                  &lan->nodes[0], &lan->ios[0], c6, (const uint8_t *)"LO6!", 4, 0, NULL, &sn
              ) == MICROS_VFS_RESULT_OK && sn == 4);
        CHECK(micros_net_socket_recv(
                  &lan->nodes[0], &lan->ios[0], ac6, msg, sizeof(msg), 0, &rn, NULL, &of
              ) == MICROS_VFS_RESULT_OK && rn == 4 && memcmp(msg, "LO6!", 4) == 0);
        CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], c6) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], ac6) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], l6) == MICROS_VFS_RESULT_OK);
    }
    return 0;
}

static int test_dhcpv4_handshake(struct virtual_lan *lan)
{
    uint8_t reply[300];
    uint8_t udp[308];
    uint8_t ip[328];
    uint8_t frame[342];

    micros_net_dhcp_start(&lan->nodes[0], &lan->ios[0]);
    CHECK(lan->nodes[0].dhcp.phase == MICROS_DHCP_SELECTING);
    CHECK(lan->q_count == 1U);
    /* Verify DISCOVER frame was broadcast to UDP port 67 */
    CHECK(net_rd16(&lan->q[lan->q_head].data[12]) == NET_ETHERTYPE_IPV4);
    CHECK(net_rd16(&lan->q[lan->q_head].data[36]) == 67U);
    lan->q_count = 0U;

    /* Inject DHCP OFFER -> triggers DHCP REQUEST, then inject DHCP ACK -> binds 10.0.2.42! */
    for (int step = 0; step < 2; ++step) {
        memset(reply, 0, sizeof(reply));
        reply[0] = 2U; /* BOOTREPLY */
        reply[1] = 1U;
        reply[2] = 6U;
        net_wr32(&reply[4], lan->nodes[0].dhcp.xid);
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 42), &reply[16]); /* yiaddr */
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 2), &reply[20]);  /* siaddr */
        memcpy(&reply[28], lan->nodes[0].cfg.mac, 6);
        net_wr32(&reply[236], UINT32_C(0x63825363));
        size_t o = 240U;
        reply[o++] = 53U; reply[o++] = 1U; reply[o++] = step == 0 ? 2U : 5U; /* OFFER / ACK */
        reply[o++] = 1U;  reply[o++] = 4U; reply[o++] = 255; reply[o++] = 255; reply[o++] = 255; reply[o++] = 0;
        reply[o++] = 3U;  reply[o++] = 4U; reply[o++] = 10; reply[o++] = 0; reply[o++] = 2; reply[o++] = 2;
        reply[o++] = 6U;  reply[o++] = 4U; reply[o++] = 10; reply[o++] = 0; reply[o++] = 2; reply[o++] = 3;
        reply[o++] = 54U; reply[o++] = 4U; reply[o++] = 10; reply[o++] = 0; reply[o++] = 2; reply[o++] = 2;
        reply[o++] = 255U;

        net_wr16(&udp[0], 67U);
        net_wr16(&udp[2], 68U);
        net_wr16(&udp[4], sizeof(udp));
        net_wr16(&udp[6], 0U);
        memcpy(&udp[8], reply, sizeof(reply));
        net_wr16(&udp[6], net_ipv4_l4_checksum(
            net_ipv4_make(10, 0, 2, 2), UINT32_C(0xffffffff), MICROS_VFS_IPPROTO_UDP, udp, sizeof(udp)
        ));
        memset(ip, 0, 20);
        ip[0] = 0x45;
        net_wr16(&ip[2], sizeof(ip));
        ip[8] = 64;
        ip[9] = MICROS_VFS_IPPROTO_UDP;
        net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 2), &ip[12]);
        net_ipv4_to_bytes(UINT32_C(0xffffffff), &ip[16]);
        net_wr16(&ip[10], net_ipv4_checksum(ip, 20));
        memcpy(&ip[20], udp, sizeof(udp));
        memset(&frame[0], 0xff, 6);
        memcpy(&frame[6], lan->nodes[1].cfg.mac, 6);
        net_wr16(&frame[12], NET_ETHERTYPE_IPV4);
        memcpy(&frame[14], ip, sizeof(ip));
        micros_net_rx_frame(&lan->nodes[0], &lan->ios[0], frame, sizeof(frame));
        if (step == 0) {
            CHECK(lan->nodes[0].dhcp.phase == MICROS_DHCP_REQUESTING);
            CHECK(lan->q_count == 1U);
            lan->q_count = 0U;
        }
    }
    CHECK(lan->nodes[0].dhcp.phase == MICROS_DHCP_BOUND);
    CHECK(lan->nodes[0].cfg.ipv4_be == net_ipv4_make(10, 0, 2, 42));
    return 0;
}

static int test_review_regressions(struct virtual_lan *lan)
{
    /* 1. IPV6_V6ONLY = 1 allows binding same port as an AF_INET socket */
    uint32_t s4 = 0U, s6 = 0U;
    uint32_t one = 1U;
    struct micros_net_addr a4 = make_v4(0, 0, 0, 0, 9123U);
    struct micros_net_addr a6 = { .family = MICROS_VFS_AF_INET6, .port = 9123U };

    CHECK(micros_net_socket_create(&lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &s4)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[0], s4, &a4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create(&lan->nodes[0], MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, true, &s6)
          == MICROS_VFS_RESULT_OK);
    /* Dual-stack (v6only=0) conflicts with s4 on port 9123 */
    CHECK(micros_net_socket_bind(&lan->nodes[0], s6, &a6) == MICROS_VFS_RESULT_ADDR_IN_USE);
    /* With IPV6_V6ONLY=1, bind succeeds */
    CHECK(micros_net_socket_setsockopt(&lan->nodes[0], s6, MICROS_VFS_IPPROTO_IPV6,
                                       MICROS_VFS_IPV6_V6ONLY, &one, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[0], s6, &a6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], s4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], s6) == MICROS_VFS_RESULT_OK);

    /* 2. Orphaned FIN_WAIT_2 TCP socket is reclaimed after deadline (no slot leak) */
    uint32_t srv = 0U, cli = 0U, acc = 0U;
    struct micros_net_addr ls = make_v4(10, 0, 2, 2, 9200U);
    struct micros_net_addr peer;

    CHECK(micros_net_socket_create(&lan->nodes[1], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &srv)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[1], srv, &ls) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(&lan->nodes[1], srv, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create(&lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &cli)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(&lan->nodes[0], &lan->ios[0], cli, &ls, true)
          == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK(micros_net_socket_accept(&lan->nodes[1], srv, &acc, &peer) == MICROS_VFS_RESULT_OK);

    /* Close client (enters FIN_WAIT_1 -> peer ACKs -> FIN_WAIT_2 while peer never closes) */
    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], cli) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);
    /* Verify client entered orphaned FIN_WAIT_2 with an armed timeout */
    uint64_t next_ms = micros_net_next_timeout_ms(&lan->nodes[0], lan->clock_ms);
    CHECK(next_ms > 0U);
    lan->clock_ms += next_ms + 100U;
    micros_net_tick(&lan->nodes[0], &lan->ios[0]);
    /* All slots on node 0 must now be free! */
    for (uint16_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
        CHECK(!lan->nodes[0].sockets[i].in_use);
    }
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], acc) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], srv) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);

    /* 3. Accepted child TCP socket inherits SO_REUSEADDR so a restarted daemon can
     * immediately rebind the listener port while prior connections are still open/closing. */
    uint32_t srv2 = 0U, srv3 = 0U, cli2 = 0U, acc2 = 0U;
    struct micros_net_addr ls_any = make_v4(0, 0, 0, 0, 9201U);
    struct micros_net_addr ls_dst = make_v4(10, 0, 2, 2, 9201U);

    CHECK(micros_net_socket_create(&lan->nodes[1], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &srv2)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_setsockopt(&lan->nodes[1], srv2, MICROS_VFS_SOL_SOCKET,
                                       MICROS_VFS_SO_REUSEADDR, &one, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[1], srv2, &ls_any) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(&lan->nodes[1], srv2, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create(&lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &cli2)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(&lan->nodes[0], &lan->ios[0], cli2, &ls_dst, true)
          == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK(micros_net_socket_accept(&lan->nodes[1], srv2, &acc2, &peer) == MICROS_VFS_RESULT_OK);
    /* Close listener and server-side accepted socket (child enters FIN_WAIT_2 while client stays open). */
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], srv2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], acc2) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);
    /* Reincarnated listener with SO_REUSEADDR must rebind port 9201 immediately. */
    CHECK(micros_net_socket_create(&lan->nodes[1], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &srv3)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_setsockopt(&lan->nodes[1], srv3, MICROS_VFS_SOL_SOCKET,
                                       MICROS_VFS_SO_REUSEADDR, &one, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[1], srv3, &ls_any) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[1], &lan->ios[1], srv3) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], cli2) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);

    /* 4. Live MICROS_NET_MESSAGE_INFO snapshot captures interface config, byte/packet counters, and sockets */
    uint32_t ls_h = 0U, udp_h = 0U;
    struct micros_net_addr ls_a = make_v4(0, 0, 0, 0, 8080U);
    struct micros_net_addr udp_a = make_v4(127, 0, 0, 1, 5353U);
    struct micros_net_info_snapshot snap;

    CHECK(micros_net_socket_create(&lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &ls_h)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[0], ls_h, &ls_a) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(&lan->nodes[0], ls_h, 4U) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_create(&lan->nodes[0], MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &udp_h)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(&lan->nodes[0], udp_h, &udp_a) == MICROS_VFS_RESULT_OK);

    micros_net_fill_info_snapshot(&lan->nodes[0], &snap);
    CHECK(snap.version == MICROS_NET_PROTOCOL_VERSION);
    CHECK((snap.flags & MICROS_NET_SNAP_FLAG_LINK_UP) != 0U);
    CHECK(snap.mtu == MICROS_NET_MTU_DEFAULT);
    CHECK(snap.rx_packets > 0U && snap.rx_bytes > 0U && snap.tx_packets > 0U && snap.tx_bytes > 0U);
    bool saw_tcp_listen = false, saw_udp_bound = false;
    for (uint8_t i = 0; i < snap.socket_count; ++i) {
        if (snap.sockets[i].sock_type == MICROS_VFS_SOCK_STREAM
            && snap.sockets[i].tcp_state == MICROS_TCP_LISTEN
            && snap.sockets[i].local_port == 8080U) {
            saw_tcp_listen = true;
        }
        if (snap.sockets[i].sock_type == MICROS_VFS_SOCK_DGRAM
            && snap.sockets[i].local_port == 5353U) {
            saw_udp_bound = true;
        }
    }
    CHECK(saw_tcp_listen && saw_udp_bound);
    CHECK(snap.arp_count > 0U && snap.arp[0].ipv4_be != 0U
          && snap.arp[0].flags == MICROS_NET_ARP_FLAG_COMPLETE);
    /* Expired ARP entries must be swept by micros_net_tick() and omitted from snapshot! */
    lan->clock_ms += MICROS_NET_ARP_TTL_MS + 1000U;
    micros_net_tick(&lan->nodes[0], &lan->ios[0]);
    micros_net_fill_info_snapshot(&lan->nodes[0], &snap);
    CHECK(snap.arp_count == 0U);
    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], ls_h) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(&lan->nodes[0], &lan->ios[0], udp_h) == MICROS_VFS_RESULT_OK);
    return 0;
}

int main(void)
{
    static struct virtual_lan lan;

    lan_init(&lan);
    if (test_arp_and_raw_icmpv4(&lan) != 0) return 1;
    if (test_ndp_and_raw_icmpv6(&lan) != 0) return 1;
    if (test_udp_v4_v6_and_dualstack(&lan) != 0) return 1;
    if (test_tcp_v4_v6_streaming_and_retrans(&lan) != 0) return 1;
    if (test_dhcpv4_handshake(&lan) != 0) return 1;
    if (test_review_regressions(&lan) != 0) return 1;
    printf("net_core_test: ok\n");
    return 0;
}
