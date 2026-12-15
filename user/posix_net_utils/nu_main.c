#include "user/posix_net_utils/nu_core.h"
#include "user/posix_net_utils/nu_tls.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *nu_basename_ptr(const char *path)
{
    if (path == NULL) {
        return "";
    }
    const char *sl = strrchr(path, '/');
    return sl != NULL ? (sl + 1) : path;
}

uint16_t nu_checksum(const uint8_t *data, size_t len)
{
    uint32_t sum = 0U;
    size_t i = 0U;

    while (i + 1U < len) {
        sum += ((uint32_t)data[i] << 8) | (uint32_t)data[i + 1U];
        i += 2U;
    }
    if (i < len) {
        sum += (uint32_t)data[i] << 8;
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xffffU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xffffU);
}

bool nu_parse_u32_range(const char *s, uint32_t min_v, uint32_t max_v, uint32_t *out)
{
    if (s == NULL || s[0] == '\0' || out == NULL) {
        return false;
    }
    uint64_t acc = 0U;
    for (const char *p = s; *p != '\0'; ++p) {
        if (!isdigit((unsigned char)*p)) {
            return false;
        }
        acc = acc * 10U + (uint64_t)(*p - '0');
        if (acc > (uint64_t)max_v) {
            return false;
        }
    }
    if (acc < (uint64_t)min_v) {
        return false;
    }
    *out = (uint32_t)acc;
    return true;
}

size_t nu_icmp4_build_echo(
    uint8_t *buf,
    size_t cap,
    uint16_t id,
    uint16_t seq,
    const uint8_t *payload,
    size_t plen
)
{
    if (buf == NULL || (plen > 0U && payload == NULL) || plen > cap || cap - plen < 8U) {
        return 0U;
    }
    buf[0] = 8U; /* Echo Request */
    buf[1] = 0U;
    buf[2] = 0U;
    buf[3] = 0U;
    buf[4] = (uint8_t)(id >> 8);
    buf[5] = (uint8_t)(id & 0xffU);
    buf[6] = (uint8_t)(seq >> 8);
    buf[7] = (uint8_t)(seq & 0xffU);
    if (plen > 0U && payload != NULL) {
        memcpy(buf + 8U, payload, plen);
    }
    uint16_t csum = nu_checksum(buf, 8U + plen);
    buf[2] = (uint8_t)(csum >> 8);
    buf[3] = (uint8_t)(csum & 0xffU);
    return 8U + plen;
}

bool nu_icmp4_parse_reply(
    const uint8_t *pkt,
    size_t len,
    uint16_t expect_id,
    uint16_t expect_seq,
    int *ttl_out,
    size_t *icmp_len_out
)
{
    if (pkt == NULL || len < 28U) {
        return false;
    }
    if ((pkt[0] >> 4) != 4U || pkt[9] != 1U) {
        return false;
    }
    size_t ihl = (size_t)(pkt[0] & 0x0fU) * 4U;
    if (ihl < 20U || ihl > len || len - ihl < 8U) {
        return false;
    }
    uint16_t ip_tot = (uint16_t)(((uint16_t)pkt[2] << 8) | pkt[3]);
    if (ip_tot < ihl || (size_t)ip_tot > len || (size_t)ip_tot - ihl < 8U) {
        return false;
    }
    size_t end = (size_t)ip_tot;
    const uint8_t *icmp = pkt + ihl;
    size_t ilen = end - ihl;
    if (icmp[0] != 0U || icmp[1] != 0U) {
        return false;
    }
    if (nu_checksum(icmp, ilen) != 0U) {
        return false;
    }
    uint16_t id = (uint16_t)(((uint16_t)icmp[4] << 8) | icmp[5]);
    uint16_t seq = (uint16_t)(((uint16_t)icmp[6] << 8) | icmp[7]);
    if (id != expect_id || seq != expect_seq) {
        return false;
    }
    if (ttl_out != NULL) *ttl_out = (int)pkt[8];
    if (icmp_len_out != NULL) *icmp_len_out = ilen;
    return true;
}

size_t nu_icmp6_build_echo(
    uint8_t *buf,
    size_t cap,
    uint16_t id,
    uint16_t seq,
    const uint8_t *payload,
    size_t plen
)
{
    if (buf == NULL || (plen > 0U && payload == NULL) || plen > cap || cap - plen < 8U) {
        return 0U;
    }
    buf[0] = 128U; /* ICMPv6 Echo Request */
    buf[1] = 0U;
    buf[2] = 0U;
    buf[3] = 0U;
    buf[4] = (uint8_t)(id >> 8);
    buf[5] = (uint8_t)(id & 0xffU);
    buf[6] = (uint8_t)(seq >> 8);
    buf[7] = (uint8_t)(seq & 0xffU);
    if (plen > 0U && payload != NULL) {
        memcpy(buf + 8U, payload, plen);
    }
    return 8U + plen;
}

bool nu_icmp6_parse_reply(
    const uint8_t *pkt,
    size_t len,
    uint16_t expect_id,
    uint16_t expect_seq,
    size_t *icmp_len_out
)
{
    if (pkt == NULL || len < 8U) {
        return false;
    }
    if (pkt[0] != 129U || pkt[1] != 0U) {
        return false;
    }
    uint16_t id = (uint16_t)(((uint16_t)pkt[4] << 8) | pkt[5]);
    uint16_t seq = (uint16_t)(((uint16_t)pkt[6] << 8) | pkt[7]);
    if (id != expect_id || seq != expect_seq) {
        return false;
    }
    if (icmp_len_out != NULL) *icmp_len_out = len;
    return true;
}

static bool nu_has_ctl_or_space(const char *s, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20U || c >= 0x7fU) {
            return true;
        }
    }
    return false;
}

bool nu_parse_url(const char *url, struct nu_url *out)
{
    if (url == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    size_t ulen = strlen(url);
    const char *p = NULL;

    if (ulen >= 8U
        && tolower((unsigned char)url[0]) == 'h'
        && tolower((unsigned char)url[1]) == 't'
        && tolower((unsigned char)url[2]) == 't'
        && tolower((unsigned char)url[3]) == 'p'
        && url[4] == ':' && url[5] == '/' && url[6] == '/') {
        out->is_https = false;
        p = url + 7;
    } else if (ulen >= 9U
        && tolower((unsigned char)url[0]) == 'h'
        && tolower((unsigned char)url[1]) == 't'
        && tolower((unsigned char)url[2]) == 't'
        && tolower((unsigned char)url[3]) == 'p'
        && tolower((unsigned char)url[4]) == 's'
        && url[5] == ':' && url[6] == '/' && url[7] == '/') {
        out->is_https = true;
        p = url + 8;
    } else {
        return false;
    }
    const char *hstart = p;
    size_t hlen = 0U;
    if (*p == '[') {
        out->is_ipv6_lit = true;
        hstart = p + 1;
        const char *rb = strchr(hstart, ']');
        if (rb == NULL || rb == hstart) {
            return false;
        }
        hlen = (size_t)(rb - hstart);
        bool saw_colon = false;
        for (size_t i = 0U; i < hlen; ++i) {
            unsigned char ch = (unsigned char)hstart[i];
            if (ch == ':') {
                saw_colon = true;
            } else if (!isxdigit(ch) && ch != '.') {
                return false;
            }
        }
        if (!saw_colon) {
            return false;
        }
        p = rb + 1;
    } else {
        while (*p != '\0' && *p != ':' && *p != '/' && *p != '?' && *p != '#') {
            ++p;
        }
        hlen = (size_t)(p - hstart);
    }

    if (hlen == 0U || hlen >= sizeof(out->host) || nu_has_ctl_or_space(hstart, hlen)) {
        return false;
    }
    memcpy(out->host, hstart, hlen);
    out->host[hlen] = '\0';

    if (*p == ':') {
        ++p;
        const char *pstart = p;
        while (*p != '\0' && *p != '/' && *p != '?' && *p != '#') {
            ++p;
        }
        size_t plen = (size_t)(p - pstart);
        if (plen == 0U || plen >= sizeof(out->port)) {
            return false;
        }
        char raw_port[8];
        memcpy(raw_port, pstart, plen);
        raw_port[plen] = '\0';
        uint32_t port_num = 0U;
        if (!nu_parse_u32_range(raw_port, 1U, 65535U, &port_num)) {
            return false;
        }
        (void)snprintf(out->port, sizeof(out->port), "%u", (unsigned int)port_num);
    } else {
        if (out->is_https) {
            memcpy(out->port, "443", 4U);
        } else {
            memcpy(out->port, "80", 3U);
        }
    }

    const char *frag = strchr(p, '#');
    size_t path_len = frag != NULL ? (size_t)(frag - p) : strlen(p);
    if (path_len == 0U) {
        memcpy(out->path, "/", 2U);
    } else if (*p == '?') {
        if (path_len + 1U >= sizeof(out->path) || nu_has_ctl_or_space(p, path_len)) {
            return false;
        }
        out->path[0] = '/';
        memcpy(out->path + 1U, p, path_len);
        out->path[path_len + 1U] = '\0';
    } else if (*p == '/') {
        if (path_len >= sizeof(out->path) || nu_has_ctl_or_space(p, path_len)) {
            return false;
        }
        memcpy(out->path, p, path_len);
        out->path[path_len] = '\0';
    } else {
        return false;
    }
    return true;
}

static bool ci_eq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool parse_te_header(const char *val, size_t vlen, bool *saw_chunked, bool *final_chunked)
{
    size_t i = 0U;
    bool any = false;
    while (i <= vlen) {
        size_t s = i;
        while (i < vlen && val[i] != ',') ++i;
        size_t e = i;
        while (s < e && (val[s] == ' ' || val[s] == '\t')) ++s;
        while (e > s && (val[e - 1U] == ' ' || val[e - 1U] == '\t')) --e;
        size_t tlen = e - s;
        if (tlen == 0U) {
            return false;
        }
        for (size_t k = s; k < e; ++k) {
            if (val[k] == ' ' || val[k] == '\t') {
                return false;
            }
        }
        bool is_ch = (tlen == 7U && ci_eq_n(val + s, "chunked", 7U));
        if (*saw_chunked) {
            /* RFC 9112 §6.3: chunked must not be applied more than once or followed by another coding. */
            return false;
        }
        if (is_ch) {
            *saw_chunked = true;
        }
        *final_chunked = is_ch;
        any = true;
        if (i >= vlen) break;
        ++i; /* skip ',' */
    }
    return any;
}

bool nu_http_parse_headers(const char *hdr_block, size_t hdr_len, struct nu_http_resp_meta *meta_out)
{
    if (hdr_block == NULL || hdr_len < 12U || meta_out == NULL) {
        return false;
    }
    memset(meta_out, 0, sizeof(*meta_out));

    const char *end = hdr_block + hdr_len;
    const char *nl = (const char *)memchr(hdr_block, '\n', hdr_len);
    const char *line_end = nl != NULL ? nl : end;
    if (line_end > hdr_block && line_end[-1] == '\r') {
        --line_end;
    }
    size_t slen = (size_t)(line_end - hdr_block);
    if (slen < 12U || memcmp(hdr_block, "HTTP/1.", 7U) != 0
        || (hdr_block[7] != '0' && hdr_block[7] != '1') || hdr_block[8] != ' '
        || !isdigit((unsigned char)hdr_block[9])
        || !isdigit((unsigned char)hdr_block[10])
        || !isdigit((unsigned char)hdr_block[11])
        || (slen > 12U && hdr_block[12] != ' ')) {
        return false;
    }
    meta_out->status_code = (hdr_block[9] - '0') * 100
        + (hdr_block[10] - '0') * 10
        + (hdr_block[11] - '0');
    if (meta_out->status_code < 100 || meta_out->status_code > 599) {
        return false;
    }

    bool has_te = false;
    bool saw_chunked = false;
    bool final_chunked = false;
    const char *p = nl != NULL ? (nl + 1) : end;
    while (p < end) {
        const char *lnl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *le = lnl != NULL ? lnl : end;
        const char *next_p = lnl != NULL ? (lnl + 1) : end;
        if (le > p && le[-1] == '\r') {
            --le;
        }
        size_t ll = (size_t)(le - p);
        if (ll == 0U) {
            break;
        }
        const char *col = (const char *)memchr(p, ':', ll);
        if (col != NULL) {
            size_t klen = (size_t)(col - p);
            const char *v = col + 1;
            const char *ve = le;
            while (v < ve && (*v == ' ' || *v == '\t')) ++v;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
            size_t vlen = (size_t)(ve - v);

            if (klen == 14U && ci_eq_n(p, "content-length", 14U)) {
                if (vlen == 0U) return false;
                uint64_t cl = 0U;
                for (size_t i = 0U; i < vlen; ++i) {
                    if (!isdigit((unsigned char)v[i])) return false;
                    uint64_t d = (uint64_t)(v[i] - '0');
                    if (cl > (UINT64_MAX - d) / 10U) return false;
                    cl = cl * 10U + d;
                }
                if (meta_out->has_content_length && meta_out->content_length != cl) {
                    return false;
                }
                meta_out->has_content_length = true;
                meta_out->content_length = cl;
            } else if (klen == 17U && ci_eq_n(p, "transfer-encoding", 17U)) {
                if (!parse_te_header(v, vlen, &saw_chunked, &final_chunked)) {
                    return false;
                }
                has_te = true;
            }
        }
        p = next_p;
    }
    if (has_te && meta_out->has_content_length) {
        return false;
    }
    meta_out->is_chunked = final_chunked;
    return true;
}

void nu_chunk_dec_init(struct nu_chunk_dec *dec)
{
    dec->state = NU_CH_SIZE;
    dec->remaining = 0U;
    dec->saw_hex = false;
}

bool nu_chunk_dec_feed(
    struct nu_chunk_dec *dec,
    const uint8_t *in_buf,
    size_t in_len,
    uint8_t *out_buf,
    size_t *out_len_out
)
{
    size_t out_n = 0U;
    for (size_t i = 0U; i < in_len; ++i) {
        uint8_t b = in_buf[i];
        switch (dec->state) {
        case NU_CH_SIZE:
            if (isxdigit((unsigned char)b)) {
                uint64_t d = (uint64_t)(isdigit((unsigned char)b)
                    ? (b - '0') : (tolower((unsigned char)b) - 'a' + 10));
                if (dec->remaining > (UINT64_MAX - d) / 16U) {
                    dec->state = NU_CH_ERR;
                    return false;
                }
                dec->remaining = dec->remaining * 16U + d;
                dec->saw_hex = true;
            } else if (b == ';' && dec->saw_hex) {
                dec->state = NU_CH_SIZE_EXT;
            } else if (b == '\r' && dec->saw_hex) {
                dec->state = NU_CH_SIZE_LF;
            } else if (b == '\n' && dec->saw_hex) {
                dec->state = (dec->remaining == 0U) ? NU_CH_TRAILER_START : NU_CH_DATA;
            } else if ((b == ' ' || b == '\t') && dec->saw_hex) {
                dec->state = NU_CH_SIZE_WS;
            } else {
                dec->state = NU_CH_ERR;
                return false;
            }
            break;
        case NU_CH_SIZE_WS:
            if (b == ' ' || b == '\t') {
                /* trailing OWS before extension or CRLF */
            } else if (b == ';') {
                dec->state = NU_CH_SIZE_EXT;
            } else if (b == '\r') {
                dec->state = NU_CH_SIZE_LF;
            } else if (b == '\n') {
                dec->state = (dec->remaining == 0U) ? NU_CH_TRAILER_START : NU_CH_DATA;
            } else {
                dec->state = NU_CH_ERR;
                return false;
            }
            break;
        case NU_CH_SIZE_EXT:
            if (b == '\r') dec->state = NU_CH_SIZE_LF;
            else if (b == '\n') dec->state = (dec->remaining == 0U) ? NU_CH_TRAILER_START : NU_CH_DATA;
            break;
        case NU_CH_SIZE_LF:
            if (b != '\n') {
                dec->state = NU_CH_ERR;
                return false;
            }
            dec->state = (dec->remaining == 0U) ? NU_CH_TRAILER_START : NU_CH_DATA;
            break;
        case NU_CH_DATA:
            out_buf[out_n++] = b;
            --dec->remaining;
            if (dec->remaining == 0U) {
                dec->state = NU_CH_DATA_CR;
            }
            break;
        case NU_CH_DATA_CR:
            if (b == '\r') {
                dec->state = NU_CH_DATA_LF;
            } else if (b == '\n') {
                dec->saw_hex = false;
                dec->remaining = 0U;
                dec->state = NU_CH_SIZE;
            } else {
                dec->state = NU_CH_ERR;
                return false;
            }
            break;
        case NU_CH_DATA_LF:
            if (b != '\n') {
                dec->state = NU_CH_ERR;
                return false;
            }
            dec->saw_hex = false;
            dec->remaining = 0U;
            dec->state = NU_CH_SIZE;
            break;
        case NU_CH_TRAILER_START:
            if (b == '\r') dec->state = NU_CH_TRAILER_END_LF;
            else if (b == '\n') dec->state = NU_CH_DONE;
            else dec->state = NU_CH_TRAILER_LINE;
            break;
        case NU_CH_TRAILER_LINE:
            if (b == '\n') dec->state = NU_CH_TRAILER_START;
            break;
        case NU_CH_TRAILER_END_LF:
            if (b != '\n') {
                dec->state = NU_CH_ERR;
                return false;
            }
            dec->state = NU_CH_DONE;
            break;
        case NU_CH_DONE:
            break;
        case NU_CH_ERR:
            return false;
        }
    }
    if (out_len_out != NULL) *out_len_out = out_n;
    return dec->state != NU_CH_ERR;
}

void nu_zero_mem(void *p, size_t n)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;

    while (n > 0U) {
        *vp++ = 0U;
        --n;
    }
}

bool nu_ct_eq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t max_len = la > lb ? la : lb;
    uint8_t diff = (uint8_t)(la != lb);

    for (size_t i = 0U; i < max_len; ++i) {
        uint8_t ca = i < la ? (uint8_t)a[i] : 0U;
        uint8_t cb = i < lb ? (uint8_t)b[i] : 0U;
        diff |= (uint8_t)(ca ^ cb);
    }
    return diff == 0U;
}

#ifndef MICROS_HOST_TEST
int main(int argc, char **argv)
{
    if (argc <= 0 || argv == NULL || argv[0] == NULL) {
        return 1;
    }
    const char *name = nu_basename_ptr(argv[0]);
    if (strcmp(name, "nutils") == 0) {
        if (argc < 2 || argv[1] == NULL) {
            (void)fprintf(
                stderr,
                "nutils: usage: nutils <ping|host|nc|httpget|httpd|rlogind|ifconfig|netstat|certgen|arp|route|dig|ntpdate|fwctl|wg|ip> [args...]\n"
            );
            return 1;
        }
        ++argv;
        --argc;
        name = nu_basename_ptr(argv[0]);
    }
    if (strcmp(name, "ping") == 0) return nu_cmd_ping(argc, argv);
    if (strcmp(name, "host") == 0) return nu_cmd_host(argc, argv);
    if (strcmp(name, "nc") == 0) return nu_cmd_nc(argc, argv);
    if (strcmp(name, "httpget") == 0) return nu_cmd_httpget(argc, argv);
    if (strcmp(name, "httpd") == 0) return nu_cmd_httpd(argc, argv);
    if (strcmp(name, "rlogind") == 0) return nu_cmd_rlogind(argc, argv);
    if (strcmp(name, "ifconfig") == 0) return nu_cmd_ifconfig(argc, argv);
    if (strcmp(name, "netstat") == 0) return nu_cmd_netstat(argc, argv);
    if (strcmp(name, "certgen") == 0) return tls_cmd_certgen(argc, argv);
    if (strcmp(name, "arp") == 0) return nu_cmd_arp(argc, argv);
    if (strcmp(name, "route") == 0) return nu_cmd_route(argc, argv);
    if (strcmp(name, "dig") == 0) return nu_cmd_dig(argc, argv);
    if (strcmp(name, "ntpdate") == 0) return nu_cmd_ntpdate(argc, argv);
    if (strcmp(name, "fwctl") == 0) return nu_cmd_fwctl(argc, argv);
    if (strcmp(name, "wg") == 0) return nu_cmd_wg(argc, argv);
    if (strcmp(name, "ip") == 0) return nu_cmd_ip(argc, argv);
    (void)fprintf(stderr, "nutils: unknown applet '%s'\n", name);
    return 1;
}
#endif
