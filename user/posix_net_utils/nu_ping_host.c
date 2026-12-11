#include "user/posix_net_utils/nu_core.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static uint64_t nu_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000L);
}

int nu_cmd_host(int argc, char **argv)
{
    int family = AF_UNSPEC;
    bool end_opts = false;
    const char *target = NULL;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = true;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "-4") == 0) {
                family = AF_INET;
            } else if (strcmp(a, "-6") == 0) {
                family = AF_INET6;
            } else {
                (void)fprintf(stderr, "host: unknown option '%s'\n", a);
                return 1;
            }
        } else if (target == NULL) {
            target = a;
        } else {
            (void)fprintf(stderr, "host: too many arguments\n");
            return 1;
        }
    }

    if (target == NULL) {
        (void)fprintf(stderr, "usage: host [-4|-6] name\n");
        return 1;
    }

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;

    int gai = getaddrinfo(target, NULL, &hints, &res);
    if (gai != 0 || res == NULL) {
        (void)fprintf(stderr, "host: %s: %s\n", target, gai_strerror(gai));
        return 1;
    }

    char (*seen)[INET6_ADDRSTRLEN] = (char (*)[INET6_ADDRSTRLEN])calloc(16U, INET6_ADDRSTRLEN);
    size_t seen_cnt = 0U;
    size_t printed = 0U;

    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        char ip[INET6_ADDRSTRLEN];
        const char *label = NULL;

        if (ai->ai_family == AF_INET && ai->ai_addrlen >= (socklen_t)sizeof(struct sockaddr_in)) {
            struct sockaddr_in sa4;
            memcpy(&sa4, ai->ai_addr, sizeof(sa4));
            if (inet_ntop(AF_INET, &sa4.sin_addr, ip, sizeof(ip)) == NULL) continue;
            label = "has address";
        } else if (ai->ai_family == AF_INET6 && ai->ai_addrlen >= (socklen_t)sizeof(struct sockaddr_in6)) {
            struct sockaddr_in6 sa6;
            memcpy(&sa6, ai->ai_addr, sizeof(sa6));
            if (inet_ntop(AF_INET6, &sa6.sin6_addr, ip, sizeof(ip)) == NULL) continue;
            label = "has IPv6 address";
        } else {
            continue;
        }

        bool dup = false;
        if (seen != NULL) {
            for (size_t k = 0U; k < seen_cnt; ++k) {
                if (strcmp(seen[k], ip) == 0) {
                    dup = true;
                    break;
                }
            }
        }
        if (dup) continue;
        if (seen != NULL && seen_cnt < 16U) {
            (void)snprintf(seen[seen_cnt++], INET6_ADDRSTRLEN, "%s", ip);
        }
        (void)printf("%s %s %s\n", target, label, ip);
        ++printed;
    }
    free(seen);
    freeaddrinfo(res);
    return printed > 0U ? 0 : 1;
}

static bool nu_same_peer_ip(int af, const struct sockaddr_storage *a, const struct sockaddr_storage *b)
{
    if (af == AF_INET) {
        struct sockaddr_in sa4, sb4;
        memcpy(&sa4, a, sizeof(sa4));
        memcpy(&sb4, b, sizeof(sb4));
        return sa4.sin_family == AF_INET && sb4.sin_family == AF_INET
            && sa4.sin_addr.s_addr == sb4.sin_addr.s_addr;
    }
    if (af == AF_INET6) {
        struct sockaddr_in6 sa6, sb6;
        memcpy(&sa6, a, sizeof(sa6));
        memcpy(&sb6, b, sizeof(sb6));
        return sa6.sin6_family == AF_INET6 && sb6.sin6_family == AF_INET6
            && memcmp(&sa6.sin6_addr, &sb6.sin6_addr, sizeof(sa6.sin6_addr)) == 0;
    }
    return false;
}

int nu_cmd_ping(int argc, char **argv)
{
    int family = AF_UNSPEC;
    bool quiet = false;
    bool end_opts = false;
    uint32_t count = 4U;
    uint32_t timeout_ms = 2000U;
    const char *target = NULL;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = true;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "-4") == 0) {
                family = AF_INET;
            } else if (strcmp(a, "-6") == 0) {
                family = AF_INET6;
            } else if (strcmp(a, "-q") == 0) {
                quiet = true;
            } else if (strcmp(a, "-c") == 0) {
                if (i + 1 >= argc || !nu_parse_u32_range(argv[++i], 1U, 10000U, &count)) {
                    (void)fprintf(stderr, "ping: invalid -c count\n");
                    return 1;
                }
            } else if (strcmp(a, "-W") == 0) {
                if (i + 1 >= argc || !nu_parse_u32_range(argv[++i], 100U, 60000U, &timeout_ms)) {
                    (void)fprintf(stderr, "ping: invalid -W timeout_ms\n");
                    return 1;
                }
            } else {
                (void)fprintf(stderr, "ping: unknown option '%s'\n", a);
                return 1;
            }
        } else if (target == NULL) {
            target = a;
        } else {
            (void)fprintf(stderr, "ping: too many arguments\n");
            return 1;
        }
    }

    if (target == NULL) {
        (void)fprintf(stderr, "usage: ping [-4|-6] [-c count] [-W timeout_ms] host\n");
        return 1;
    }

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;

    int gai = getaddrinfo(target, NULL, &hints, &res);
    if (gai != 0 || res == NULL) {
        (void)fprintf(stderr, "ping: %s: %s\n", target, gai_strerror(gai));
        return 1;
    }

    /* Prefer IPv4 when AF_UNSPEC, else use first matching family. */
    struct addrinfo *chosen = NULL;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET) {
            chosen = ai;
            break;
        }
        if (chosen == NULL && ai->ai_family == AF_INET6) {
            chosen = ai;
        }
    }
    if (chosen == NULL) {
        freeaddrinfo(res);
        (void)fprintf(stderr, "ping: %s: no supported address\n", target);
        return 1;
    }

    int af = chosen->ai_family;
    struct sockaddr_storage dst;
    socklen_t dst_len = chosen->ai_addrlen;
    if (chosen->ai_addr == NULL || dst_len > (socklen_t)sizeof(dst)) {
        freeaddrinfo(res);
        (void)fprintf(stderr, "ping: %s: invalid resolved address\n", target);
        return 1;
    }
    memset(&dst, 0, sizeof(dst));
    memcpy(&dst, chosen->ai_addr, dst_len);

    char dst_str[INET6_ADDRSTRLEN];
    if (af == AF_INET) {
        struct sockaddr_in sa4;
        memcpy(&sa4, &dst, sizeof(sa4));
        (void)inet_ntop(AF_INET, &sa4.sin_addr, dst_str, sizeof(dst_str));
    } else {
        struct sockaddr_in6 sa6;
        memcpy(&sa6, &dst, sizeof(sa6));
        (void)inet_ntop(AF_INET6, &sa6.sin6_addr, dst_str, sizeof(dst_str));
    }
    freeaddrinfo(res);

    int sock = socket(af, SOCK_RAW, af == AF_INET ? IPPROTO_ICMP : IPPROTO_ICMPV6);
    if (sock < 0) {
        (void)fprintf(stderr, "ping: raw socket failed: %s\n", strerror(errno));
        return 1;
    }
    int fl = fcntl(sock, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(sock, F_SETFL, fl | O_NONBLOCK);
    }

    uint16_t id = (uint16_t)((unsigned long)getpid() & 0xffffU);
    if (id == 0U) id = 0x4d55U;

    const uint8_t payload[16] = "micros-ping-v1!!";
    uint8_t tx[32];
    uint8_t *rx = (uint8_t *)malloc(256U);
    if (rx == NULL) {
        (void)close(sock);
        (void)fprintf(stderr, "ping: out of memory\n");
        return 1;
    }
    uint32_t tx_cnt = 0U;
    uint32_t rx_cnt = 0U;

    (void)printf("PING %s (%s): 16 data bytes\n", target, dst_str);
    for (uint32_t seq = 1U; seq <= count; ++seq) {
        size_t pkt_len = (af == AF_INET)
            ? nu_icmp4_build_echo(tx, sizeof(tx), id, (uint16_t)seq, payload, sizeof(payload))
            : nu_icmp6_build_echo(tx, sizeof(tx), id, (uint16_t)seq, payload, sizeof(payload));
        uint64_t t0 = nu_now_ms();
        ssize_t sent = sendto(sock, tx, pkt_len, 0, (const struct sockaddr *)&dst, dst_len);
        if (sent != (ssize_t)pkt_len) {
            (void)fprintf(stderr, "ping: sendto failed: %s\n", strerror(errno));
            continue;
        }
        ++tx_cnt;

        uint64_t deadline = t0 + (uint64_t)timeout_ms;
        bool got_reply = false;
        while (!got_reply) {
            uint64_t now = nu_now_ms();
            if (now >= deadline) {
                break;
            }
            struct pollfd pfd = {.fd = sock, .events = POLLIN, .revents = 0};
            int wait_ms = (int)(deadline - now);
            int pr = poll(&pfd, 1U, wait_ms);
            if (pr <= 0) {
                if (pr < 0 && errno == EINTR) continue;
                break;
            }
            if ((pfd.revents & POLLIN) == 0) {
                break;
            }
            struct sockaddr_storage from;
            socklen_t from_len = (socklen_t)sizeof(from);
            memset(&from, 0, sizeof(from));
            ssize_t got = recvfrom(sock, rx, 256U, 0, (struct sockaddr *)&from, &from_len);
            if (got < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                break;
            }
            if (got == 0 || !nu_same_peer_ip(af, &from, &dst)) {
                continue;
            }
            int ttl = 64;
            size_t ilen = 0U;
            bool match = (af == AF_INET)
                ? nu_icmp4_parse_reply(rx, (size_t)got, id, (uint16_t)seq, &ttl, &ilen)
                : nu_icmp6_parse_reply(rx, (size_t)got, id, (uint16_t)seq, &ilen);
            if (match) {
                uint64_t rtt = nu_now_ms() - t0;
                if (!quiet) {
                    (void)printf("%zu bytes from %s: icmp_seq=%u ttl=%d time=%llu ms\n",
                        ilen, dst_str, (unsigned int)seq, ttl, (unsigned long long)rtt);
                }
                ++rx_cnt;
                got_reply = true;
            }
        }
    }
    free(rx);
    (void)close(sock);

    unsigned int loss = tx_cnt > 0U ? (unsigned int)(((tx_cnt - rx_cnt) * 100U) / tx_cnt) : 100U;
    (void)printf("--- %s ping statistics ---\n%u packets transmitted, %u received, %u%% packet loss\n",
        target, (unsigned int)tx_cnt, (unsigned int)rx_cnt, loss);
    return rx_cnt > 0U ? 0 : 1;
}
