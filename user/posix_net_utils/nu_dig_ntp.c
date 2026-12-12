#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_net_utils/nu_core.h"

#include <arpa/inet.h>
#include <ctype.h>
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

const char *nu_resolv_conf_path = "/etc/resolv.conf";
int (*nu_clock_gettime_fn)(clockid_t clk_id, struct timespec *tp) = clock_gettime;
int (*nu_clock_settime_fn)(clockid_t clk_id, const struct timespec *tp) = clock_settime;

/* ==================== Shared Big-Endian Helpers ==================== */

static uint16_t rd16_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr16_be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xffU);
}

static void wr32_be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xffU);
    p[2] = (uint8_t)((v >> 8) & 0xffU);
    p[3] = (uint8_t)(v & 0xffU);
}

static bool nu_ci_eq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* ==================== RFC 1035 DNS Codec & /bin/dig ==================== */

uint16_t nu_dns_type_from_str(const char *s)
{
    if (s == NULL) return 0U;
    if (nu_ci_eq(s, "A")) return NU_DNS_TYPE_A;
    if (nu_ci_eq(s, "NS")) return NU_DNS_TYPE_NS;
    if (nu_ci_eq(s, "CNAME")) return NU_DNS_TYPE_CNAME;
    if (nu_ci_eq(s, "PTR")) return NU_DNS_TYPE_PTR;
    if (nu_ci_eq(s, "MX")) return NU_DNS_TYPE_MX;
    if (nu_ci_eq(s, "TXT")) return NU_DNS_TYPE_TXT;
    if (nu_ci_eq(s, "AAAA")) return NU_DNS_TYPE_AAAA;
    if (nu_ci_eq(s, "ANY")) return NU_DNS_TYPE_ANY;
    return 0U;
}

const char *nu_dns_type_name(uint16_t qtype)
{
    switch (qtype) {
    case NU_DNS_TYPE_A: return "A";
    case NU_DNS_TYPE_NS: return "NS";
    case NU_DNS_TYPE_CNAME: return "CNAME";
    case NU_DNS_TYPE_PTR: return "PTR";
    case NU_DNS_TYPE_MX: return "MX";
    case NU_DNS_TYPE_TXT: return "TXT";
    case NU_DNS_TYPE_AAAA: return "AAAA";
    case NU_DNS_TYPE_ANY: return "ANY";
    default: return "TYPE?";
    }
}

static const char *dns_rcode_name(uint8_t rcode)
{
    switch (rcode) {
    case 0: return "NOERROR";
    case 1: return "FORMERR";
    case 2: return "SERVFAIL";
    case 3: return "NXDOMAIN";
    case 4: return "NOTIMP";
    case 5: return "REFUSED";
    default: return "RCODE?";
    }
}

bool nu_dns_reverse_ipv4(const char *ipv4_str, char *out, size_t out_cap)
{
    struct in_addr ia;

    if (ipv4_str == NULL || out == NULL || out_cap < 32U) return false;
    if (inet_pton(AF_INET, ipv4_str, &ia) != 1) return false;
    uint8_t b[4];

    memcpy(b, &ia, 4U);
    int n = snprintf(
        out, out_cap, "%u.%u.%u.%u.in-addr.arpa",
        (unsigned)b[3], (unsigned)b[2], (unsigned)b[1], (unsigned)b[0]
    );

    return n > 0 && (size_t)n < out_cap;
}

size_t nu_dns_build_query(
    uint8_t *buf,
    size_t cap,
    uint16_t id,
    const char *qname,
    uint16_t qtype
)
{
    if (buf == NULL || cap < 18U || qname == NULL || qname[0] == '\0' || qtype == 0U) return 0U;
    memset(buf, 0, 12U);
    wr16_be(buf + 0, id);
    wr16_be(buf + 2, 0x0100U); /* Standard query, RD=1 */
    wr16_be(buf + 4, 1U);      /* QDCOUNT=1 */

    size_t pos = 12U;
    const char *p = qname;

    if (strcmp(qname, ".") == 0) {
        if (pos + 5U > cap) return 0U;
        buf[pos++] = 0U;
    } else {
        size_t total_wire = 0U;

        while (*p != '\0') {
            const char *dot = strchr(p, '.');
            size_t llen = dot != NULL ? (size_t)(dot - p) : strlen(p);

            if (llen == 0U || llen > 63U) return 0U;
            if (total_wire + 1U + llen + 1U > 255U || pos + 1U + llen + 5U > cap) return 0U;
            buf[pos++] = (uint8_t)llen;
            memcpy(buf + pos, p, llen);
            pos += llen;
            total_wire += 1U + llen;
            if (dot == NULL) break;
            p = dot + 1;
            if (*p == '\0') break; /* Optional trailing dot */
        }
        buf[pos++] = 0U;
    }
    if (pos + 4U > cap) return 0U;
    wr16_be(buf + pos, qtype);
    wr16_be(buf + pos + 2U, 1U); /* IN */
    return pos + 4U;
}

bool nu_dns_decode_name(
    const uint8_t *pkt,
    size_t pkt_len,
    size_t offset,
    size_t *next_off_out,
    char *out,
    size_t out_cap
)
{
    if (pkt == NULL || offset >= pkt_len || out == NULL || out_cap < 2U) return false;
    size_t cur = offset;
    size_t out_pos = 0U;
    size_t hops = 0U;
    bool jumped = false;
    size_t saved_next = offset;

    for (;;) {
        if (cur >= pkt_len) return false;
        uint8_t len = pkt[cur];

        if (len == 0U) {
            if (!jumped) saved_next = cur + 1U;
            break;
        }
        if ((len & 0xc0U) == 0xc0U) {
            if (cur + 1U >= pkt_len) return false;
            uint16_t ptr = (uint16_t)(((uint16_t)(len & 0x3fU) << 8) | pkt[cur + 1U]);

            if ((size_t)ptr >= pkt_len || ++hops > 16U) return false;
            if (!jumped) {
                saved_next = cur + 2U;
                jumped = true;
            }
            cur = (size_t)ptr;
            continue;
        }
        if ((len & 0xc0U) != 0U) return false; /* Reserved label bits */
        if (cur + 1U + (size_t)len > pkt_len) return false;
        if (out_pos > 0U) {
            if (out_pos + 1U >= out_cap) return false;
            out[out_pos++] = '.';
        }
        if (out_pos + (size_t)len >= out_cap) return false;
        for (size_t i = 0U; i < (size_t)len; ++i) {
            unsigned char ch = pkt[cur + 1U + i];

            out[out_pos++] = (ch >= 0x20U && ch <= 0x7eU) ? (char)ch : '?';
        }
        cur += 1U + (size_t)len;
    }
    if (out_pos == 0U) {
        out[0] = '.';
        out[1] = '\0';
    } else {
        out[out_pos] = '\0';
    }
    if (next_off_out != NULL) *next_off_out = saved_next;
    return true;
}

bool nu_dns_parse_response(
    const uint8_t *pkt,
    size_t pkt_len,
    uint16_t expect_id,
    struct nu_dns_resp *out
)
{
    if (pkt == NULL || pkt_len < 12U || out == NULL) return false;
    memset(out, 0, sizeof(*out));
    uint16_t id = rd16_be(pkt + 0);
    uint16_t flags = rd16_be(pkt + 2);

    if (id != expect_id || (flags & 0x8000U) == 0U) return false;
    out->id = id;
    out->rcode = (uint8_t)(flags & 0x000fU);
    out->truncated = (flags & 0x0200U) != 0U;
    out->qdcount = rd16_be(pkt + 4);
    out->ancount = rd16_be(pkt + 6);

    size_t off = 12U;
    char *tmp = (char *)malloc(256U);

    if (tmp == NULL) return false;
    for (uint16_t q = 0U; q < out->qdcount; ++q) {
        if (!nu_dns_decode_name(pkt, pkt_len, off, &off, tmp, 256U) || off + 4U > pkt_len) {
            free(tmp);
            return false;
        }
        off += 4U;
    }

    for (uint16_t a = 0U; a < out->ancount; ++a) {
        size_t next_off = 0U;

        if (!nu_dns_decode_name(pkt, pkt_len, off, &next_off, tmp, 256U)) {
            free(tmp);
            return false;
        }
        off = next_off;
        if (off + 10U > pkt_len) {
            free(tmp);
            return false;
        }
        uint16_t rtype = rd16_be(pkt + off);
        uint16_t rclass = rd16_be(pkt + off + 2U);
        uint32_t ttl = rd32_be(pkt + off + 4U);
        uint16_t rdlen = rd16_be(pkt + off + 8U);

        off += 10U;
        if (off + (size_t)rdlen > pkt_len) {
            free(tmp);
            return false;
        }
        if (out->record_count < NU_DNS_MAX_RECORDS) {
            struct nu_dns_record *rec = &out->records[out->record_count++];

            memset(rec, 0, sizeof(*rec));
            (void)snprintf(rec->name, sizeof(rec->name), "%s", tmp);
            rec->type = rtype;
            rec->rclass = rclass;
            rec->ttl = ttl;
            if (rtype == NU_DNS_TYPE_A && rdlen == 4U) {
                (void)inet_ntop(AF_INET, pkt + off, rec->rdata, sizeof(rec->rdata));
            } else if (rtype == NU_DNS_TYPE_AAAA && rdlen == 16U) {
                (void)inet_ntop(AF_INET6, pkt + off, rec->rdata, sizeof(rec->rdata));
            } else if (
                rtype == NU_DNS_TYPE_CNAME
                || rtype == NU_DNS_TYPE_NS
                || rtype == NU_DNS_TYPE_PTR
            ) {
                size_t rdata_end = 0U;

                if (rdlen == 0U
                    || !nu_dns_decode_name(pkt, pkt_len, off, &rdata_end, rec->rdata, sizeof(rec->rdata))
                    || rdata_end != off + (size_t)rdlen) {
                    free(tmp);
                    return false;
                }
            } else if (rtype == NU_DNS_TYPE_MX && rdlen >= 3U) {
                uint16_t pref = rd16_be(pkt + off);
                size_t rdata_end = 0U;
                char *exch = (char *)malloc(256U);

                if (exch == NULL) {
                    free(tmp);
                    return false;
                }
                bool ok = nu_dns_decode_name(pkt, pkt_len, off + 2U, &rdata_end, exch, 256U)
                    && rdata_end == off + (size_t)rdlen;

                if (ok) {
                    (void)snprintf(rec->rdata, sizeof(rec->rdata), "%u %s", (unsigned)pref, exch);
                }
                free(exch);
                if (!ok) {
                    free(tmp);
                    return false;
                }
            } else if (rtype == NU_DNS_TYPE_TXT) {
                size_t p = 0U;
                size_t wp = 0U;

                while (p < (size_t)rdlen && wp + 4U < sizeof(rec->rdata)) {
                    uint8_t slen = pkt[off + p++];

                    if (p + (size_t)slen > (size_t)rdlen) {
                        free(tmp);
                        return false;
                    }
                    if (wp > 0U && wp + 2U < sizeof(rec->rdata)) rec->rdata[wp++] = ' ';
                    if (wp + 2U < sizeof(rec->rdata)) rec->rdata[wp++] = '"';
                    for (size_t k = 0U; k < (size_t)slen && wp + 2U < sizeof(rec->rdata); ++k) {
                        unsigned char ch = pkt[off + p + k];

                        rec->rdata[wp++] = (ch >= 0x20U && ch <= 0x7eU) ? (char)ch : '?';
                    }
                    if (wp + 1U < sizeof(rec->rdata)) rec->rdata[wp++] = '"';
                    p += (size_t)slen;
                }
                rec->rdata[wp] = '\0';
            } else {
                (void)snprintf(rec->rdata, sizeof(rec->rdata), "\\# %u", (unsigned)rdlen);
            }
        }
        off += (size_t)rdlen;
    }
    free(tmp);
    return true;
}

static bool read_default_nameserver(char *out, size_t out_cap)
{
    const char *path = (nu_resolv_conf_path != NULL && nu_resolv_conf_path[0] != '\0')
        ? nu_resolv_conf_path : "/etc/resolv.conf";
    int fd = open(path, O_RDONLY);

    if (fd < 0) return false;
    char *buf = (char *)malloc(1024U);

    if (buf == NULL) {
        (void)close(fd);
        return false;
    }
    ssize_t n;

    do {
        n = read(fd, buf, 1023U);
    } while (n < 0 && errno == EINTR);

    (void)close(fd);
    if (n <= 0) {
        free(buf);
        return false;
    }
    buf[n] = '\0';
    bool found = false;
    char *p = buf;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) *nl = '\0';
        while (*p == ' ' || *p == '\t') ++p;
        if (strncmp(p, "nameserver", 10U) == 0 && (p[10] == ' ' || p[10] == '\t')) {
            p += 10;
            while (*p == ' ' || *p == '\t') ++p;
            size_t len = 0U;

            while (p[len] != '\0' && p[len] != ' ' && p[len] != '\t' && p[len] != '\r' && p[len] != '#') {
                ++len;
            }
            if (len > 0U && len < out_cap) {
                memcpy(out, p, len);
                out[len] = '\0';
                found = true;
                break;
            }
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    free(buf);
    return found;
}

static bool send_all_fd(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);

        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += (size_t)n;
    }
    return true;
}

static bool recv_exact_timeout(int fd, uint8_t *buf, size_t len, int timeout_ms)
{
    size_t off = 0U;

    while (off < len) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int pr = poll(&pfd, 1, timeout_ms);

        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) return false;
        ssize_t n = recv(fd, buf + off, len - off, 0);

        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += (size_t)n;
    }
    return true;
}

static ssize_t dns_exchange_udp(
    const struct sockaddr *sa,
    socklen_t salen,
    const uint8_t *query,
    size_t qlen,
    uint8_t *resp,
    size_t resp_cap,
    int timeout_ms
)
{
    int fd = socket(sa->sa_family, SOCK_DGRAM, 0);

    if (fd < 0) return -1;
    if (connect(fd, sa, salen) != 0) {
        (void)close(fd);
        return -1;
    }
    ssize_t sn;

    do {
        sn = send(fd, query, qlen, 0);
    } while (sn < 0 && errno == EINTR);
    if (sn != (ssize_t)qlen) {
        (void)close(fd);
        return -1;
    }
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    int pr;

    do {
        pr = poll(&pfd, 1, timeout_ms);
    } while (pr < 0 && errno == EINTR);
    if (pr <= 0) {
        (void)close(fd);
        return -1;
    }
    ssize_t n;

    do {
        n = recv(fd, resp, resp_cap, 0);
    } while (n < 0 && errno == EINTR);
    (void)close(fd);
    return n;
}

static ssize_t dns_exchange_tcp(
    const struct sockaddr *sa,
    socklen_t salen,
    const uint8_t *query,
    size_t qlen,
    uint8_t *resp,
    size_t resp_cap,
    int timeout_ms
)
{
    int fd = socket(sa->sa_family, SOCK_STREAM, 0);

    if (fd < 0) return -1;
    if (connect(fd, sa, salen) != 0) {
        (void)close(fd);
        return -1;
    }
    uint8_t len_hdr[2];

    wr16_be(len_hdr, (uint16_t)qlen);
    if (!send_all_fd(fd, len_hdr, 2U) || !send_all_fd(fd, query, qlen)) {
        (void)close(fd);
        return -1;
    }
    if (!recv_exact_timeout(fd, len_hdr, 2U, timeout_ms)) {
        (void)close(fd);
        return -1;
    }
    uint16_t rlen = rd16_be(len_hdr);

    if (rlen < 12U || (size_t)rlen > resp_cap) {
        (void)close(fd);
        return -1;
    }
    if (!recv_exact_timeout(fd, resp, (size_t)rlen, timeout_ms)) {
        (void)close(fd);
        return -1;
    }
    (void)close(fd);
    return (ssize_t)rlen;
}

static bool resolve_server_sockaddr(
    const char *server,
    uint16_t port,
    int family_hint,
    struct sockaddr_storage *ss_out,
    socklen_t *salen_out
)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    char port_s[16];

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family_hint;
    hints.ai_socktype = SOCK_DGRAM;
    (void)snprintf(port_s, sizeof(port_s), "%u", (unsigned)port);
    if (getaddrinfo(server, port_s, &hints, &res) != 0 || res == NULL) {
        return false;
    }
    memset(ss_out, 0, sizeof(*ss_out));
    memcpy(ss_out, res->ai_addr, res->ai_addrlen);
    *salen_out = res->ai_addrlen;
    freeaddrinfo(res);
    return true;
}

int nu_cmd_dig(int argc, char **argv)
{
    const char *server = NULL;
    const char *qname = NULL;
    const char *rev_ip = NULL;
    uint16_t qtype = 0U;
    uint32_t port = 53U;
    bool short_mode = false;
    bool use_tcp = false;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (a[0] == '@' && a[1] != '\0') {
            server = a + 1;
        } else if (strcmp(a, "+short") == 0) {
            short_mode = true;
        } else if (strcmp(a, "+tcp") == 0) {
            use_tcp = true;
        } else if (strcmp(a, "-p") == 0 && i + 1 < argc) {
            if (!nu_parse_u32_range(argv[++i], 1U, 65535U, &port)) {
                (void)fprintf(stderr, "dig: invalid port\n");
                return 2;
            }
        } else if (strcmp(a, "-t") == 0 && i + 1 < argc) {
            qtype = nu_dns_type_from_str(argv[++i]);
            if (qtype == 0U) {
                (void)fprintf(stderr, "dig: unsupported record type\n");
                return 2;
            }
        } else if (strcmp(a, "-x") == 0 && i + 1 < argc) {
            rev_ip = argv[++i];
        } else if (a[0] == '-' || a[0] == '+') {
            (void)fprintf(stderr, "usage: dig [@server] [-p port] [-t type] [-x ipv4] [+short] [+tcp] [name] [type]\n");
            return 2;
        } else if (qname == NULL && rev_ip == NULL) {
            uint16_t maybe_t = nu_dns_type_from_str(a);

            if (maybe_t != 0U && qtype == 0U && i + 1 < argc) {
                qtype = maybe_t;
            } else {
                qname = a;
            }
        } else if (qtype == 0U) {
            qtype = nu_dns_type_from_str(a);
            if (qtype == 0U) {
                (void)fprintf(stderr, "dig: unsupported record type '%s'\n", a);
                return 2;
            }
        } else {
            (void)fprintf(stderr, "dig: unexpected argument '%s'\n", a);
            return 2;
        }
    }

    char rev_buf[64];

    if (rev_ip != NULL) {
        if (!nu_dns_reverse_ipv4(rev_ip, rev_buf, sizeof(rev_buf))) {
            (void)fprintf(stderr, "dig: invalid IPv4 address '%s'\n", rev_ip);
            return 2;
        }
        qname = rev_buf;
        if (qtype == 0U) qtype = NU_DNS_TYPE_PTR;
    }
    if (qname == NULL) {
        qname = ".";
        if (qtype == 0U) qtype = NU_DNS_TYPE_NS;
    }
    if (qtype == 0U) qtype = NU_DNS_TYPE_A;

    char srv_buf[128];

    if (server == NULL) {
        if (!read_default_nameserver(srv_buf, sizeof(srv_buf))) {
            (void)snprintf(srv_buf, sizeof(srv_buf), "127.0.0.1");
        }
        server = srv_buf;
    }

    struct sockaddr_storage ss;
    socklen_t salen = 0;

    if (!resolve_server_sockaddr(server, (uint16_t)port, AF_UNSPEC, &ss, &salen)) {
        (void)fprintf(stderr, "dig: cannot resolve server '%s'\n", server);
        return 9;
    }

    uint8_t *query = (uint8_t *)malloc(512U);
    uint8_t *resp = (uint8_t *)malloc(4096U);
    struct nu_dns_resp *parsed = (struct nu_dns_resp *)calloc(1U, sizeof(*parsed));

    if (query == NULL || resp == NULL || parsed == NULL) {
        free(query);
        free(resp);
        free(parsed);
        return 1;
    }
    uint16_t qid = (uint16_t)((unsigned)getpid() ^ 0x5a3cU);
    size_t qlen = nu_dns_build_query(query, 512U, qid, qname, qtype);

    if (qlen == 0U) {
        (void)fprintf(stderr, "dig: invalid domain name '%s'\n", qname);
        free(query);
        free(resp);
        free(parsed);
        return 2;
    }

    ssize_t rlen = use_tcp
        ? dns_exchange_tcp((const struct sockaddr *)&ss, salen, query, qlen, resp, 4096U, 4000)
        : dns_exchange_udp((const struct sockaddr *)&ss, salen, query, qlen, resp, 4096U, 4000);

    /* Retry over TCP automatically if UDP response header indicates TC=1 (even if truncated mid-RR). */
    if (
        !use_tcp && rlen >= 12
        && rd16_be(resp) == qid
        && (rd16_be(resp + 2U) & 0x8200U) == 0x8200U
    ) {
        rlen = dns_exchange_tcp(
            (const struct sockaddr *)&ss, salen, query, qlen, resp, 4096U, 4000
        );
    }
    if (rlen < 12 || !nu_dns_parse_response(resp, (size_t)rlen, qid, parsed)) {
        (void)fprintf(stderr, "dig: query to %s:%u failed\n", server, (unsigned)port);
        free(query);
        free(resp);
        free(parsed);
        return 9;
    }

    if (short_mode) {
        for (uint16_t i = 0U; i < parsed->record_count; ++i) {
            (void)printf("%s\n", parsed->records[i].rdata);
        }
    } else {
        (void)printf(
            ";; ->>HEADER<<- opcode: QUERY, status: %s, id: %u\n",
            dns_rcode_name(parsed->rcode), (unsigned)parsed->id
        );
        (void)printf(
            ";; QUERY: %u, ANSWER: %u\n",
            (unsigned)parsed->qdcount, (unsigned)parsed->ancount
        );
        (void)printf(";; QUESTION SECTION:\n;%s.\t\tIN\t%s\n", qname, nu_dns_type_name(qtype));
        if (parsed->record_count > 0U) {
            (void)printf("\n;; ANSWER SECTION:\n");
            for (uint16_t i = 0U; i < parsed->record_count; ++i) {
                const struct nu_dns_record *r = &parsed->records[i];

                (void)printf(
                    "%s.\t%u\tIN\t%s\t%s\n",
                    r->name, (unsigned)r->ttl, nu_dns_type_name(r->type), r->rdata
                );
            }
        }
        (void)printf("\n;; SERVER: %s#%u\n", server, (unsigned)port);
    }
    (void)fflush(stdout);

    int rc = (parsed->rcode == 0U) ? 0 : 1;

    free(query);
    free(resp);
    free(parsed);
    return rc;
}

/* ==================== RFC 5905 SNTP v4 & /bin/ntpdate ==================== */

#define NU_NTP_EPOCH_OFFSET UINT64_C(2208988800)

static void timespec_to_ntp64(const struct timespec *ts, uint32_t *sec_out, uint32_t *frac_out)
{
    uint64_t sec = (ts->tv_sec >= 0 ? (uint64_t)ts->tv_sec : 0ULL) + NU_NTP_EPOCH_OFFSET;
    uint64_t nsec = ts->tv_nsec >= 0 ? (uint64_t)ts->tv_nsec : 0ULL;
    uint64_t frac = (nsec << 32) / UINT64_C(1000000000);

    *sec_out = (uint32_t)(sec & 0xffffffffULL);
    *frac_out = (uint32_t)(frac & 0xffffffffULL);
}

static bool ntp64_to_unix_usec_checked(uint32_t ntp_sec, uint32_t ntp_frac, int64_t *out_usec)
{
    int64_t unix_sec;

    if (ntp_sec == 0U) {
        return false;
    }
    if ((ntp_sec & UINT32_C(0x80000000)) != 0U) {
        /* NTP Era 0 (1968..2036): require >= Unix epoch 1970-01-01. */
        if (ntp_sec < (uint32_t)NU_NTP_EPOCH_OFFSET) {
            return false;
        }
        unix_sec = (int64_t)((uint64_t)ntp_sec - NU_NTP_EPOCH_OFFSET);
    } else {
        /* RFC 4330 / 5905 MSB=0 pivot -> NTP Era 1 (2036..2104). */
        unix_sec = (int64_t)((uint64_t)ntp_sec + (UINT64_C(0x100000000) - NU_NTP_EPOCH_OFFSET));
    }
    int64_t usec = (int64_t)(((uint64_t)ntp_frac * UINT64_C(1000000)) >> 32);

    *out_usec = unix_sec * INT64_C(1000000) + usec;
    return true;
}

static int64_t timespec_to_unix_usec(const struct timespec *ts)
{
    return (int64_t)ts->tv_sec * INT64_C(1000000) + (int64_t)(ts->tv_nsec / 1000L);
}

bool nu_ntp_build_request(uint8_t pkt[48], const struct timespec *t1)
{
    if (pkt == NULL || t1 == NULL) return false;
    memset(pkt, 0, 48U);
    pkt[0] = (0U << 6) | (4U << 3) | 3U; /* LI=0, VN=4, Mode=3 (client) */
    uint32_t sec = 0U, frac = 0U;

    timespec_to_ntp64(t1, &sec, &frac);
    wr32_be(pkt + 40U, sec);
    wr32_be(pkt + 44U, frac);
    return true;
}

bool nu_ntp_parse_reply(
    const uint8_t *pkt,
    size_t len,
    const uint8_t expect_orig[8],
    struct nu_ntp_reply *out
)
{
    if (pkt == NULL || len < 48U || expect_orig == NULL || out == NULL) return false;
    uint8_t li = (uint8_t)((pkt[0] >> 6) & 0x03U);
    uint8_t vn = (uint8_t)((pkt[0] >> 3) & 0x07U);
    uint8_t mode = (uint8_t)(pkt[0] & 0x07U);
    uint8_t stratum = pkt[1];

    if (li == 3U || (vn != 3U && vn != 4U) || mode != 4U || stratum == 0U || stratum > 15U) {
        return false;
    }
    if (memcmp(pkt + 24U, expect_orig, 8U) != 0) {
        return false;
    }
    uint32_t t2_sec = rd32_be(pkt + 32U);
    uint32_t t2_frac = rd32_be(pkt + 36U);
    uint32_t t3_sec = rd32_be(pkt + 40U);
    uint32_t t3_frac = rd32_be(pkt + 44U);
    int64_t t3_us = 0;
    int64_t t2_us = 0;

    if (!ntp64_to_unix_usec_checked(t3_sec, t3_frac, &t3_us)) {
        return false;
    }
    if (t2_sec == 0U && t2_frac == 0U) {
        t2_us = t3_us;
    } else if (!ntp64_to_unix_usec_checked(t2_sec, t2_frac, &t2_us)) {
        return false;
    }
    out->li = li;
    out->version = vn;
    out->stratum = stratum;
    out->recv_unix_usec = t2_us;
    out->xmit_unix_usec = t3_us;
    return true;
}

void nu_ntp_compute_offset(
    int64_t t1_usec,
    int64_t t2_usec,
    int64_t t3_usec,
    int64_t t4_usec,
    int64_t *offset_usec_out,
    int64_t *delay_usec_out
)
{
    int64_t a = t2_usec - t1_usec;
    int64_t b = t3_usec - t4_usec;
    int64_t offset = (a / 2) + (b / 2) + ((a % 2 + b % 2) / 2);
    int64_t delay = (t4_usec - t1_usec) - (t3_usec - t2_usec);

    if (delay < 0) delay = 0;
    if (offset_usec_out != NULL) *offset_usec_out = offset;
    if (delay_usec_out != NULL) *delay_usec_out = delay;
}

int nu_cmd_ntpdate(int argc, char **argv)
{
    bool query_only = false;
    uint32_t port = 123U;
    uint32_t timeout_sec = 4U;
    int family = AF_UNSPEC;
    const char *server = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-q") == 0) {
            query_only = true;
        } else if (strcmp(argv[i], "-4") == 0) {
            family = AF_INET;
        } else if (strcmp(argv[i], "-6") == 0) {
            family = AF_INET6;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            if (!nu_parse_u32_range(argv[++i], 1U, 65535U, &port)) {
                (void)fprintf(stderr, "ntpdate: invalid port\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            if (!nu_parse_u32_range(argv[++i], 1U, 60U, &timeout_sec)) {
                (void)fprintf(stderr, "ntpdate: invalid timeout\n");
                return 2;
            }
        } else if (argv[i][0] != '-' && server == NULL) {
            server = argv[i];
        } else {
            (void)fprintf(stderr, "usage: ntpdate [-q] [-4 | -6] [-p port] [-t sec] <server>\n");
            return 2;
        }
    }
    if (server == NULL) {
        (void)fprintf(stderr, "usage: ntpdate [-q] [-4 | -6] [-p port] [-t sec] <server>\n");
        return 2;
    }

    struct sockaddr_storage ss;
    socklen_t salen = 0;

    if (!resolve_server_sockaddr(server, (uint16_t)port, family, &ss, &salen)) {
        (void)fprintf(stderr, "ntpdate: cannot resolve '%s'\n", server);
        return 1;
    }

    uint8_t req[48];
    uint8_t rep[64];
    struct timespec t1 = {0, 0};
    struct timespec t4 = {0, 0};

    if (nu_clock_gettime_fn(CLOCK_REALTIME, &t1) != 0) {
        (void)fprintf(stderr, "ntpdate: clock_gettime failed: %s\n", strerror(errno));
        return 1;
    }
    (void)nu_ntp_build_request(req, &t1);

    int fd = socket(ss.ss_family, SOCK_DGRAM, 0);

    if (fd < 0) {
        (void)fprintf(stderr, "ntpdate: socket failed: %s\n", strerror(errno));
        return 1;
    }
    ssize_t sn = -1;

    if (connect(fd, (const struct sockaddr *)&ss, salen) == 0) {
        do {
            sn = send(fd, req, 48U, 0);
        } while (sn < 0 && errno == EINTR);
    }
    if (sn != 48) {
        (void)fprintf(stderr, "ntpdate: send to %s failed: %s\n", server, strerror(errno));
        (void)close(fd);
        return 1;
    }
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    int pr;

    do {
        pr = poll(&pfd, 1, (int)(timeout_sec * 1000U));
    } while (pr < 0 && errno == EINTR);
    if (pr <= 0) {
        (void)fprintf(stderr, "ntpdate: no response from %s\n", server);
        (void)close(fd);
        return 1;
    }
    ssize_t n;

    do {
        n = recv(fd, rep, sizeof(rep), 0);
    } while (n < 0 && errno == EINTR);
    (void)close(fd);
    if (nu_clock_gettime_fn(CLOCK_REALTIME, &t4) != 0) {
        t4 = t1;
    }

    struct nu_ntp_reply parsed;

    if (n < 48 || !nu_ntp_parse_reply(rep, (size_t)n, req + 40U, &parsed)) {
        (void)fprintf(stderr, "ntpdate: invalid NTP reply from %s\n", server);
        return 1;
    }

    int64_t t1_us = timespec_to_unix_usec(&t1);
    int64_t t4_us = timespec_to_unix_usec(&t4);
    int64_t offset_us = 0;
    int64_t delay_us = 0;

    nu_ntp_compute_offset(
        t1_us, parsed.recv_unix_usec, parsed.xmit_unix_usec, t4_us, &offset_us, &delay_us
    );

    int64_t target_us = t4_us + offset_us;

    if (target_us < 0) target_us = 0;
    struct timespec new_ts;

    new_ts.tv_sec = (time_t)(target_us / INT64_C(1000000));
    new_ts.tv_nsec = (long)((target_us % INT64_C(1000000)) * INT64_C(1000));

    if (!query_only) {
        if (nu_clock_settime_fn(CLOCK_REALTIME, &new_ts) != 0) {
            (void)fprintf(stderr, "ntpdate: clock_settime failed: %s\n", strerror(errno));
            return 1;
        }
    }

    char sign = offset_us < 0 ? '-' : '+';
    uint64_t abs_off = offset_us < 0 ? (uint64_t)(-(offset_us + 1)) + 1ULL : (uint64_t)offset_us;

    (void)printf(
        "server %s, stratum %u, offset %c%llu.%06llu, delay %llu.%06llu%s\n",
        server,
        (unsigned)parsed.stratum,
        sign,
        (unsigned long long)(abs_off / 1000000ULL),
        (unsigned long long)(abs_off % 1000000ULL),
        (unsigned long long)((uint64_t)delay_us / 1000000ULL),
        (unsigned long long)((uint64_t)delay_us % 1000000ULL),
        query_only ? " (query)" : " (stepped)"
    );
    (void)fflush(stdout);
    return 0;
}
