#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_net_core.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

const struct in6_addr in6addr_any = IN6ADDR_ANY_INIT;
const struct in6_addr in6addr_loopback = IN6ADDR_LOOPBACK_INIT;

static char inet_ntoa_buf[INET_ADDRSTRLEN];

uint32_t htonl(uint32_t hostlong)
{
    return micros_posix_bswap32(hostlong);
}

uint16_t htons(uint16_t hostshort)
{
    return micros_posix_bswap16(hostshort);
}

uint32_t ntohl(uint32_t netlong)
{
    return micros_posix_bswap32(netlong);
}

uint16_t ntohs(uint16_t netshort)
{
    return micros_posix_bswap16(netshort);
}

int inet_pton(int af, const char *restrict src, void *restrict dst)
{
    if (af == AF_INET) {
        return micros_posix_inet_pton4(src, (uint8_t *)dst) ? 1 : 0;
    }
    if (af == AF_INET6) {
        return micros_posix_inet_pton6(src, (uint8_t *)dst) ? 1 : 0;
    }
    (void)micros_posix_set_errno(EAFNOSUPPORT);
    return -1;
}

const char *inet_ntop(int af, const void *restrict src, char *restrict dst, socklen_t size)
{
    bool ok = false;

    if (af == AF_INET) {
        ok = micros_posix_inet_ntop4((const uint8_t *)src, dst, (size_t)size);
    } else if (af == AF_INET6) {
        ok = micros_posix_inet_ntop6((const uint8_t *)src, dst, (size_t)size);
    } else {
        (void)micros_posix_set_errno(EAFNOSUPPORT);
        return NULL;
    }
    if (!ok) {
        (void)micros_posix_set_errno(ENOSPC);
        return NULL;
    }
    return dst;
}

in_addr_t inet_addr(const char *cp)
{
    uint8_t octets[4];

    if (!micros_posix_inet_pton4(cp, octets)) {
        return INADDR_NONE;
    }
    in_addr_t out = 0;

    memcpy(&out, octets, 4);
    return out;
}

char *inet_ntoa(struct in_addr in)
{
    uint8_t octets[4];

    memcpy(octets, &in.s_addr, 4);
    if (!micros_posix_inet_ntop4(octets, inet_ntoa_buf, sizeof(inet_ntoa_buf))) {
        inet_ntoa_buf[0] = '\0';
    }
    return inet_ntoa_buf;
}

const char *gai_strerror(int ecode)
{
    return micros_posix_gai_strerror_text(ecode);
}

static bool streq_ci(const char *a, const char *b)
{
    size_t i = 0;

    if (a == NULL || b == NULL) {
        return false;
    }
    while (a[i] != '\0' && b[i] != '\0') {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];

        if (ca >= 'A' && ca <= 'Z') {
            ca = (unsigned char)(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (unsigned char)(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

struct gai_node {
    struct addrinfo ai;
    union {
        struct sockaddr_in sin;
        struct sockaddr_in6 sin6;
    } addr;
    char canon[64];
};

static struct gai_node *gai_alloc_v4(
    uint32_t ipv4_nbo,
    uint16_t port_host,
    int socktype,
    int protocol,
    const char *canon
)
{
    struct gai_node *node = (struct gai_node *)calloc(1, sizeof(*node));

    if (node == NULL) {
        return NULL;
    }
    node->addr.sin.sin_family = AF_INET;
    node->addr.sin.sin_port = htons(port_host);
    node->addr.sin.sin_addr.s_addr = ipv4_nbo;
    node->ai.ai_family = AF_INET;
    node->ai.ai_socktype = socktype;
    node->ai.ai_protocol = protocol;
    node->ai.ai_addrlen = (socklen_t)sizeof(node->addr.sin);
    node->ai.ai_addr = (struct sockaddr *)&node->addr.sin;
    if (canon != NULL) {
        size_t clen = strlen(canon);

        if (clen >= sizeof(node->canon)) {
            clen = sizeof(node->canon) - 1;
        }
        memcpy(node->canon, canon, clen);
        node->canon[clen] = '\0';
        node->ai.ai_canonname = node->canon;
    }
    return node;
}

static struct gai_node *gai_alloc_v6(
    const uint8_t ip6[16],
    uint16_t port_host,
    int socktype,
    int protocol,
    const char *canon
)
{
    struct gai_node *node = (struct gai_node *)calloc(1, sizeof(*node));

    if (node == NULL) {
        return NULL;
    }
    node->addr.sin6.sin6_family = AF_INET6;
    node->addr.sin6.sin6_port = htons(port_host);
    memcpy(node->addr.sin6.sin6_addr.s6_addr, ip6, 16);
    node->ai.ai_family = AF_INET6;
    node->ai.ai_socktype = socktype;
    node->ai.ai_protocol = protocol;
    node->ai.ai_addrlen = (socklen_t)sizeof(node->addr.sin6);
    node->ai.ai_addr = (struct sockaddr *)&node->addr.sin6;
    if (canon != NULL) {
        size_t clen = strlen(canon);

        if (clen >= sizeof(node->canon)) {
            clen = sizeof(node->canon) - 1;
        }
        memcpy(node->canon, canon, clen);
        node->canon[clen] = '\0';
        node->ai.ai_canonname = node->canon;
    }
    return node;
}

static void gai_append(struct addrinfo **head, struct addrinfo **tail, struct gai_node *node)
{
    if (*head == NULL) {
        *head = &node->ai;
    } else {
        (*tail)->ai_next = &node->ai;
    }
    *tail = &node->ai;
}

static size_t dns_encode_qname(const char *host, uint8_t *out, size_t cap)
{
    size_t pos = 0;
    const char *p = host;

    if (host == NULL || host[0] == '\0' || host[0] == '.') {
        return 0;
    }
    while (*p != '\0') {
        const char *dot = p;

        while (*dot != '\0' && *dot != '.') {
            ++dot;
        }
        size_t llen = (size_t)(dot - p);

        if (llen == 0 || llen > 63 || pos + 1 + llen + 1 > cap) {
            return 0;
        }
        out[pos++] = (uint8_t)llen;
        memcpy(out + pos, p, llen);
        pos += llen;
        p = (*dot == '.') ? (dot + 1) : dot;
    }
    out[pos++] = 0;
    return pos;
}

static bool dns_skip_name(const uint8_t *pkt, size_t len, size_t *off)
{
    size_t pos = *off;
    size_t guard = 0;

    while (pos < len && guard++ < 128U) {
        uint8_t b = pkt[pos];

        if (b == 0) {
            *off = pos + 1;
            return true;
        }
        if ((b & 0xc0U) == 0xc0U) {
            if (pos + 2 > len) {
                return false;
            }
            *off = pos + 2;
            return true;
        }
        if ((b & 0xc0U) != 0U || pos + 1 + b > len) {
            return false;
        }
        pos += 1U + b;
    }
    return false;
}

static uint32_t dns_get_nameserver_nbo(void)
{
    int fd = open("/etc/resolv.conf", O_RDONLY);

    if (fd >= 0) {
        char *buf = (char *)malloc(256U);

        if (buf != NULL) {
            ssize_t n = read(fd, buf, 255U);

            if (n > 0) {
                buf[n] = '\0';
                const char *p = buf;

                while (*p != '\0') {
                    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
                        ++p;
                    }
                    if (strncmp(p, "nameserver", 10U) == 0 && (p[10] == ' ' || p[10] == '\t')) {
                        p += 10;
                        while (*p == ' ' || *p == '\t') {
                            ++p;
                        }
                        char ipstr[24];
                        size_t k = 0;

                        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n'
                               && k + 1 < sizeof(ipstr)) {
                            ipstr[k++] = *p++;
                        }
                        ipstr[k] = '\0';
                        uint8_t oct[4];

                        if (micros_posix_inet_pton4(ipstr, oct)) {
                            uint32_t nbo = 0;

                            memcpy(&nbo, oct, 4);
                            free(buf);
                            (void)close(fd);
                            return nbo;
                        }
                    }
                    while (*p != '\0' && *p != '\n') {
                        ++p;
                    }
                }
            }
            free(buf);
        }
        (void)close(fd);
    }
    /* Default QEMU SLIRP / network peer DNS server: 10.0.2.3 */
    return htonl(UINT32_C(0x0a000203));
}

static uint16_t dns_rd16_be(const uint8_t *b)
{
    return (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
}

static int dns_query_type(
    const char *host,
    uint16_t qtype,
    uint16_t port_host,
    int socktype,
    int protocol,
    const char *canon,
    struct addrinfo **head,
    struct addrinfo **tail
)
{
    static uint32_t s_txid = 0x4d49U;
    uint8_t *buf = (uint8_t *)malloc(1024U);

    if (buf == NULL) {
        return EAI_MEMORY;
    }
    uint8_t *qbuf = buf;
    uint8_t *rbuf = buf + 512U;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);

    if (fd < 0) {
        free(buf);
        return EAI_NONAME;
    }
    uint16_t qid = (uint16_t)__atomic_add_fetch(&s_txid, 1U, __ATOMIC_RELAXED);
    memset(qbuf, 0, 12U);
    qbuf[0] = (uint8_t)(qid >> 8);
    qbuf[1] = (uint8_t)qid;
    qbuf[2] = 0x01U; /* RD = 1 */
    qbuf[5] = 0x01U; /* QDCOUNT = 1 */
    size_t qn_len = dns_encode_qname(host, qbuf + 12U, 256U);

    if (qn_len == 0 || 12U + qn_len + 4U > 512U) {
        (void)close(fd);
        free(buf);
        return EAI_NONAME;
    }
    size_t qlen = 12U + qn_len;
    qbuf[qlen++] = (uint8_t)(qtype >> 8);
    qbuf[qlen++] = (uint8_t)qtype;
    qbuf[qlen++] = 0U;
    qbuf[qlen++] = 1U; /* QCLASS = IN */

    struct sockaddr_in ns;
    memset(&ns, 0, sizeof(ns));
    ns.sin_family = AF_INET;
    ns.sin_port = htons(53U);
    ns.sin_addr.s_addr = dns_get_nameserver_nbo();

    ssize_t rlen = -1;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (sendto(fd, qbuf, qlen, 0, (const struct sockaddr *)&ns, (socklen_t)sizeof(ns)) < 0) {
            break;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 500);

        if (pr > 0 && (pfd.revents & POLLIN) != 0) {
            struct sockaddr_in from;
            socklen_t flen = (socklen_t)sizeof(from);

            memset(&from, 0, sizeof(from));
            rlen = recvfrom(fd, rbuf, 512U, MSG_DONTWAIT, (struct sockaddr *)&from, &flen);
            if (rlen >= 12
                && from.sin_family == AF_INET
                && from.sin_addr.s_addr == ns.sin_addr.s_addr
                && from.sin_port == ns.sin_port
                && dns_rd16_be(rbuf) == qid
                && (rbuf[2] & 0x80U) != 0U) {
                break;
            }
            rlen = -1;
        }
    }
    (void)close(fd);
    if (rlen < 12 || (rbuf[3] & 0x0fU) != 0U) {
        free(buf);
        return EAI_NONAME;
    }
    size_t len = (size_t)rlen;
    uint16_t qdcount = dns_rd16_be(rbuf + 4);
    uint16_t ancount = dns_rd16_be(rbuf + 6);
    size_t off = 12U;

    for (uint16_t i = 0; i < qdcount; ++i) {
        if (!dns_skip_name(rbuf, len, &off) || off + 4U > len) {
            free(buf);
            return EAI_NONAME;
        }
        off += 4U;
    }
    int found = 0;

    for (uint16_t i = 0; i < ancount; ++i) {
        if (!dns_skip_name(rbuf, len, &off) || off + 10U > len) {
            break;
        }
        uint16_t rtype = dns_rd16_be(rbuf + off);
        uint16_t rclass = dns_rd16_be(rbuf + off + 2);
        uint16_t rdlen = dns_rd16_be(rbuf + off + 8);
        off += 10U;
        if (off + rdlen > len) {
            break;
        }
        if (rclass == 1U && rtype == 1U && rdlen == 4U && qtype == 1U) {
            uint32_t nbo = 0;

            memcpy(&nbo, rbuf + off, 4U);
            struct gai_node *node = gai_alloc_v4(
                nbo, port_host, socktype, protocol, found == 0 ? canon : NULL
            );

            if (node == NULL) {
                free(buf);
                return EAI_MEMORY;
            }
            gai_append(head, tail, node);
            ++found;
        } else if (rclass == 1U && rtype == 28U && rdlen == 16U && qtype == 28U) {
            struct gai_node *node = gai_alloc_v6(
                rbuf + off, port_host, socktype, protocol, found == 0 ? canon : NULL
            );

            if (node == NULL) {
                free(buf);
                return EAI_MEMORY;
            }
            gai_append(head, tail, node);
            ++found;
        }
        off += rdlen;
    }
    free(buf);
    return found > 0 ? 0 : EAI_NONAME;
}

int getaddrinfo(
    const char *restrict nodename,
    const char *restrict servname,
    const struct addrinfo *restrict hints,
    struct addrinfo **restrict res
)
{
    int flags = hints != NULL ? hints->ai_flags : 0;
    int family = hints != NULL ? hints->ai_family : AF_UNSPEC;
    int socktype = hints != NULL ? hints->ai_socktype : 0;
    int protocol = hints != NULL ? hints->ai_protocol : 0;
    const int allowed_flags = AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST
        | AI_NUMERICSERV | AI_V4MAPPED | AI_ALL | AI_ADDRCONFIG;

    if (res == NULL) {
        return EAI_FAIL;
    }
    *res = NULL;
    if (nodename == NULL && servname == NULL) {
        return EAI_NONAME;
    }
    if ((flags & ~allowed_flags) != 0) {
        return EAI_BADFLAGS;
    }
    if (family != AF_UNSPEC && family != AF_INET && family != AF_INET6) {
        return EAI_FAMILY;
    }
    if (socktype != 0 && socktype != SOCK_STREAM && socktype != SOCK_DGRAM) {
        return EAI_SOCKTYPE;
    }
    if (protocol != 0 && protocol != IPPROTO_TCP && protocol != IPPROTO_UDP) {
        return EAI_SOCKTYPE;
    }
    if ((socktype == SOCK_STREAM && protocol == IPPROTO_UDP)
        || (socktype == SOCK_DGRAM && protocol == IPPROTO_TCP)) {
        return EAI_SOCKTYPE;
    }
    if (socktype == 0) {
        socktype = protocol == IPPROTO_UDP ? SOCK_DGRAM : SOCK_STREAM;
    }
    if (protocol == 0) {
        protocol = socktype == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP;
    }

    uint16_t port_host = 0;

    if (servname != NULL) {
        const char *proto_str = socktype == SOCK_DGRAM ? "udp" : "tcp";

        if (!micros_posix_parse_port_service(
                servname, proto_str, (flags & AI_NUMERICSERV) != 0, &port_host
            )) {
            return EAI_SERVICE;
        }
    }

    struct addrinfo *head = NULL;
    struct addrinfo *tail = NULL;
    bool want_canon = (flags & AI_CANONNAME) != 0;

    if (nodename == NULL) {
        if (family == AF_UNSPEC || family == AF_INET) {
            uint32_t nbo = (flags & AI_PASSIVE) != 0 ? htonl(INADDR_ANY) : htonl(INADDR_LOOPBACK);
            const char *c = want_canon ? ((flags & AI_PASSIVE) != 0 ? "0.0.0.0" : "localhost") : NULL;
            struct gai_node *n = gai_alloc_v4(nbo, port_host, socktype, protocol, c);

            if (n == NULL) {
                return EAI_MEMORY;
            }
            gai_append(&head, &tail, n);
        }
        if (family == AF_INET6) {
            const uint8_t *ip6 = (flags & AI_PASSIVE) != 0
                ? in6addr_any.s6_addr : in6addr_loopback.s6_addr;
            const char *c = want_canon ? ((flags & AI_PASSIVE) != 0 ? "::" : "localhost") : NULL;
            struct gai_node *n = gai_alloc_v6(ip6, port_host, socktype, protocol, c);

            if (n == NULL) {
                freeaddrinfo(head);
                return EAI_MEMORY;
            }
            gai_append(&head, &tail, n);
        }
        *res = head;
        return 0;
    }

    uint8_t oct4[4];
    uint8_t oct6[16];

    if (micros_posix_inet_pton4(nodename, oct4)) {
        if (family == AF_INET || family == AF_UNSPEC) {
            uint32_t nbo = 0;

            memcpy(&nbo, oct4, 4);
            struct gai_node *n = gai_alloc_v4(
                nbo, port_host, socktype, protocol, want_canon ? nodename : NULL
            );

            if (n == NULL) {
                return EAI_MEMORY;
            }
            *res = &n->ai;
            return 0;
        }
        if (family == AF_INET6 && (flags & AI_V4MAPPED) != 0) {
            uint8_t mapped[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0, 0, 0, 0 };

            memcpy(mapped + 12, oct4, 4);
            struct gai_node *n = gai_alloc_v6(
                mapped, port_host, socktype, protocol, want_canon ? nodename : NULL
            );

            if (n == NULL) {
                return EAI_MEMORY;
            }
            *res = &n->ai;
            return 0;
        }
        return EAI_NONAME;
    }
    if (micros_posix_inet_pton6(nodename, oct6)) {
        if (family == AF_INET6 || family == AF_UNSPEC) {
            struct gai_node *n = gai_alloc_v6(
                oct6, port_host, socktype, protocol, want_canon ? nodename : NULL
            );

            if (n == NULL) {
                return EAI_MEMORY;
            }
            *res = &n->ai;
            return 0;
        }
        return EAI_NONAME;
    }
    if ((flags & AI_NUMERICHOST) != 0) {
        return EAI_NONAME;
    }
    if (streq_ci(nodename, "localhost") || streq_ci(nodename, "localhost.")) {
        if (family == AF_UNSPEC || family == AF_INET) {
            struct gai_node *n = gai_alloc_v4(
                htonl(INADDR_LOOPBACK), port_host, socktype, protocol,
                want_canon ? "localhost" : NULL
            );

            if (n == NULL) {
                return EAI_MEMORY;
            }
            gai_append(&head, &tail, n);
        }
        if (family == AF_INET6) {
            struct gai_node *n = gai_alloc_v6(
                in6addr_loopback.s6_addr, port_host, socktype, protocol,
                want_canon ? "localhost" : NULL
            );

            if (n == NULL) {
                freeaddrinfo(head);
                return EAI_MEMORY;
            }
            gai_append(&head, &tail, n);
        }
        *res = head;
        return 0;
    }

    const char *cname = want_canon ? nodename : NULL;

    if (family == AF_UNSPEC || family == AF_INET) {
        int rc = dns_query_type(nodename, 1U, port_host, socktype, protocol, cname, &head, &tail);

        if (rc == EAI_MEMORY) {
            freeaddrinfo(head);
            return EAI_MEMORY;
        }
    }
    if (family == AF_UNSPEC || family == AF_INET6) {
        int rc = dns_query_type(
            nodename, 28U, port_host, socktype, protocol, head == NULL ? cname : NULL, &head, &tail
        );

        if (rc == EAI_MEMORY) {
            freeaddrinfo(head);
            return EAI_MEMORY;
        }
    }
    if (head == NULL) {
        return EAI_NONAME;
    }
    *res = head;
    return 0;
}

void freeaddrinfo(struct addrinfo *ai)
{
    while (ai != NULL) {
        struct addrinfo *next = ai->ai_next;

        free(ai);
        ai = next;
    }
}

int getnameinfo(
    const struct sockaddr *restrict sa, socklen_t salen,
    char *restrict node, socklen_t nodelen,
    char *restrict service, socklen_t servicelen,
    int flags
)
{
    uint16_t port_host = 0;

    if (sa == NULL || (size_t)salen < sizeof(sa_family_t)) {
        return EAI_FAIL;
    }
    if (sa->sa_family == AF_INET) {
        if ((size_t)salen < sizeof(struct sockaddr_in)) {
            return EAI_FAIL;
        }
        struct sockaddr_in sin;

        memcpy(&sin, sa, sizeof(sin));
        port_host = ntohs(sin.sin_port);
        if (node != NULL && nodelen > 0) {
            if ((flags & NI_NUMERICHOST) == 0 && sin.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
                if ((size_t)nodelen < sizeof("localhost")) {
                    return EAI_OVERFLOW;
                }
                memcpy(node, "localhost", sizeof("localhost"));
            } else if ((flags & NI_NAMEREQD) != 0 && (flags & NI_NUMERICHOST) == 0) {
                return EAI_NONAME;
            } else {
                uint8_t oct[4];

                memcpy(oct, &sin.sin_addr.s_addr, 4);
                if (!micros_posix_inet_ntop4(oct, node, (size_t)nodelen)) {
                    return EAI_OVERFLOW;
                }
            }
        }
    } else if (sa->sa_family == AF_INET6) {
        if ((size_t)salen < sizeof(struct sockaddr_in6)) {
            return EAI_FAIL;
        }
        struct sockaddr_in6 sin6;

        memcpy(&sin6, sa, sizeof(sin6));
        port_host = ntohs(sin6.sin6_port);
        if (node != NULL && nodelen > 0) {
            if ((flags & NI_NUMERICHOST) == 0 && IN6_IS_ADDR_LOOPBACK(&sin6.sin6_addr)) {
                if ((size_t)nodelen < sizeof("localhost")) {
                    return EAI_OVERFLOW;
                }
                memcpy(node, "localhost", sizeof("localhost"));
            } else if ((flags & NI_NAMEREQD) != 0 && (flags & NI_NUMERICHOST) == 0) {
                return EAI_NONAME;
            } else {
                if (!micros_posix_inet_ntop6(sin6.sin6_addr.s6_addr, node, (size_t)nodelen)) {
                    return EAI_OVERFLOW;
                }
            }
        }
    } else {
        return EAI_FAMILY;
    }
    if (service != NULL && servicelen > 0) {
        const char *sname = (flags & NI_NUMERICSERV) == 0
            ? micros_posix_service_name_for_port(port_host, (flags & NI_DGRAM) != 0) : NULL;

        if (sname != NULL) {
            size_t slen = strlen(sname) + 1;

            if (slen > (size_t)servicelen) {
                return EAI_OVERFLOW;
            }
            memcpy(service, sname, slen);
        } else {
            char tmp[8];
            size_t n = 0;
            unsigned int v = port_host;

            do {
                tmp[n++] = (char)('0' + (v % 10U));
                v /= 10U;
            } while (v != 0);
            if (n + 1 > (size_t)servicelen) {
                return EAI_OVERFLOW;
            }
            for (size_t i = 0; i < n; ++i) {
                service[i] = tmp[n - 1 - i];
            }
            service[n] = '\0';
        }
    }
    return 0;
}

static char *empty_aliases[] = {NULL};
static struct protoent proto_result;
static struct servent serv_result;
static char proto_name_buf[16];
static char serv_name_buf[16];
static char serv_proto_buf[8];

struct protoent *getprotobyname(const char *name)
{
    int num = micros_posix_proto_num_for_name(name);

    return num < 0 ? NULL : getprotobynumber(num);
}

struct protoent *getprotobynumber(int proto)
{
    const char *name = micros_posix_proto_name_for_num(proto);

    if (name == NULL) {
        return NULL;
    }
    size_t len = strlen(name);

    if (len >= sizeof(proto_name_buf)) {
        len = sizeof(proto_name_buf) - 1;
    }
    memcpy(proto_name_buf, name, len);
    proto_name_buf[len] = '\0';
    proto_result = (struct protoent){
        .p_name = proto_name_buf,
        .p_aliases = empty_aliases,
        .p_proto = proto,
    };
    return &proto_result;
}

struct servent *getservbyname(const char *name, const char *proto)
{
    uint16_t port = 0;

    if (name == NULL || (name[0] >= '0' && name[0] <= '9')
        || !micros_posix_parse_port_service(name, proto, false, &port)) {
        return NULL;
    }
    size_t nlen = strlen(name);

    if (nlen >= sizeof(serv_name_buf)) {
        nlen = sizeof(serv_name_buf) - 1;
    }
    memcpy(serv_name_buf, name, nlen);
    serv_name_buf[nlen] = '\0';
    const char *p = proto != NULL ? proto : "tcp";
    size_t plen = strlen(p);

    if (plen >= sizeof(serv_proto_buf)) {
        plen = sizeof(serv_proto_buf) - 1;
    }
    memcpy(serv_proto_buf, p, plen);
    serv_proto_buf[plen] = '\0';
    serv_result = (struct servent){
        .s_name = serv_name_buf,
        .s_aliases = empty_aliases,
        .s_port = (int)htons(port),
        .s_proto = serv_proto_buf,
    };
    return &serv_result;
}

struct servent *getservbyport(int port, const char *proto)
{
    if (proto != NULL && !streq_ci(proto, "tcp") && !streq_ci(proto, "udp")) {
        return NULL;
    }
    bool dgram = proto != NULL && streq_ci(proto, "udp");
    const char *name = micros_posix_service_name_for_port(ntohs((uint16_t)port), dgram);

    if (name == NULL) {
        return NULL;
    }
    return getservbyname(name, dgram ? "udp" : "tcp");
}

static size_t ndb_host_idx;
static size_t ndb_net_idx;
static size_t ndb_proto_idx;
static size_t ndb_serv_idx;

void sethostent(int stayopen)
{
    (void)stayopen;
    ndb_host_idx = 0;
}

void endhostent(void)
{
    ndb_host_idx = 0;
}

struct hostent *gethostent(void)
{
    static char hname[] = "localhost";
    static uint32_t haddr;
    static char *haddr_list[2];
    static struct hostent hres;

    if (ndb_host_idx != 0) {
        return NULL;
    }
    ++ndb_host_idx;
    haddr = htonl(INADDR_LOOPBACK);
    haddr_list[0] = (char *)&haddr;
    haddr_list[1] = NULL;
    hres = (struct hostent){
        .h_name = hname,
        .h_aliases = empty_aliases,
        .h_addrtype = AF_INET,
        .h_length = (int)sizeof(haddr),
        .h_addr_list = haddr_list,
    };
    return &hres;
}

void setnetent(int stayopen)
{
    (void)stayopen;
    ndb_net_idx = 0;
}

void endnetent(void)
{
    ndb_net_idx = 0;
}

static struct netent *ndb_loopback_net(void)
{
    static char nname[] = "loopback";
    static struct netent nres = {
        .n_name = nname,
        .n_aliases = empty_aliases,
        .n_addrtype = AF_INET,
        .n_net = UINT32_C(0x7f000000),
    };

    return &nres;
}

struct netent *getnetent(void)
{
    if (ndb_net_idx != 0) {
        return NULL;
    }
    ++ndb_net_idx;
    return ndb_loopback_net();
}

struct netent *getnetbyname(const char *name)
{
    if (streq_ci(name, "loopback")) {
        return ndb_loopback_net();
    }
    return NULL;
}

struct netent *getnetbyaddr(uint32_t net, int type)
{
    if (type == AF_INET && (net == UINT32_C(0x7f000000) || net == UINT32_C(127))) {
        return ndb_loopback_net();
    }
    return NULL;
}

void setprotoent(int stayopen)
{
    (void)stayopen;
    ndb_proto_idx = 0;
}

void endprotoent(void)
{
    ndb_proto_idx = 0;
}

struct protoent *getprotoent(void)
{
    const char *name = NULL;
    int proto = 0;

    if (!micros_posix_proto_entry_at(ndb_proto_idx, &name, &proto)) {
        return NULL;
    }
    ++ndb_proto_idx;
    return getprotobynumber(proto);
}

void setservent(int stayopen)
{
    (void)stayopen;
    ndb_serv_idx = 0;
}

void endservent(void)
{
    ndb_serv_idx = 0;
}

struct servent *getservent(void)
{
    const char *name = NULL;
    uint16_t port = 0;
    const char *proto = NULL;

    if (!micros_posix_service_entry_at(ndb_serv_idx, &name, &port, &proto)) {
        return NULL;
    }
    ++ndb_serv_idx;
    return getservbyname(name, proto);
}
