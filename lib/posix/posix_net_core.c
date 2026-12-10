#include "lib/posix/posix_net_core.h"

struct net_service_entry {
    const char *name;
    uint16_t port;
    bool tcp;
    bool udp;
};

static const struct net_service_entry known_services[] = {
    {"echo", 7, true, true},
    {"discard", 9, true, true},
    {"daytime", 13, true, true},
    {"ftp", 21, true, false},
    {"ssh", 22, true, false},
    {"telnet", 23, true, false},
    {"smtp", 25, true, false},
    {"time", 37, true, true},
    {"domain", 53, true, true},
    {"http", 80, true, false},
    {"https", 443, true, false},
};

struct net_proto_entry {
    const char *name;
    int proto;
};

static const struct net_proto_entry known_protos[] = {
    {"ip", 0},
    {"icmp", 1},
    {"tcp", 6},
    {"udp", 17},
    {"ipv6", 41},
};

static bool ascii_streq_ci(const char *a, const char *b)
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

uint16_t micros_posix_bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

uint32_t micros_posix_bswap32(uint32_t v)
{
    return ((v & UINT32_C(0x000000ff)) << 24)
        | ((v & UINT32_C(0x0000ff00)) << 8)
        | ((v & UINT32_C(0x00ff0000)) >> 8)
        | ((v & UINT32_C(0xff000000)) >> 24);
}

bool micros_posix_inet_pton4(const char *src, uint8_t dst[4])
{
    uint8_t out[4] = {0};
    const char *p = src;

    if (src == NULL || dst == NULL) {
        return false;
    }
    for (size_t oct = 0; oct < 4; ++oct) {
        unsigned int val = 0;
        size_t digits = 0;

        if (*p < '0' || *p > '9') {
            return false;
        }
        if (*p == '0' && p[1] >= '0' && p[1] <= '9') {
            return false;
        }
        while (*p >= '0' && *p <= '9') {
            val = val * 10U + (unsigned int)(*p - '0');
            if (val > 255U) {
                return false;
            }
            ++p;
            ++digits;
        }
        if (digits == 0 || digits > 3) {
            return false;
        }
        out[oct] = (uint8_t)val;
        if (oct < 3) {
            if (*p != '.') {
                return false;
            }
            ++p;
        }
    }
    if (*p != '\0') {
        return false;
    }
    for (size_t i = 0; i < 4; ++i) {
        dst[i] = out[i];
    }
    return true;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

bool micros_posix_inet_pton6(const char *src, uint8_t dst[16])
{
    uint16_t words[8] = {0};
    int compress_pos = -1;
    size_t count = 0;
    const char *p = src;

    if (src == NULL || dst == NULL || *p == '\0') {
        return false;
    }
    if (p[0] == ':') {
        if (p[1] != ':') {
            return false;
        }
        compress_pos = 0;
        p += 2;
        if (*p == '\0') {
            for (size_t i = 0; i < 16; ++i) {
                dst[i] = 0;
            }
            return true;
        }
    }
    while (*p != '\0') {
        if (count >= 8) {
            return false;
        }
        /* Check for trailing embedded IPv4 (e.g. ::ffff:127.0.0.1). */
        const char *scan = p;
        bool has_dot = false;

        while (*scan != '\0' && *scan != ':') {
            if (*scan == '.') {
                has_dot = true;
            }
            ++scan;
        }
        if (has_dot) {
            uint8_t v4[4];

            if (count > 6 || !micros_posix_inet_pton4(p, v4)) {
                return false;
            }
            words[count++] = (uint16_t)(((uint16_t)v4[0] << 8) | v4[1]);
            words[count++] = (uint16_t)(((uint16_t)v4[2] << 8) | v4[3]);
            p = scan;
            break;
        }
        unsigned int val = 0;
        size_t digits = 0;

        while (*p != '\0' && *p != ':') {
            int hv = hex_val(*p);

            if (hv < 0 || digits >= 4) {
                return false;
            }
            val = (val << 4) | (unsigned int)hv;
            ++digits;
            ++p;
        }
        if (digits == 0) {
            return false;
        }
        words[count++] = (uint16_t)val;
        if (*p == '\0') {
            break;
        }
        if (*p != ':') {
            return false;
        }
        ++p;
        if (*p == '\0') {
            return false;
        }
        if (*p == ':') {
            if (compress_pos >= 0) {
                return false;
            }
            compress_pos = (int)count;
            ++p;
            if (*p == '\0') {
                break;
            }
        }
    }
    if (compress_pos >= 0) {
        if (count >= 8) {
            return false;
        }
        size_t tail = count - (size_t)compress_pos;
        size_t shift = 8 - count;

        for (size_t i = tail; i > 0; --i) {
            words[(size_t)compress_pos + shift + i - 1] = words[(size_t)compress_pos + i - 1];
        }
        for (size_t i = 0; i < shift; ++i) {
            words[(size_t)compress_pos + i] = 0;
        }
    } else if (count != 8) {
        return false;
    }
    for (size_t i = 0; i < 8; ++i) {
        dst[2 * i] = (uint8_t)(words[i] >> 8);
        dst[2 * i + 1] = (uint8_t)(words[i] & 0xffU);
    }
    return true;
}

static size_t append_dec(char *buf, size_t cap, size_t pos, unsigned int v)
{
    char tmp[8];
    size_t n = 0;

    do {
        tmp[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    } while (v != 0);
    while (n > 0) {
        if (pos + 1 >= cap) {
            return cap;
        }
        buf[pos++] = tmp[--n];
    }
    return pos;
}

static size_t append_hex16(char *buf, size_t cap, size_t pos, uint16_t v)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[4];
    size_t n = 0;

    do {
        tmp[n++] = hex[v & 0xfU];
        v = (uint16_t)(v >> 4);
    } while (v != 0);
    while (n > 0) {
        if (pos + 1 >= cap) {
            return cap;
        }
        buf[pos++] = tmp[--n];
    }
    return pos;
}

bool micros_posix_inet_ntop4(const uint8_t src[4], char *dst, size_t size)
{
    size_t pos = 0;

    if (src == NULL || dst == NULL || size == 0) {
        return false;
    }
    for (size_t i = 0; i < 4; ++i) {
        if (i > 0) {
            if (pos + 1 >= size) {
                return false;
            }
            dst[pos++] = '.';
        }
        pos = append_dec(dst, size, pos, src[i]);
        if (pos >= size) {
            return false;
        }
    }
    dst[pos] = '\0';
    return true;
}

bool micros_posix_inet_ntop6(const uint8_t src[16], char *dst, size_t size)
{
    uint16_t words[8];
    int best_base = -1;
    int best_len = 0;
    int cur_base = -1;
    int cur_len = 0;
    size_t pos = 0;

    if (src == NULL || dst == NULL || size == 0) {
        return false;
    }
    for (size_t i = 0; i < 8; ++i) {
        words[i] = (uint16_t)(((uint16_t)src[2 * i] << 8) | src[2 * i + 1]);
    }
    /* RFC 5952: compress longest run of >= 2 zero 16-bit words. */
    for (int i = 0; i < 8; ++i) {
        if (words[i] == 0) {
            if (cur_base < 0) {
                cur_base = i;
                cur_len = 1;
            } else {
                ++cur_len;
            }
        } else {
            if (cur_len >= 2 && cur_len > best_len) {
                best_base = cur_base;
                best_len = cur_len;
            }
            cur_base = -1;
            cur_len = 0;
        }
    }
    if (cur_len >= 2 && cur_len > best_len) {
        best_base = cur_base;
        best_len = cur_len;
    }
    for (int i = 0; i < 8; ++i) {
        if (best_base >= 0 && i == best_base) {
            if (pos + 2 >= size) {
                return false;
            }
            dst[pos++] = ':';
            dst[pos++] = ':';
            i += best_len - 1;
            continue;
        }
        if (i > 0 && !(best_base >= 0 && i == best_base + best_len)) {
            if (pos + 1 >= size) {
                return false;
            }
            dst[pos++] = ':';
        }
        pos = append_hex16(dst, size, pos, words[i]);
        if (pos >= size) {
            return false;
        }
    }
    dst[pos] = '\0';
    return true;
}

bool micros_posix_parse_port_service(
    const char *serv,
    const char *proto,
    bool numeric_only,
    uint16_t *port_host_out
)
{
    if (serv == NULL || serv[0] == '\0' || port_host_out == NULL) {
        return false;
    }
    /* Numeric port check */
    bool all_digits = true;
    unsigned long val = 0;

    for (size_t i = 0; serv[i] != '\0'; ++i) {
        if (serv[i] < '0' || serv[i] > '9') {
            all_digits = false;
            break;
        }
        val = val * 10UL + (unsigned long)(serv[i] - '0');
        if (val > 65535UL) {
            return false;
        }
    }
    if (all_digits) {
        *port_host_out = (uint16_t)val;
        return true;
    }
    if (numeric_only) {
        return false;
    }
    bool want_tcp = proto == NULL || ascii_streq_ci(proto, "tcp");
    bool want_udp = proto == NULL || ascii_streq_ci(proto, "udp");

    for (size_t i = 0; i < sizeof(known_services) / sizeof(known_services[0]); ++i) {
        if (ascii_streq_ci(serv, known_services[i].name)
            && ((want_tcp && known_services[i].tcp) || (want_udp && known_services[i].udp))) {
            *port_host_out = known_services[i].port;
            return true;
        }
    }
    return false;
}

const char *micros_posix_service_name_for_port(uint16_t port_host, bool dgram)
{
    for (size_t i = 0; i < sizeof(known_services) / sizeof(known_services[0]); ++i) {
        if (known_services[i].port == port_host
            && (dgram ? known_services[i].udp : known_services[i].tcp)) {
            return known_services[i].name;
        }
    }
    return NULL;
}

const char *micros_posix_proto_name_for_num(int proto)
{
    for (size_t i = 0; i < sizeof(known_protos) / sizeof(known_protos[0]); ++i) {
        if (known_protos[i].proto == proto) {
            return known_protos[i].name;
        }
    }
    return NULL;
}

int micros_posix_proto_num_for_name(const char *name)
{
    for (size_t i = 0; i < sizeof(known_protos) / sizeof(known_protos[0]); ++i) {
        if (ascii_streq_ci(name, known_protos[i].name)) {
            return known_protos[i].proto;
        }
    }
    return -1;
}

bool micros_posix_proto_entry_at(size_t index, const char **name_out, int *proto_out)
{
    if (index >= sizeof(known_protos) / sizeof(known_protos[0])) {
        return false;
    }
    *name_out = known_protos[index].name;
    *proto_out = known_protos[index].proto;
    return true;
}

bool micros_posix_service_entry_at(
    size_t index,
    const char **name_out,
    uint16_t *port_host_out,
    const char **proto_out
)
{
    size_t cur = 0;

    for (size_t i = 0; i < sizeof(known_services) / sizeof(known_services[0]); ++i) {
        if (known_services[i].tcp) {
            if (cur == index) {
                *name_out = known_services[i].name;
                *port_host_out = known_services[i].port;
                *proto_out = "tcp";
                return true;
            }
            ++cur;
        }
        if (known_services[i].udp) {
            if (cur == index) {
                *name_out = known_services[i].name;
                *port_host_out = known_services[i].port;
                *proto_out = "udp";
                return true;
            }
            ++cur;
        }
    }
    return false;
}

const char *micros_posix_gai_strerror_text(int ecode)
{
    switch (ecode) {
    case 0: return "Success";
    case -1: return "Invalid value for ai_flags";
    case -2: return "Name or service not known";
    case -3: return "Temporary failure in name resolution";
    case -4: return "Non-recoverable failure in name resolution";
    case -6: return "ai_family not supported";
    case -7: return "ai_socktype not supported";
    case -8: return "Servname not supported for ai_socktype";
    case -10: return "Memory allocation failure";
    case -11: return "System error";
    case -12: return "Argument buffer overflow";
    default: return "Unknown error";
    }
}
