#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond, code) \
    do { \
        if (!(cond)) { \
            printf("NET_PROBE_FAIL code=%d errno=%d\n", (code), errno); \
            return (code); \
        } \
    } while (0)

static uint16_t icmp_checksum(const uint8_t *buf, size_t len)
{
    uint32_t sum = 0U;

    for (size_t i = 0; i + 1U < len; i += 2U) {
        sum += ((uint32_t)buf[i] << 8) | buf[i + 1U];
    }
    if ((len & 1U) != 0U) {
        sum += (uint32_t)buf[len - 1U] << 8;
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xffffU) + (sum >> 16);
    }
    return (uint16_t)(~sum);
}

static int wait_readable(int fd, int timeout_ms)
{
    struct pollfd pfd;

    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, timeout_ms);
}

static int recv_all_exact(int fd, char *buf, size_t want)
{
    size_t got = 0U;

    while (got < want) {
        if (wait_readable(fd, 3000) <= 0) {
            return -1;
        }
        ssize_t n = read(fd, buf + got, want - got);

        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static int test_net_if(void)
{
    char ifname[IF_NAMESIZE];
    struct if_nameindex *list;

    CHECK(if_nametoindex("lo") == 1U, 10);
    CHECK(if_nametoindex("eth0") == 2U, 11);
    CHECK(if_nametoindex("wg0") == 3U, 12);
    CHECK(if_nametoindex("eth9") == 0U, 13);
    CHECK(if_indextoname(1U, ifname) == ifname && strcmp(ifname, "lo") == 0, 14);
    CHECK(if_indextoname(2U, ifname) == ifname && strcmp(ifname, "eth0") == 0, 15);
    CHECK(if_indextoname(3U, ifname) == ifname && strcmp(ifname, "wg0") == 0, 16);
    list = if_nameindex();
    CHECK(list != NULL, 17);
    CHECK(list[0].if_index == 1U && strcmp(list[0].if_name, "lo") == 0, 18);
    CHECK(list[1].if_index == 2U && strcmp(list[1].if_name, "eth0") == 0, 19);
    CHECK(list[2].if_index == 3U && strcmp(list[2].if_name, "wg0") == 0, 20);
    CHECK(list[3].if_index == 0U && list[3].if_name == NULL, 21);
    if_freenameindex(list);
    return 0;
}

static int test_udp4_and_arp(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in dst;
    struct sockaddr_in src;
    socklen_t slen = (socklen_t)sizeof(src);
    char rbuf[64];
    ssize_t n = -1;

    CHECK(fd >= 0, 20);
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(7777U);
    CHECK(inet_pton(AF_INET, "10.0.2.2", &dst.sin_addr) == 1, 21);

    /* Retry up to 4 times in case first packet triggers ARP resolution. */
    for (int attempt = 0; attempt < 4; ++attempt) {
        CHECK(sendto(fd, "hello-virtio", 12U, 0, (const struct sockaddr *)&dst, sizeof(dst)) == 12, 22);
        if (wait_readable(fd, 800) > 0) {
            memset(rbuf, 0, sizeof(rbuf));
            slen = (socklen_t)sizeof(src);
            n = recvfrom(fd, rbuf, sizeof(rbuf), MSG_DONTWAIT, (struct sockaddr *)&src, &slen);
            if (n > 0) {
                break;
            }
        }
    }
    CHECK(n == 17, 23);
    CHECK(memcmp(rbuf, "udp4:hello-virtio", 17U) == 0, 24);
    CHECK(src.sin_family == AF_INET && src.sin_addr.s_addr == dst.sin_addr.s_addr
          && ntohs(src.sin_port) == 7777U, 25);
    CHECK(close(fd) == 0, 26);
    return 0;
}

static int test_tcp4_dhcp_stream_and_refused(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in dst;
    struct sockaddr_in local;
    struct sockaddr_in peer;
    socklen_t len;
    char rbuf[64];

    CHECK(fd >= 0, 30);
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(8080U);
    CHECK(inet_pton(AF_INET, "10.0.2.2", &dst.sin_addr) == 1, 31);
    CHECK(connect(fd, (const struct sockaddr *)&dst, sizeof(dst)) == 0, 32);

    /* Verify DHCPv4 lease (10.0.2.16) was acquired over VirtIO-Net. */
    len = (socklen_t)sizeof(local);
    CHECK(getsockname(fd, (struct sockaddr *)&local, &len) == 0, 33);
    CHECK(local.sin_family == AF_INET && local.sin_port != 0U, 34);
    {
        char ipbuf[INET_ADDRSTRLEN];

        CHECK(inet_ntop(AF_INET, &local.sin_addr, ipbuf, sizeof(ipbuf)) != NULL, 35);
        CHECK(strcmp(ipbuf, "10.0.2.16") == 0, 36);
    }
    len = (socklen_t)sizeof(peer);
    CHECK(getpeername(fd, (struct sockaddr *)&peer, &len) == 0, 37);
    CHECK(peer.sin_addr.s_addr == dst.sin_addr.s_addr && ntohs(peer.sin_port) == 8080U, 38);

    CHECK(write(fd, "micros-tcp4-stream", 18U) == 18, 39);
    memset(rbuf, 0, sizeof(rbuf));
    CHECK(recv_all_exact(fd, rbuf, 18U) == 0, 40);
    CHECK(memcmp(rbuf, "MICROS-TCP4-STREAM", 18U) == 0, 41);

    CHECK(send(fd, "second-chunk", 12U, 0) == 12, 42);
    memset(rbuf, 0, sizeof(rbuf));
    CHECK(recv_all_exact(fd, rbuf, 12U) == 0, 43);
    CHECK(memcmp(rbuf, "SECOND-CHUNK", 12U) == 0, 44);

    CHECK(shutdown(fd, SHUT_WR) == 0, 45);
    CHECK(wait_readable(fd, 3000) > 0, 46);
    CHECK(read(fd, rbuf, sizeof(rbuf)) == 0, 47);
    CHECK(close(fd) == 0, 48);

    /* Closed port must return ECONNREFUSED via remote RST. */
    int fd2 = socket(AF_INET, SOCK_STREAM, 0);

    CHECK(fd2 >= 0, 49);
    dst.sin_port = htons(8099U);
    errno = 0;
    CHECK(connect(fd2, (const struct sockaddr *)&dst, sizeof(dst)) < 0 && errno == ECONNREFUSED, 50);
    CHECK(close(fd2) == 0, 51);
    return 0;
}

static int test_dns_a_and_aaaa(void)
{
    struct addrinfo hints;
    struct addrinfo *ai = NULL;
    bool got_v4 = false;
    bool got_v6 = false;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    CHECK(getaddrinfo("peer.micros.test", "8080", &hints, &ai) == 0 && ai != NULL, 60);

    for (struct addrinfo *p = ai; p != NULL; p = p->ai_next) {
        char host[64];

        if (p->ai_family == AF_INET) {
            const struct sockaddr_in *s4 = (const struct sockaddr_in *)p->ai_addr;

            CHECK(ntohs(s4->sin_port) == 8080U, 61);
            CHECK(inet_ntop(AF_INET, &s4->sin_addr, host, sizeof(host)) != NULL, 62);
            if (strcmp(host, "10.0.2.2") == 0) {
                got_v4 = true;
            }
        } else if (p->ai_family == AF_INET6) {
            const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)p->ai_addr;

            CHECK(ntohs(s6->sin6_port) == 8080U, 63);
            CHECK(getnameinfo(p->ai_addr, p->ai_addrlen, host, sizeof(host), NULL, 0,
                              NI_NUMERICHOST) == 0, 64);
            if (strcmp(host, "fd00::2") == 0) {
                got_v6 = true;
            }
        }
    }
    freeaddrinfo(ai);
    CHECK(got_v4 && got_v6, 65);

    ai = NULL;
    CHECK(getaddrinfo("no-such.micros.test", "80", &hints, &ai) == EAI_NONAME && ai == NULL, 66);
    return 0;
}

static int test_ipv6_ndp_udp_tcp_loopback(void)
{
    int ufd = socket(AF_INET6, SOCK_DGRAM, 0);
    struct sockaddr_in6 dst;
    struct sockaddr_in6 src;
    socklen_t slen;
    char rbuf[64];
    ssize_t n = -1;

    CHECK(ufd >= 0, 70);
    int v6only = 1;
    int hops = 32;
    socklen_t olen = (socklen_t)sizeof(int);

    CHECK(setsockopt(ufd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) == 0, 71);
    v6only = 0;
    CHECK(getsockopt(ufd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, &olen) == 0 && v6only == 1, 72);
    CHECK(setsockopt(ufd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &hops, sizeof(hops)) == 0, 73);
    hops = 0;
    CHECK(getsockopt(ufd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &hops, &olen) == 0 && hops == 32, 74);

    memset(&dst, 0, sizeof(dst));
    dst.sin6_family = AF_INET6;
    dst.sin6_port = htons(7778U);
    CHECK(inet_pton(AF_INET6, "fd00::2", &dst.sin6_addr) == 1, 75);

    for (int attempt = 0; attempt < 4; ++attempt) {
        CHECK(sendto(ufd, "hello-v6", 8U, 0, (const struct sockaddr *)&dst, sizeof(dst)) == 8, 76);
        if (wait_readable(ufd, 800) > 0) {
            memset(rbuf, 0, sizeof(rbuf));
            slen = (socklen_t)sizeof(src);
            n = recvfrom(ufd, rbuf, sizeof(rbuf), MSG_DONTWAIT, (struct sockaddr *)&src, &slen);
            if (n > 0) {
                break;
            }
        }
    }
    CHECK(n == 13 && memcmp(rbuf, "udp6:hello-v6", 13U) == 0, 77);
    CHECK(src.sin6_family == AF_INET6 && ntohs(src.sin6_port) == 7778U, 78);
    CHECK(close(ufd) == 0, 79);

    /* TCPv6 stream + half-close over VirtIO-Net */
    int tfd = socket(AF_INET6, SOCK_STREAM, 0);

    CHECK(tfd >= 0, 80);
    dst.sin6_port = htons(8081U);
    CHECK(connect(tfd, (const struct sockaddr *)&dst, sizeof(dst)) == 0, 81);
    CHECK(write(tfd, "micros-tcp6-ok", 14U) == 14, 82);
    memset(rbuf, 0, sizeof(rbuf));
    CHECK(recv_all_exact(tfd, rbuf, 14U) == 0, 83);
    CHECK(memcmp(rbuf, "MICROS-TCP6-OK", 14U) == 0, 84);
    CHECK(shutdown(tfd, SHUT_WR) == 0, 85);
    CHECK(wait_readable(tfd, 3000) > 0, 86);
    CHECK(read(tfd, rbuf, sizeof(rbuf)) == 0, 87);
    CHECK(close(tfd) == 0, 88);

    /* Closed IPv6 TCP port -> ECONNREFUSED */
    int tfd2 = socket(AF_INET6, SOCK_STREAM, 0);

    CHECK(tfd2 >= 0, 89);
    dst.sin6_port = htons(8099U);
    errno = 0;
    CHECK(connect(tfd2, (const struct sockaddr *)&dst, sizeof(dst)) < 0 && errno == ECONNREFUSED, 90);
    CHECK(close(tfd2) == 0, 91);

    /* IPv6 loopback ::1 listen -> connect -> accept -> echo */
    int lfd = socket(AF_INET6, SOCK_STREAM, 0);
    int cfd = socket(AF_INET6, SOCK_STREAM, 0);
    struct sockaddr_in6 lo6;

    CHECK(lfd >= 0 && cfd >= 0, 92);
    memset(&lo6, 0, sizeof(lo6));
    lo6.sin6_family = AF_INET6;
    lo6.sin6_addr = in6addr_loopback;
    lo6.sin6_port = htons(19006U);
    CHECK(bind(lfd, (const struct sockaddr *)&lo6, sizeof(lo6)) == 0, 93);
    CHECK(listen(lfd, 4) == 0, 94);
    CHECK(connect(cfd, (const struct sockaddr *)&lo6, sizeof(lo6)) == 0, 95);
    int afd = accept(lfd, NULL, NULL);

    CHECK(afd >= 0, 96);
    CHECK(write(cfd, "loop6", 5U) == 5, 97);
    memset(rbuf, 0, sizeof(rbuf));
    CHECK(read(afd, rbuf, 5U) == 5 && memcmp(rbuf, "loop6", 5U) == 0, 98);
    CHECK(close(afd) == 0 && close(cfd) == 0 && close(lfd) == 0, 99);
    return 0;
}

static int test_raw_icmp4_and_icmp6(void)
{
    /* 1. Raw ICMPv4 ping to 10.0.2.2 */
    int r4 = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    int ttl = 42;
    socklen_t tlen = (socklen_t)sizeof(ttl);
    struct sockaddr_in dst4;
    uint8_t pkt[32];
    uint8_t rx[128];

    CHECK(r4 >= 0, 100);
    CHECK(setsockopt(r4, IPPROTO_IP, IP_TTL, &ttl, sizeof(ttl)) == 0, 101);
    ttl = 0;
    CHECK(getsockopt(r4, IPPROTO_IP, IP_TTL, &ttl, &tlen) == 0 && ttl == 42, 102);

    memset(&dst4, 0, sizeof(dst4));
    dst4.sin_family = AF_INET;
    CHECK(inet_pton(AF_INET, "10.0.2.2", &dst4.sin_addr) == 1, 103);

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 8U; /* Echo Request */
    pkt[4] = 0x4dU;
    pkt[5] = 0x49U;
    pkt[6] = 0x00U;
    pkt[7] = 0x01U;
    memcpy(pkt + 8, "ping4", 5U);
    uint16_t ck = icmp_checksum(pkt, 13U);

    pkt[2] = (uint8_t)(ck >> 8);
    pkt[3] = (uint8_t)ck;
    CHECK(sendto(r4, pkt, 13U, 0, (const struct sockaddr *)&dst4, sizeof(dst4)) == 13, 104);
    CHECK(wait_readable(r4, 3000) > 0, 105);
    ssize_t n = recvfrom(r4, rx, sizeof(rx), MSG_DONTWAIT, NULL, NULL);

    CHECK(n >= 33, 106);
    size_t ihl = (size_t)(rx[0] & 0x0fU) * 4U;

    CHECK(ihl >= 20U && (size_t)n >= ihl + 13U, 107);
    CHECK(rx[ihl] == 0U && rx[ihl + 1U] == 0U, 108);
    CHECK(rx[ihl + 4U] == 0x4dU && rx[ihl + 5U] == 0x49U && rx[ihl + 7U] == 0x01U, 109);
    CHECK(memcmp(rx + ihl + 8U, "ping4", 5U) == 0, 110);
    CHECK(close(r4) == 0, 111);

    /* 2. Raw ICMPv6 ping to fd00::2 */
    int r6 = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6);
    struct sockaddr_in6 dst6;

    CHECK(r6 >= 0, 112);
    memset(&dst6, 0, sizeof(dst6));
    dst6.sin6_family = AF_INET6;
    CHECK(inet_pton(AF_INET6, "fd00::2", &dst6.sin6_addr) == 1, 113);

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 128U; /* ICMPv6 Echo Request */
    pkt[4] = 0x4dU;
    pkt[5] = 0x56U;
    pkt[6] = 0x00U;
    pkt[7] = 0x01U;
    memcpy(pkt + 8, "ping6", 5U);
    CHECK(sendto(r6, pkt, 13U, 0, (const struct sockaddr *)&dst6, sizeof(dst6)) == 13, 114);
    CHECK(wait_readable(r6, 3000) > 0, 115);
    n = recvfrom(r6, rx, sizeof(rx), MSG_DONTWAIT, NULL, NULL);
    CHECK(n >= 13, 116);
    CHECK(rx[0] == 129U && rx[1] == 0U, 117);
    CHECK(rx[4] == 0x4dU && rx[5] == 0x56U && rx[7] == 0x01U, 118);
    CHECK(memcmp(rx + 8, "ping6", 5U) == 0, 119);
    CHECK(close(r6) == 0, 120);

    /* 3. Live sysconf(_SC_IPV6) / sysconf(_SC_RAW_SOCKETS) and non-root SOCK_RAW EPERM */
    errno = 0;
    CHECK(sysconf(_SC_IPV6) == _POSIX_VERSION && errno == 0, 1201);
    CHECK(sysconf(_SC_RAW_SOCKETS) == _POSIX_VERSION && errno == 0, 1202);
    pid_t pid = fork();

    CHECK(pid >= 0, 121);
    if (pid == 0) {
        if (setuid(1000) != 0) {
            _exit(2);
        }
        errno = 0;
        if (sysconf(_SC_IPV6) != _POSIX_VERSION || errno != 0
            || sysconf(_SC_RAW_SOCKETS) != _POSIX_VERSION || errno != 0) {
            _exit(5);
        }
        errno = 0;
        int bad = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);

        if (bad >= 0) {
            (void)close(bad);
            _exit(3);
        }
        _exit(errno == EPERM ? 0 : 4);
    }
    int status = 0;

    CHECK(waitpid(pid, &status, 0) == pid, 122);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, 123);
    return 0;
}

static int test_af_unix_coexistence(void)
{
    int sv[2];
    char buf[8];

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, 130);
    CHECK(write(sv[0], "unix", 4U) == 4, 131);
    memset(buf, 0, sizeof(buf));
    CHECK(read(sv[1], buf, 4U) == 4 && memcmp(buf, "unix", 4U) == 0, 132);
    CHECK(close(sv[0]) == 0 && close(sv[1]) == 0, 133);
    return 0;
}

static int test_slirp_mode(void)
{
    int rc = test_net_if();

    if (rc != 0) {
        return rc;
    }
    /* Ping QEMU SLIRP gateway 10.0.2.2 via raw ICMPv4 or check DNS/IPv6 loopback */
    int r4 = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    struct sockaddr_in dst4;
    uint8_t pkt[16];
    uint8_t rx[128];

    CHECK(r4 >= 0, 140);
    memset(&dst4, 0, sizeof(dst4));
    dst4.sin_family = AF_INET;
    CHECK(inet_pton(AF_INET, "10.0.2.2", &dst4.sin_addr) == 1, 141);
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 8U;
    pkt[4] = 0x53U;
    pkt[5] = 0x4cU;
    pkt[7] = 0x01U;
    memcpy(pkt + 8, "slrp", 4U);
    uint16_t ck = icmp_checksum(pkt, 12U);

    pkt[2] = (uint8_t)(ck >> 8);
    pkt[3] = (uint8_t)ck;
    ssize_t got = -1;

    for (int attempt = 0; attempt < 4; ++attempt) {
        CHECK(sendto(r4, pkt, 12U, 0, (const struct sockaddr *)&dst4, sizeof(dst4)) == 12, 142);
        if (wait_readable(r4, 1000) > 0) {
            got = recvfrom(r4, rx, sizeof(rx), MSG_DONTWAIT, NULL, NULL);
            if (got >= 32) {
                break;
            }
        }
    }
    CHECK(got >= 32, 143);
    size_t ihl = (size_t)(rx[0] & 0x0fU) * 4U;

    CHECK(ihl >= 20U && rx[ihl] == 0U && memcmp(rx + ihl + 8U, "slrp", 4U) == 0, 144);
    CHECK(close(r4) == 0, 145);
    rc = test_af_unix_coexistence();
    if (rc != 0) {
        return rc;
    }
    pid_t pid = fork();

    CHECK(pid >= 0, 146);
    if (pid == 0) {
        if (setuid(1000) != 0) {
            _exit(2);
        }
        errno = 0;
        int bad = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);

        if (bad >= 0) {
            (void)close(bad);
            _exit(3);
        }
        _exit(errno == EPERM ? 0 : 4);
    }
    int status = 0;

    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, 147);
    printf("MICROS_NET_SLIRP_PASS\n");
    return 0;
}

int main(int argc, char **argv)
{
    int rc;

    if (argc > 1 && strcmp(argv[1], "--slirp") == 0) {
        return test_slirp_mode();
    }
    if ((rc = test_net_if()) != 0) {
        return rc;
    }
    if ((rc = test_udp4_and_arp()) != 0) {
        return rc;
    }
    if ((rc = test_tcp4_dhcp_stream_and_refused()) != 0) {
        return rc;
    }
    if ((rc = test_dns_a_and_aaaa()) != 0) {
        return rc;
    }
    if ((rc = test_ipv6_ndp_udp_tcp_loopback()) != 0) {
        return rc;
    }
    if ((rc = test_raw_icmp4_and_icmp6()) != 0) {
        return rc;
    }
    if ((rc = test_af_unix_coexistence()) != 0) {
        return rc;
    }
    printf("MICROS_NET_PROBE_PASS\n");
    return 0;
}
