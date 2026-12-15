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

static int test_dynamic_routing_iface_and_arp(struct virtual_lan *lan)
{
    lan_init(lan);
    struct micros_net_state *n0 = &lan->nodes[0];
    const struct micros_net_io *io0 = &lan->ios[0];
    struct micros_net_config_req req;
    struct micros_net_route_snapshot rsnap;
    struct micros_net_info_snapshot isnap;

    /* 1. Default route snapshot contains lo, connected subnet, and default gateway */
    micros_net_fill_route_snapshot(n0, &rsnap);
    CHECK(rsnap.version == MICROS_NET_PROTOCOL_VERSION);
    CHECK(rsnap.count == 3U);

    /* 2. Add static /24 and /32 host routes and verify longest-prefix match + metric tie-break */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_ROUTE_ADD;
    req.u8_a = MICROS_NET_IFACE_ETH0;
    req.ipv4_a = net_ipv4_make(192, 168, 50, 99); /* uncanonical host bits must be masked */
    req.ipv4_b = net_ipv4_make(255, 255, 255, 0);
    req.ipv4_c = net_ipv4_make(10, 0, 2, 10);
    req.id_or_pos = 20U; /* metric */
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    /* Duplicate rejected */
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_EXISTS);
    /* Non-contiguous netmask rejected */
    req.ipv4_b = net_ipv4_make(255, 0, 255, 0);
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_MALFORMED);

    /* Add more-specific /32 host route pointing to a different gateway */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_ROUTE_ADD;
    req.u8_a = MICROS_NET_IFACE_ETH0;
    req.ipv4_a = net_ipv4_make(192, 168, 50, 42);
    req.ipv4_b = net_ipv4_make(255, 255, 255, 255);
    req.ipv4_c = net_ipv4_make(10, 0, 2, 20);
    req.id_or_pos = 50U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

    uint32_t nh = 0U;
    uint8_t rif = 0U;
    CHECK(net_route_lookup_v4(n0, 0U, net_ipv4_make(192, 168, 50, 42), &nh, &rif));
    CHECK(nh == net_ipv4_make(10, 0, 2, 20) && rif == MICROS_NET_IFACE_ETH0);
    CHECK(net_route_lookup_v4(n0, 0U, net_ipv4_make(192, 168, 50, 7), &nh, &rif));
    CHECK(nh == net_ipv4_make(10, 0, 2, 10) && rif == MICROS_NET_IFACE_ETH0);
    CHECK(net_route_lookup_v4(n0, 0U, net_ipv4_make(8, 8, 8, 8), &nh, &rif));
    CHECK(nh == net_ipv4_make(10, 0, 2, 2) && rif == MICROS_NET_IFACE_ETH0);

    /* Delete loopback system route denied */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_ROUTE_DEL;
    req.ipv4_a = net_ipv4_make(127, 0, 0, 0);
    req.ipv4_b = net_ipv4_make(255, 0, 0, 0);
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_PERM);

    /* Delete /32 host route -> LPM falls back to /24 */
    req.ipv4_a = net_ipv4_make(192, 168, 50, 42);
    req.ipv4_b = net_ipv4_make(255, 255, 255, 255);
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_NOT_FOUND);
    CHECK(net_route_lookup_v4(n0, 0U, net_ipv4_make(192, 168, 50, 42), &nh, &rif));
    CHECK(nh == net_ipv4_make(10, 0, 2, 10));

    /* 3. Interface MTU and administrative down/up enforcement */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_IFACE_SET;
    req.u8_a = MICROS_NET_IFACE_LO;
    req.flags = MICROS_NET_IFACE_SET_LINK_UP;
    req.u8_b = 0U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_PERM);

    /* Invalid MTU rejected */
    req.u8_a = MICROS_NET_IFACE_ETH0;
    req.flags = MICROS_NET_IFACE_SET_MTU;
    req.mtu = 200U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_MALFORMED);
    req.mtu = 1600U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_MALFORMED);
    /* Valid MTU 1200 accepted and enforced on outbound eth0 frames */
    req.mtu = 1200U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    micros_net_fill_info_snapshot(n0, &isnap);
    CHECK(isnap.mtu == 1200U);
    uint8_t big_udp[1200];
    memset(big_udp, 0x41, sizeof(big_udp));
    CHECK(!net_ipv4_tx(n0, io0, 0U, 0U, net_ipv4_make(10, 0, 2, 2), MICROS_VFS_IPPROTO_UDP, 64U, big_udp, 1185U));
    CHECK(net_ipv4_tx(n0, io0, 0U, 0U, net_ipv4_make(10, 0, 2, 2), MICROS_VFS_IPPROTO_UDP, 64U, big_udp, 100U));
    lan_drain(lan);

    /* Bringing eth0 DOWN blocks eth0 routes & RX/TX while keeping loopback working */
    req.flags = MICROS_NET_IFACE_SET_LINK_UP;
    req.u8_b = 0U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(!net_route_lookup_v4(n0, 0U, net_ipv4_make(10, 0, 2, 2), &nh, &rif));
    CHECK(net_route_lookup_v4(n0, 0U, net_ipv4_make(127, 0, 0, 1), &nh, &rif) && rif == MICROS_NET_IFACE_LO);
    CHECK(!net_ipv4_tx(n0, io0, 0U, 0U, net_ipv4_make(10, 0, 2, 2), MICROS_VFS_IPPROTO_UDP, 64U, big_udp, 32U));
    CHECK(net_ipv4_tx(n0, io0, 0U, 0U, net_ipv4_make(127, 0, 0, 1), MICROS_VFS_IPPROTO_UDP, 64U, big_udp, 32U));
    /* Bring eth0 back UP and restore MTU 1500 */
    req.flags = MICROS_NET_IFACE_SET_LINK_UP | MICROS_NET_IFACE_SET_MTU;
    req.u8_b = 1U;
    req.mtu = 1500U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

    /* 4. Static permanent ARP entries survive TTL expiry and resist network ARP overwrite */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_ARP_SET;
    req.ipv4_a = net_ipv4_make(10, 0, 2, 99);
    req.ip_a[0] = 0x52U; req.ip_a[1] = 0x54U; req.ip_a[2] = 0x00U;
    req.ip_a[3] = 0xdeU; req.ip_a[4] = 0xadU; req.ip_a[5] = 0xbeU;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

    /* Reject multicast MAC */
    req.ip_a[0] = 0x01U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_MALFORMED);

    /* Attempt spoofed dynamic ARP update on static entry -> must NOT overwrite */
    uint8_t spoof_mac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    net_arp_update(n0, io0, net_ipv4_make(10, 0, 2, 99), spoof_mac);
    /* Advance clock well past ARP TTL -> static entry must survive while dynamic entries expire */
    lan->clock_ms += MICROS_NET_ARP_TTL_MS * 5U;
    micros_net_tick(n0, io0);
    micros_net_fill_info_snapshot(n0, &isnap);
    bool saw_perm = false;
    for (uint8_t i = 0; i < isnap.arp_count; ++i) {
        if (isnap.arp[i].ipv4_be == net_ipv4_make(10, 0, 2, 99)) {
            CHECK(isnap.arp[i].flags == (MICROS_NET_ARP_FLAG_COMPLETE | MICROS_NET_ARP_FLAG_PERM));
            CHECK(isnap.arp[i].mac[3] == 0xdeU && isnap.arp[i].mac[4] == 0xadU);
            saw_perm = true;
        }
    }
    CHECK(saw_perm);

    /* Flush dynamic only keeps permanent; flush all removes permanent */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_ARP_FLUSH;
    req.flags = 0U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    micros_net_fill_info_snapshot(n0, &isnap);
    CHECK(isnap.arp_count == 1U);
    req.flags = MICROS_NET_ARP_FLUSH_ALL;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    micros_net_fill_info_snapshot(n0, &isnap);
    CHECK(isnap.arp_count == 0U);
    return 0;
}

static int test_stateful_firewall_v4_v6(struct virtual_lan *lan)
{
    lan_init(lan);
    struct micros_net_state *n0 = &lan->nodes[0]; /* 10.0.2.15 / fd00::15 */
    struct micros_net_state *n1 = &lan->nodes[1]; /* 10.0.2.2  / fd00::2  */
    const struct micros_net_io *io0 = &lan->ios[0];
    const struct micros_net_io *io1 = &lan->ios[1];
    struct micros_net_config_req req;
    struct micros_net_fw_snapshot fws;
    struct micros_net_conntrack_snapshot cts;

    /* 1. Start TCP listeners on n0:8080 (v4) and n1:9090 (v4) and n0:[::]:8081 (v6) */
    uint32_t s0_v4 = 0U, s1_v4 = 0U, s0_v6 = 0U;
    static const uint8_t v6_any[16] = {0};
    static const uint8_t v6_n0[16] = {0xfd, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x15};
    struct micros_net_addr a0_v4 = make_v4(0, 0, 0, 0, 8080U);
    struct micros_net_addr a1_v4 = make_v4(0, 0, 0, 0, 9090U);
    struct micros_net_addr a0_v6 = make_v6(v6_any, 8081U);

    CHECK(micros_net_socket_create(n0, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &s0_v4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(n0, s0_v4, &a0_v4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(n0, s0_v4, 4U) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(n1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &s1_v4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(n1, s1_v4, &a1_v4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(n1, s1_v4, 4U) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(n0, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_STREAM, 0U, true, &s0_v6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_bind(n0, s0_v6, &a0_v6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(n0, s0_v6, 4U) == MICROS_VFS_RESULT_OK);

    /* 2. Enable firewall on n0 with INPUT policy REJECT, OUTPUT policy ALLOW, skip_lo=1 */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_FW_SET_STATE;
    req.flags = MICROS_NET_FW_SET_ENABLED | MICROS_NET_FW_SET_IN_POLICY | MICROS_NET_FW_SET_OUT_POLICY;
    req.u8_a = 1U;
    req.u8_b = MICROS_NET_FW_ACT_REJECT;
    req.u8_c = MICROS_NET_FW_ACT_ALLOW;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

    /* 3. Unsolicited inbound TCP from n1 -> n0:8080 must be REJECTED immediately with TCP RST! */
    uint32_t c1 = 0U;
    struct micros_net_addr dst_n0_8080 = make_v4(10, 0, 2, 15, 8080U);
    CHECK(micros_net_socket_create(n1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &c1) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(n1, io1, c1, &dst_n0_8080, true) == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    uint32_t so_err[8] = {0};
    uint32_t opt_len = 0U;
    CHECK(micros_net_socket_getsockopt(n1, c1, MICROS_VFS_SOL_SOCKET, MICROS_VFS_SO_ERROR, so_err, &opt_len)
          == MICROS_VFS_RESULT_OK);
    CHECK(so_err[0] == (uint32_t)MICROS_VFS_RESULT_CONN_REFUSED);
    CHECK(micros_net_socket_close(n1, io1, c1) == MICROS_VFS_RESULT_OK);

    micros_net_fill_fw_snapshot(n0, lan->clock_ms, &fws);
    CHECK(fws.enabled == 1U && fws.in_policy == MICROS_NET_FW_ACT_REJECT);
    CHECK(fws.default_in_packets >= 1U && fws.reject_sent >= 1U);

    /* 4. Outbound TCP from n0 -> n1:9090 creates conntrack state -> return SYN-ACK & data PASS even under INPUT REJECT! */
    uint32_t c0 = 0U, acc1 = 0U;
    struct micros_net_addr dst_n1_9090 = make_v4(10, 0, 2, 2, 9090U);
    CHECK(micros_net_socket_create(n0, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &c0) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(n0, io0, c0, &dst_n1_9090, true) == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK(micros_net_socket_accept(n1, s1_v4, &acc1, NULL) == MICROS_VFS_RESULT_OK);
    size_t sent = 0U, got = 0U;
    uint8_t rbuf[32] = {0};
    CHECK(micros_net_socket_send(n0, io0, c0, (const uint8_t *)"STATEFUL", 8U, 0U, NULL, &sent) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);
    CHECK(micros_net_socket_recv(n1, io1, acc1, rbuf, sizeof(rbuf), 0U, &got, NULL, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(got == 8U && memcmp(rbuf, "STATEFUL", 8U) == 0);
    /* Conntrack table must show ESTABLISHED flow */
    micros_net_fill_conntrack_snapshot(n0, lan->clock_ms, &cts);
    CHECK(cts.count >= 1U && cts.entries[0].ct_state == MICROS_NET_CT_ESTABLISHED);
    CHECK(cts.entries[0].packets >= 3U);
    CHECK(micros_net_socket_close(n0, io0, c0) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(n1, io1, acc1) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);

    /* 5. Add ALLOW rule for INPUT IPv4 TCP from 10.0.2.0/24 dport 8080:8080 -> inbound now succeeds! */
    uint32_t rid1 = 0U;
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_FW_RULE_ADD;
    req.u8_a = MICROS_NET_FW_DIR_IN;
    req.u8_b = MICROS_NET_FW_ACT_ALLOW;
    req.u8_c = MICROS_NET_FW_AF_IPV4;
    req.u8_d = MICROS_VFS_IPPROTO_TCP;
    req.u8_e = MICROS_NET_IFACE_ETH0;
    req.u8_f = 24U;
    req.ip_a[0] = 10U; req.ip_a[1] = 0U; req.ip_a[2] = 2U; req.ip_a[3] = 0U;
    req.u16_c = 8080U;
    req.u16_d = 8080U;
    req.flags = MICROS_NET_FW_RULE_TCP_SYN;
    CHECK(micros_net_config(n0, io0, &req, &rid1) == MICROS_VFS_RESULT_OK);
    CHECK(rid1 == 1U);

    uint32_t c2 = 0U, acc0 = 0U;
    CHECK(micros_net_socket_create(n1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &c2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(n1, io1, c2, &dst_n0_8080, true) == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK(micros_net_socket_accept(n0, s0_v4, &acc0, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(n1, io1, c2) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(n0, io0, acc0) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);

    micros_net_fill_fw_snapshot(n0, lan->clock_ms, &fws);
    CHECK(fws.rule_count == 1U && fws.rules[0].packets >= 1U && fws.rules[0].bytes >= 40U);

    /* 6. Insert a higher-priority DROP rule at position 1 -> overrides ALLOW rule at position 2! */
    uint32_t rid2 = 0U;
    req.id_or_pos = 1U;
    req.u8_b = MICROS_NET_FW_ACT_DROP;
    req.flags = 0U;
    CHECK(micros_net_config(n0, io0, &req, &rid2) == MICROS_VFS_RESULT_OK);
    CHECK(rid2 == 2U);

    /* Flush conntrack so new SYN hits position-1 DROP rule */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_CT_FLUSH;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

    uint32_t c3 = 0U;
    CHECK(micros_net_socket_create(n1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &c3) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(n1, io1, c3, &dst_n0_8080, true) == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK(micros_net_socket_accept(n0, s0_v4, &acc0, NULL) == MICROS_VFS_RESULT_AGAIN);
    CHECK(micros_net_socket_close(n1, io1, c3) == MICROS_VFS_RESULT_OK);

    /* Delete rule id 2 -> ALLOW rule id 1 takes effect again */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_FW_RULE_DEL;
    req.id_or_pos = rid2;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_NOT_FOUND);

    /* 7. IPv6 inbound to n0:8081 blocked by INPUT REJECT (NDP still works!), allowed after IPv6 CIDR rule */
    uint32_t c6 = 0U, acc6 = 0U;
    struct micros_net_addr dst_n0_v6 = make_v6(v6_n0, 8081U);
    CHECK(micros_net_socket_create(n1, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_STREAM, 0U, true, &c6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(n1, io1, c6, &dst_n0_v6, true) == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK(micros_net_socket_getsockopt(n1, c6, MICROS_VFS_SOL_SOCKET, MICROS_VFS_SO_ERROR, so_err, &opt_len)
          == MICROS_VFS_RESULT_OK);
    CHECK(so_err[0] == (uint32_t)MICROS_VFS_RESULT_CONN_REFUSED);
    CHECK(micros_net_socket_close(n1, io1, c6) == MICROS_VFS_RESULT_OK);

    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_FW_RULE_ADD;
    req.u8_a = MICROS_NET_FW_DIR_IN;
    req.u8_b = MICROS_NET_FW_ACT_ALLOW;
    req.u8_c = MICROS_NET_FW_AF_IPV6;
    req.u8_d = MICROS_VFS_IPPROTO_TCP;
    req.u8_e = MICROS_NET_IFACE_ETH0;
    req.u8_f = 64U;
    req.ip_a[0] = 0xfdU;
    req.u16_c = 8081U;
    req.u16_d = 8081U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(n1, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_STREAM, 0U, true, &c6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(n1, io1, c6, &dst_n0_v6, true) == MICROS_VFS_RESULT_IN_PROGRESS);
    lan_drain(lan);
    CHECK(micros_net_socket_accept(n0, s0_v6, &acc6, NULL) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(n1, io1, c6) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(n0, io0, acc6) == MICROS_VFS_RESULT_OK);
    lan_drain(lan);

    /* 8. skip_lo=0 enforces INPUT rules even on loopback without OUTPUT conntrack bypassing INPUT! */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_FW_SET_STATE;
    req.flags = MICROS_NET_FW_SET_SKIP_LO;
    req.u8_d = 0U;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

    uint32_t clo = 0U;
    struct micros_net_addr dst_lo_8080 = make_v4(127, 0, 0, 1, 8080U);
    CHECK(micros_net_socket_create(n0, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &clo) == MICROS_VFS_RESULT_OK);
    /* Rule 1 only matched iface=eth0, so loopback SYN hits INPUT REJECT and gets ECONNREFUSED! */
    CHECK(micros_net_socket_connect(n0, io0, clo, &dst_lo_8080, false) == MICROS_VFS_RESULT_CONN_REFUSED);
    CHECK(micros_net_socket_close(n0, io0, clo) == MICROS_VFS_RESULT_OK);

    /* Zero counters & flush rules */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_NET_PROTOCOL_VERSION;
    req.cmd = MICROS_NET_CFG_FW_ZERO;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    micros_net_fill_fw_snapshot(n0, lan->clock_ms, &fws);
    CHECK(fws.default_in_packets == 0U && fws.reject_sent == 0U && fws.rules[0].packets == 0U);
    req.cmd = MICROS_NET_CFG_FW_FLUSH;
    CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
    micros_net_fill_fw_snapshot(n0, lan->clock_ms, &fws);
    CHECK(fws.rule_count == 0U);

    /* 9. Review regressions:
     *    (a) /32 netmask must NOT treat local unicast as directed broadcast (REJECT + conntrack still work)
     *    (b) SYN|FIN and SYN|RST must NOT match TCP_SYN rule
     *    (c) Broadcast/multicast/unspecified src_ip must NOT emit synthetic REJECT reply
     *    (d) Conntrack lookup enforces iface match (lo flow does not allow eth0 spoofed packet)
     *    (e) Loopback dest on eth0 rejected; DHCP micros_net_set_ipv4 preserves user default gateway in cfg
     *    (f) Lowered eth0 MTU returns MSG_SIZE on oversized UDP send
     *    (g) next_rule_id wraps past UINT32_MAX to 1 (never 0) */
    {
        /* (a) /32 mask: local unicast 10.0.2.15 still emits REJECT RST */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_IFACE_SET;
        req.u8_a = MICROS_NET_IFACE_ETH0;
        req.flags = MICROS_NET_IFACE_SET_NETMASK;
        req.ipv4_b = net_ipv4_make(255, 255, 255, 255);
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

        /* Add host route to 10.0.2.2 so n0 can send REJECT RST back on /32 */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_ROUTE_ADD;
        req.u8_a = MICROS_NET_IFACE_ETH0;
        req.ipv4_a = net_ipv4_make(10, 0, 2, 2);
        req.ipv4_b = net_ipv4_make(255, 255, 255, 255);
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

        uint32_t c32 = 0U;
        CHECK(micros_net_socket_create(n1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, true, &c32) == MICROS_VFS_RESULT_OK);
        CHECK(micros_net_socket_connect(n1, io1, c32, &dst_n0_8080, true) == MICROS_VFS_RESULT_IN_PROGRESS);
        lan_drain(lan);
        CHECK(micros_net_socket_getsockopt(n1, c32, MICROS_VFS_SOL_SOCKET, MICROS_VFS_SO_ERROR, so_err, &opt_len)
              == MICROS_VFS_RESULT_OK);
        CHECK(so_err[0] == (uint32_t)MICROS_VFS_RESULT_CONN_REFUSED);
        CHECK(micros_net_socket_close(n1, io1, c32) == MICROS_VFS_RESULT_OK);
        micros_net_fill_fw_snapshot(n0, lan->clock_ms, &fws);
        CHECK(fws.reject_sent >= 1U);

        /* Restore /24 netmask */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_IFACE_SET;
        req.u8_a = MICROS_NET_IFACE_ETH0;
        req.flags = MICROS_NET_IFACE_SET_NETMASK;
        req.ipv4_b = net_ipv4_make(255, 255, 255, 0);
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

        /* (b) SYN|FIN and SYN|RST rejected by TCP_SYN rule */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_FW_RULE_ADD;
        req.u8_a = MICROS_NET_FW_DIR_IN;
        req.u8_b = MICROS_NET_FW_ACT_ALLOW;
        req.u8_c = MICROS_NET_FW_AF_IPV4;
        req.u8_d = MICROS_VFS_IPPROTO_TCP;
        req.u8_e = MICROS_NET_IFACE_ETH0;
        req.u16_c = 8080U;
        req.u16_d = 8080U;
        req.flags = MICROS_NET_FW_RULE_TCP_SYN;
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);

        uint8_t bad_syn[40];
        memset(bad_syn, 0, sizeof(bad_syn));
        bad_syn[0] = 0x45U; bad_syn[3] = 40U; bad_syn[8] = 64U; bad_syn[9] = MICROS_VFS_IPPROTO_TCP;
        bad_syn[12] = 10U; bad_syn[13] = 0U; bad_syn[14] = 2U; bad_syn[15] = 2U;
        bad_syn[16] = 10U; bad_syn[17] = 0U; bad_syn[18] = 2U; bad_syn[19] = 15U;
        net_wr16(&bad_syn[20], 40000U);
        net_wr16(&bad_syn[22], 8080U);
        bad_syn[32] = 0x50U;
        bad_syn[33] = NET_TCP_SYN | NET_TCP_FIN;
        CHECK(!net_fw_check_v4(n0, io0, 0U, MICROS_NET_FW_DIR_IN, MICROS_NET_IFACE_ETH0, bad_syn, sizeof(bad_syn)));
        bad_syn[33] = NET_TCP_SYN | NET_TCP_RST;
        CHECK(!net_fw_check_v4(n0, io0, 0U, MICROS_NET_FW_DIR_IN, MICROS_NET_IFACE_ETH0, bad_syn, sizeof(bad_syn)));

        /* (c) Spoofed src 0.0.0.0 and 224.0.0.1 must NOT increment reject_sent */
        uint64_t rej_before = n0->fw[0].reject_sent;
        bad_syn[33] = NET_TCP_SYN;
        bad_syn[12] = 0U; bad_syn[13] = 0U; bad_syn[14] = 0U; bad_syn[15] = 0U;
        net_wr16(&bad_syn[22], 9999U);
        CHECK(!net_fw_check_v4(n0, io0, 0U, MICROS_NET_FW_DIR_IN, MICROS_NET_IFACE_ETH0, bad_syn, sizeof(bad_syn)));
        bad_syn[12] = 224U; bad_syn[15] = 1U;
        CHECK(!net_fw_check_v4(n0, io0, 0U, MICROS_NET_FW_DIR_IN, MICROS_NET_IFACE_ETH0, bad_syn, sizeof(bad_syn)));
        CHECK(n0->fw[0].reject_sent == rej_before);

        /* (d) Loopback conntrack entry does NOT match packet arriving on eth0 */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_CT_FLUSH;
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
        uint8_t lo_syn[40];
        memset(lo_syn, 0, sizeof(lo_syn));
        lo_syn[0] = 0x45U; lo_syn[3] = 40U; lo_syn[8] = 64U; lo_syn[9] = MICROS_VFS_IPPROTO_TCP;
        lo_syn[12] = 10U; lo_syn[13] = 0U; lo_syn[14] = 2U; lo_syn[15] = 15U;
        lo_syn[16] = 10U; lo_syn[17] = 0U; lo_syn[18] = 2U; lo_syn[19] = 15U;
        net_wr16(&lo_syn[20], 41111U);
        net_wr16(&lo_syn[22], 9999U);
        lo_syn[32] = 0x50U;
        lo_syn[33] = NET_TCP_SYN;
        /* Allowed on OUTPUT lo (out_policy = ALLOW) -> creates lo conntrack entry */
        CHECK(net_fw_check_v4(n0, io0, 0U, MICROS_NET_FW_DIR_OUT, MICROS_NET_IFACE_LO, lo_syn, sizeof(lo_syn)));
        /* Spoofed reverse packet arriving on eth0 must NOT match lo conntrack entry */
        net_wr16(&lo_syn[20], 9999U);
        net_wr16(&lo_syn[22], 41111U);
        lo_syn[33] = NET_TCP_SYN | NET_TCP_ACK;
        CHECK(!net_fw_check_v4(n0, io0, 0U, MICROS_NET_FW_DIR_IN, MICROS_NET_IFACE_ETH0, lo_syn, sizeof(lo_syn)));

        /* (e) Loopback dest on eth0 rejected; user default gw preserved in cfg across micros_net_set_ipv4 */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_ROUTE_ADD;
        req.u8_a = MICROS_NET_IFACE_ETH0;
        req.ipv4_a = net_ipv4_make(127, 0, 0, 0);
        req.ipv4_b = net_ipv4_make(255, 0, 0, 0);
        req.ipv4_c = net_ipv4_make(10, 0, 2, 2);
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_MALFORMED);

        req.ipv4_a = 0U;
        req.ipv4_b = 0U;
        req.ipv4_c = net_ipv4_make(10, 0, 2, 9);
        req.id_or_pos = 10U;
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
        micros_net_set_ipv4(n0, net_ipv4_make(10, 0, 2, 15), net_ipv4_make(255, 255, 255, 0),
                            net_ipv4_make(10, 0, 2, 2), net_ipv4_make(10, 0, 2, 3));
        CHECK(n0->cfg.gateway_v4_be == net_ipv4_make(10, 0, 2, 9));

        /* (f) Lowered eth0 MTU returns MSG_SIZE on oversized UDP send */
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_IFACE_SET;
        req.u8_a = MICROS_NET_IFACE_ETH0;
        req.flags = MICROS_NET_IFACE_SET_MTU;
        req.mtu = 600U;
        CHECK(micros_net_config(n0, io0, &req, NULL) == MICROS_VFS_RESULT_OK);
        uint32_t uh = 0U;
        CHECK(micros_net_socket_create(n0, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0U, true, &uh) == MICROS_VFS_RESULT_OK);
        uint8_t ud[600];
        memset(ud, 0x55, sizeof(ud));
        struct micros_net_addr udst = make_v4(10, 0, 2, 2, 5555U);
        size_t usent = 0U;
        CHECK(micros_net_socket_send(n0, io0, uh, ud, sizeof(ud), 0U, &udst, &usent) == MICROS_VFS_RESULT_MSG_SIZE);
        CHECK(micros_net_socket_close(n0, io0, uh) == MICROS_VFS_RESULT_OK);

        /* (g) Rule ID wraparound skips 0 */
        n0->fw[0].next_rule_id = UINT32_MAX;
        uint32_t wid = 0U;
        memset(&req, 0, sizeof(req));
        req.version = MICROS_NET_PROTOCOL_VERSION;
        req.cmd = MICROS_NET_CFG_FW_RULE_ADD;
        req.u8_a = MICROS_NET_FW_DIR_OUT;
        req.u8_b = MICROS_NET_FW_ACT_ALLOW;
        CHECK(micros_net_config(n0, io0, &req, &wid) == MICROS_VFS_RESULT_OK && wid == 1U);
    }

    CHECK(micros_net_socket_close(n0, io0, s0_v4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(n1, io1, s1_v4) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_close(n0, io0, s0_v6) == MICROS_VFS_RESULT_OK);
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
    if (test_dynamic_routing_iface_and_arp(&lan) != 0) return 1;
    if (test_stateful_firewall_v4_v6(&lan) != 0) return 1;
    printf("net_core_test: ok\n");
    return 0;
}
