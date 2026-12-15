#include "servers/vfs/vfs_internal.h"

static bool ctl_tok_eq(const char *tok, size_t len, const char *lit)
{
    size_t i = 0U;

    while (lit[i] != '\0') {
        if (i >= len || tok[i] != lit[i]) {
            return false;
        }
        ++i;
    }
    return i == len;
}

static bool ctl_next_tok(
    const char *buf,
    size_t len,
    size_t *pos_io,
    const char **tok_out,
    size_t *tlen_out
)
{
    size_t p = *pos_io;

    while (p < len && (buf[p] == ' ' || buf[p] == '\t')) {
        ++p;
    }
    if (p >= len) {
        *pos_io = p;
        return false;
    }
    size_t start = p;

    while (p < len && buf[p] != ' ' && buf[p] != '\t') {
        ++p;
    }
    *pos_io = p;
    *tok_out = buf + start;
    *tlen_out = p - start;
    return true;
}

static bool ctl_at_end(const char *buf, size_t len, size_t pos)
{
    while (pos < len && (buf[pos] == ' ' || buf[pos] == '\t')) {
        ++pos;
    }
    return pos == len;
}

static bool ctl_parse_u32(const char *s, size_t len, uint32_t max_v, uint32_t *out)
{
    if (len == 0U || len > 10U) {
        return false;
    }
    uint64_t acc = 0U;

    for (size_t i = 0U; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        acc = acc * 10U + (uint64_t)(s[i] - '0');
        if (acc > max_v) {
            return false;
        }
    }
    *out = (uint32_t)acc;
    return true;
}

static int ctl_hex_val(char c)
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

static bool ctl_parse_ipv4(const char *s, size_t len, uint32_t *be_out)
{
    uint8_t oct[4];
    size_t idx = 0U;
    size_t p = 0U;

    for (idx = 0U; idx < 4U; ++idx) {
        size_t start = p;
        uint32_t val = 0U;

        while (p < len && s[p] != '.') {
            ++p;
        }
        if (p == start || p - start > 3U || !ctl_parse_u32(s + start, p - start, 255U, &val)) {
            return false;
        }
        oct[idx] = (uint8_t)val;
        if (idx < 3U) {
            if (p >= len || s[p] != '.') {
                return false;
            }
            ++p;
        }
    }
    if (p != len) {
        return false;
    }
    *be_out = (uint32_t)oct[0]
        | ((uint32_t)oct[1] << 8)
        | ((uint32_t)oct[2] << 16)
        | ((uint32_t)oct[3] << 24);
    return true;
}

static bool ctl_parse_ipv6(const char *s, size_t len, uint8_t out[16])
{
    uint16_t head[8];
    uint16_t tail[8];
    size_t nh = 0U;
    size_t nt = 0U;
    bool saw_dc = false;
    size_t p = 0U;

    if (len < 2U || len > 45U) {
        return false;
    }
    if (s[0] == ':') {
        if (s[1] != ':') {
            return false;
        }
        saw_dc = true;
        p = 2U;
        if (p == len) {
            vfs_zero_bytes(out, 16U);
            return true;
        }
    }
    while (p < len) {
        uint32_t g = 0U;
        size_t digits = 0U;

        while (p < len && s[p] != ':') {
            int hv = ctl_hex_val(s[p]);

            if (hv < 0 || digits >= 4U) {
                return false;
            }
            g = (g << 4) | (uint32_t)hv;
            ++digits;
            ++p;
        }
        if (digits == 0U) {
            return false;
        }
        if (!saw_dc) {
            if (nh >= 8U) {
                return false;
            }
            head[nh++] = (uint16_t)g;
        } else {
            if (nt >= 8U) {
                return false;
            }
            tail[nt++] = (uint16_t)g;
        }
        if (p == len) {
            break;
        }
        /* s[p] == ':' */
        ++p;
        if (p == len) {
            return false;
        }
        if (s[p] == ':') {
            if (saw_dc) {
                return false;
            }
            saw_dc = true;
            ++p;
            if (p == len) {
                break;
            }
        }
    }
    if (saw_dc) {
        if (nh + nt >= 8U) {
            return false;
        }
    } else if (nh != 8U) {
        return false;
    }
    vfs_zero_bytes(out, 16U);
    for (size_t i = 0U; i < nh; ++i) {
        out[i * 2U] = (uint8_t)(head[i] >> 8);
        out[i * 2U + 1U] = (uint8_t)(head[i] & 0xffU);
    }
    size_t tbase = 8U - nt;

    for (size_t i = 0U; i < nt; ++i) {
        out[(tbase + i) * 2U] = (uint8_t)(tail[i] >> 8);
        out[(tbase + i) * 2U + 1U] = (uint8_t)(tail[i] & 0xffU);
    }
    return true;
}

static bool ctl_parse_mac(const char *s, size_t len, uint8_t mac[6])
{
    if (len != 17U) {
        return false;
    }
    for (size_t i = 0U; i < 6U; ++i) {
        int hi = ctl_hex_val(s[i * 3U]);
        int lo = ctl_hex_val(s[i * 3U + 1U]);

        if (hi < 0 || lo < 0) {
            return false;
        }
        if (i < 5U && s[i * 3U + 2U] != ':') {
            return false;
        }
        mac[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static bool ctl_parse_iface(const char *s, size_t len, bool allow_any, uint8_t *out)
{
    if (allow_any && ctl_tok_eq(s, len, "any")) {
        *out = MICROS_NET_IFACE_ANY;
        return true;
    }
    if (ctl_tok_eq(s, len, "eth0")) {
        *out = MICROS_NET_IFACE_ETH0;
        return true;
    }
    if (ctl_tok_eq(s, len, "lo")) {
        *out = MICROS_NET_IFACE_LO;
        return true;
    }
    if (ctl_tok_eq(s, len, "wg0")) {
        *out = MICROS_NET_IFACE_WG0;
        return true;
    }
    return false;
}

static bool ctl_copy_ifname(const char *s, size_t len, char dst[MICROS_NET_IFNAME_MAX])
{
    if (len == 0U || len >= MICROS_NET_IFNAME_MAX) {
        return false;
    }
    char c0 = s[0];

    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z'))) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-';

        if (!ok) {
            return false;
        }
        dst[i] = c;
    }
    dst[len] = '\0';
    return true;
}

static bool ctl_parse_iface_or_name(
    const char *s,
    size_t len,
    bool allow_any,
    uint8_t *id_out,
    char name_out[MICROS_NET_IFNAME_MAX]
)
{
    if (ctl_tok_eq(s, len, "any")) {
        if (!allow_any) {
            return false;
        }
        *id_out = MICROS_NET_IFACE_ANY;
        name_out[0] = '\0';
        return true;
    }
    if (!ctl_copy_ifname(s, len, name_out)) {
        return false;
    }
    if (!ctl_parse_iface(s, len, false, id_out)) {
        *id_out = MICROS_NET_IFACE_ANY;
    }
    return true;
}

static bool ctl_parse_ipv4_cidr(
    const char *s,
    size_t len,
    uint32_t *ip_out,
    uint8_t *pfx_out
)
{
    size_t slash = 0U;

    while (slash < len && s[slash] != '/') {
        ++slash;
    }
    if (slash == 0U || slash + 1U >= len) {
        return false;
    }
    uint32_t pfx = 0U;

    if (!ctl_parse_ipv4(s, slash, ip_out)
        || !ctl_parse_u32(s + slash + 1U, len - slash - 1U, 32U, &pfx)
        || pfx == 0U) {
        return false;
    }
    *pfx_out = (uint8_t)pfx;
    return true;
}

static bool ctl_parse_ipv4_port(
    const char *s,
    size_t len,
    uint32_t *ip_out,
    uint16_t *port_out
)
{
    size_t colon = 0U;

    while (colon < len && s[colon] != ':') {
        ++colon;
    }
    if (colon == 0U || colon + 1U >= len) {
        return false;
    }
    uint32_t port = 0U;

    if (!ctl_parse_ipv4(s, colon, ip_out)
        || !ctl_parse_u32(s + colon + 1U, len - colon - 1U, 65535U, &port)
        || port == 0U) {
        return false;
    }
    *port_out = (uint16_t)port;
    return true;
}

static int ctl_b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return 26 + (c - 'a');
    }
    if (c >= '0' && c <= '9') {
        return 52 + (c - '0');
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

static void ctl_zero_secret(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;

    for (size_t i = 0U; i < n; ++i) {
        v[i] = 0U;
    }
}

static bool ctl_parse_b64_32(const char *s, size_t len, uint8_t out[32])
{
    if (len != 44U || s[43] != '=') {
        return false;
    }
    size_t o = 0U;

    for (size_t i = 0U; i < 40U; i += 4U) {
        int a = ctl_b64_val(s[i]);
        int b = ctl_b64_val(s[i + 1U]);
        int c = ctl_b64_val(s[i + 2U]);
        int d = ctl_b64_val(s[i + 3U]);

        if (a < 0 || b < 0 || c < 0 || d < 0) {
            ctl_zero_secret(out, 32U);
            return false;
        }
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;

        out[o++] = (uint8_t)((v >> 16) & 0xffU);
        out[o++] = (uint8_t)((v >> 8) & 0xffU);
        out[o++] = (uint8_t)(v & 0xffU);
    }
    int a = ctl_b64_val(s[40]);
    int b = ctl_b64_val(s[41]);
    int c = ctl_b64_val(s[42]);

    if (a < 0 || b < 0 || c < 0 || (c & 3) != 0) {
        ctl_zero_secret(out, 32U);
        return false;
    }
    uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6);

    out[o++] = (uint8_t)((v >> 16) & 0xffU);
    out[o++] = (uint8_t)((v >> 8) & 0xffU);
    return o == 32U;
}

static bool ctl_parse_endpoint(
    const char *s,
    size_t len,
    uint8_t *fam_out,
    uint8_t ip_out[16],
    uint16_t *port_out
)
{
    vfs_zero_bytes(ip_out, 16U);
    if (len < 3U) {
        return false;
    }
    if (s[0] == '[') {
        size_t close = 0U;

        for (size_t i = 1U; i < len; ++i) {
            if (s[i] == ']') {
                close = i;
                break;
            }
        }
        if (close < 2U || close + 2U >= len || s[close + 1U] != ':') {
            return false;
        }
        uint32_t port = 0U;

        if (!ctl_parse_ipv6(s + 1U, close - 1U, ip_out)
            || !ctl_parse_u32(s + close + 2U, len - (close + 2U), 65535U, &port)
            || port == 0U) {
            return false;
        }
        *fam_out = 6U;
        *port_out = (uint16_t)port;
        return true;
    }
    size_t colon = len;

    for (size_t i = 0U; i < len; ++i) {
        if (s[i] == ':') {
            colon = i;
            break;
        }
    }
    if (colon == 0U || colon + 1U >= len) {
        return false;
    }
    uint32_t v4 = 0U;
    uint32_t port = 0U;

    if (!ctl_parse_ipv4(s, colon, &v4)
        || !ctl_parse_u32(s + colon + 1U, len - (colon + 1U), 65535U, &port)
        || port == 0U) {
        return false;
    }
    ip_out[0] = (uint8_t)(v4 & 0xffU);
    ip_out[1] = (uint8_t)((v4 >> 8) & 0xffU);
    ip_out[2] = (uint8_t)((v4 >> 16) & 0xffU);
    ip_out[3] = (uint8_t)((v4 >> 24) & 0xffU);
    *fam_out = 4U;
    *port_out = (uint16_t)port;
    return true;
}

static bool ctl_parse_action(const char *s, size_t len, uint8_t *out)
{
    if (ctl_tok_eq(s, len, "allow")) {
        *out = MICROS_NET_FW_ACT_ALLOW;
        return true;
    }
    if (ctl_tok_eq(s, len, "drop")) {
        *out = MICROS_NET_FW_ACT_DROP;
        return true;
    }
    if (ctl_tok_eq(s, len, "reject")) {
        *out = MICROS_NET_FW_ACT_REJECT;
        return true;
    }
    return false;
}

static bool ctl_parse_cidr(
    const char *s,
    size_t len,
    uint8_t *family_io,
    uint8_t ip_out[16],
    uint8_t *pfx_out
)
{
    vfs_zero_bytes(ip_out, 16U);
    *pfx_out = 0U;
    if (ctl_tok_eq(s, len, "any")) {
        return true;
    }
    size_t slash = len;

    for (size_t i = 0U; i < len; ++i) {
        if (s[i] == '/') {
            slash = i;
            break;
        }
    }
    bool is_v6 = false;

    for (size_t i = 0U; i < slash; ++i) {
        if (s[i] == ':') {
            is_v6 = true;
            break;
        }
    }
    if (is_v6) {
        if (*family_io == MICROS_NET_FW_AF_IPV4) {
            return false;
        }
        if (!ctl_parse_ipv6(s, slash, ip_out)) {
            return false;
        }
        uint32_t pfx = 128U;

        if (slash < len && !ctl_parse_u32(s + slash + 1U, len - slash - 1U, 128U, &pfx)) {
            return false;
        }
        *family_io = MICROS_NET_FW_AF_IPV6;
        *pfx_out = (uint8_t)pfx;
        return true;
    }
    if (*family_io == MICROS_NET_FW_AF_IPV6) {
        return false;
    }
    uint32_t v4 = 0U;

    if (!ctl_parse_ipv4(s, slash, &v4)) {
        return false;
    }
    uint32_t pfx = 32U;

    if (slash < len && !ctl_parse_u32(s + slash + 1U, len - slash - 1U, 32U, &pfx)) {
        return false;
    }
    ip_out[0] = (uint8_t)(v4 & 0xffU);
    ip_out[1] = (uint8_t)((v4 >> 8) & 0xffU);
    ip_out[2] = (uint8_t)((v4 >> 16) & 0xffU);
    ip_out[3] = (uint8_t)((v4 >> 24) & 0xffU);
    *family_io = MICROS_NET_FW_AF_IPV4;
    *pfx_out = (uint8_t)pfx;
    return true;
}

static bool ctl_parse_port_range(
    const char *s,
    size_t len,
    uint16_t *min_out,
    uint16_t *max_out
)
{
    *min_out = 0U;
    *max_out = 0U;
    if (ctl_tok_eq(s, len, "any")) {
        return true;
    }
    size_t colon = len;

    for (size_t i = 0U; i < len; ++i) {
        if (s[i] == ':') {
            colon = i;
            break;
        }
    }
    uint32_t lo = 0U;
    uint32_t hi = 0U;

    if (!ctl_parse_u32(s, colon, 65535U, &lo) || lo == 0U) {
        return false;
    }
    if (colon == len) {
        hi = lo;
    } else if (!ctl_parse_u32(s + colon + 1U, len - colon - 1U, 65535U, &hi) || hi < lo) {
        return false;
    }
    *min_out = (uint16_t)lo;
    *max_out = (uint16_t)hi;
    return true;
}

static bool ctl_parse_fw_flags(const char *s, size_t len, uint32_t *flags_out)
{
    *flags_out = 0U;
    if (ctl_tok_eq(s, len, "none")) {
        return true;
    }
    size_t p = 0U;

    while (p < len) {
        size_t start = p;

        while (p < len && s[p] != ',') {
            ++p;
        }
        size_t tlen = p - start;

        if (ctl_tok_eq(s + start, tlen, "syn")) {
            *flags_out |= MICROS_NET_FW_RULE_TCP_SYN;
        } else if (ctl_tok_eq(s + start, tlen, "nostate")) {
            *flags_out |= MICROS_NET_FW_RULE_NOSTATE;
        } else {
            return false;
        }
        if (p < len) {
            ++p;
            if (p == len) {
                return false;
            }
        }
    }
    return true;
}

bool vfs_net_ctl_parse(
    const char *buf,
    size_t len,
    struct micros_net_config_req *out
)
{
    if (buf == NULL || out == NULL || len == 0U || len > 256U) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        if (buf[i] == '\0') {
            return false;
        }
    }
    while (len > 0U && (buf[len - 1U] == '\n' || buf[len - 1U] == '\r')) {
        --len;
    }
    if (len == 0U) {
        return false;
    }

    vfs_zero_bytes(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;

    size_t pos = 0U;
    const char *t0 = NULL;
    size_t l0 = 0U;

    if (!ctl_next_tok(buf, len, &pos, &t0, &l0)) {
        return false;
    }

    if (ctl_tok_eq(t0, l0, "crash")) {
        if (!ctl_at_end(buf, len, pos)) {
            return false;
        }
        out->cmd = MICROS_NET_CFG_INJECT_FAULT;
        return true;
    }

    /* iface <name> <up|down|addr <ip>|mask <mask>|mtu <n>|dns <ip>>... */
    if (ctl_tok_eq(t0, l0, "iface")) {
        const char *tif = NULL;
        size_t lif = 0U;

        if (!ctl_next_tok(buf, len, &pos, &tif, &lif)
            || !ctl_parse_iface_or_name(tif, lif, false, &out->u8_a, out->ifname)) {
            return false;
        }
        out->cmd = MICROS_NET_CFG_IFACE_SET;
        const char *tk = NULL;
        size_t lk = 0U;

        while (ctl_next_tok(buf, len, &pos, &tk, &lk)) {
            if (ctl_tok_eq(tk, lk, "up")) {
                out->flags |= MICROS_NET_IFACE_SET_LINK_UP;
                out->u8_b = 1U;
            } else if (ctl_tok_eq(tk, lk, "down")) {
                out->flags |= MICROS_NET_IFACE_SET_LINK_UP;
                out->u8_b = 0U;
            } else if (ctl_tok_eq(tk, lk, "addr")) {
                const char *tv = NULL;
                size_t lv = 0U;

                if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_parse_ipv4(tv, lv, &out->ipv4_a)) {
                    return false;
                }
                out->flags |= MICROS_NET_IFACE_SET_IPV4;
            } else if (ctl_tok_eq(tk, lk, "mask")) {
                const char *tv = NULL;
                size_t lv = 0U;

                if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_parse_ipv4(tv, lv, &out->ipv4_b)) {
                    return false;
                }
                out->flags |= MICROS_NET_IFACE_SET_NETMASK;
            } else if (ctl_tok_eq(tk, lk, "mtu")) {
                const char *tv = NULL;
                size_t lv = 0U;

                if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_parse_u32(tv, lv, 65535U, &out->mtu)) {
                    return false;
                }
                out->flags |= MICROS_NET_IFACE_SET_MTU;
            } else if (ctl_tok_eq(tk, lk, "dns")) {
                const char *tv = NULL;
                size_t lv = 0U;

                if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_parse_ipv4(tv, lv, &out->ipv4_c)) {
                    return false;
                }
                out->flags |= MICROS_NET_IFACE_SET_DNS;
            } else {
                return false;
            }
        }
        return out->flags != 0U;
    }

    /* route add <dest> <mask> <gw> <metric> <iface> | route del <dest> <mask> [<gw>] */
    if (ctl_tok_eq(t0, l0, "route")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "add")) {
            const char *td = NULL, *tm = NULL, *tg = NULL, *tmet = NULL, *tif = NULL;
            size_t ld = 0U, lm = 0U, lg = 0U, lmet = 0U, lif = 0U;

            if (
                !ctl_next_tok(buf, len, &pos, &td, &ld)
                || !ctl_next_tok(buf, len, &pos, &tm, &lm)
                || !ctl_next_tok(buf, len, &pos, &tg, &lg)
                || !ctl_next_tok(buf, len, &pos, &tmet, &lmet)
                || !ctl_next_tok(buf, len, &pos, &tif, &lif)
                || !ctl_at_end(buf, len, pos)
            ) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_ROUTE_ADD;
            return ctl_parse_ipv4(td, ld, &out->ipv4_a)
                && ctl_parse_ipv4(tm, lm, &out->ipv4_b)
                && ctl_parse_ipv4(tg, lg, &out->ipv4_c)
                && ctl_parse_u32(tmet, lmet, UINT16_MAX, &out->id_or_pos)
                && ctl_parse_iface_or_name(tif, lif, true, &out->u8_a, out->ifname);
        }
        if (ctl_tok_eq(sub, lsub, "del")) {
            const char *td = NULL, *tm = NULL, *tg = NULL;
            size_t ld = 0U, lm = 0U, lg = 0U;

            if (!ctl_next_tok(buf, len, &pos, &td, &ld) || !ctl_next_tok(buf, len, &pos, &tm, &lm)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_ROUTE_DEL;
            if (!ctl_parse_ipv4(td, ld, &out->ipv4_a) || !ctl_parse_ipv4(tm, lm, &out->ipv4_b)) {
                return false;
            }
            if (ctl_next_tok(buf, len, &pos, &tg, &lg)) {
                if (!ctl_at_end(buf, len, pos) || !ctl_parse_ipv4(tg, lg, &out->ipv4_c)) {
                    return false;
                }
                out->flags |= MICROS_NET_ROUTE_DEL_MATCH_GW;
            }
            return true;
        }
        return false;
    }

    /* arp set <ip> <mac> | arp del <ip> | arp flush [all] */
    if (ctl_tok_eq(t0, l0, "arp")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "set")) {
            const char *tip = NULL, *tmac = NULL;
            size_t lip = 0U, lmac = 0U;

            if (
                !ctl_next_tok(buf, len, &pos, &tip, &lip)
                || !ctl_next_tok(buf, len, &pos, &tmac, &lmac)
                || !ctl_at_end(buf, len, pos)
            ) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_ARP_SET;
            return ctl_parse_ipv4(tip, lip, &out->ipv4_a) && ctl_parse_mac(tmac, lmac, out->ip_a);
        }
        if (ctl_tok_eq(sub, lsub, "del")) {
            const char *tip = NULL;
            size_t lip = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tip, &lip) || !ctl_at_end(buf, len, pos)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_ARP_DEL;
            return ctl_parse_ipv4(tip, lip, &out->ipv4_a);
        }
        if (ctl_tok_eq(sub, lsub, "flush")) {
            const char *ta = NULL;
            size_t la = 0U;

            out->cmd = MICROS_NET_CFG_ARP_FLUSH;
            if (ctl_next_tok(buf, len, &pos, &ta, &la)) {
                if (!ctl_tok_eq(ta, la, "all") || !ctl_at_end(buf, len, pos)) {
                    return false;
                }
                out->flags = MICROS_NET_ARP_FLUSH_ALL;
            }
            return true;
        }
        return false;
    }

    /* fw <enable|disable|skip-lo|policy|add|del|flush|zero|ct-flush> ... */
    if (ctl_tok_eq(t0, l0, "fw")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "enable")) {
            if (!ctl_at_end(buf, len, pos)) return false;
            out->cmd = MICROS_NET_CFG_FW_SET_STATE;
            out->flags = MICROS_NET_FW_SET_ENABLED;
            out->u8_a = 1U;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "disable")) {
            if (!ctl_at_end(buf, len, pos)) return false;
            out->cmd = MICROS_NET_CFG_FW_SET_STATE;
            out->flags = MICROS_NET_FW_SET_ENABLED;
            out->u8_a = 0U;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "skip-lo")) {
            const char *tv = NULL;
            size_t lv = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_at_end(buf, len, pos)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_FW_SET_STATE;
            out->flags = MICROS_NET_FW_SET_SKIP_LO;
            if (ctl_tok_eq(tv, lv, "1") || ctl_tok_eq(tv, lv, "on")) {
                out->u8_d = 1U;
                return true;
            }
            if (ctl_tok_eq(tv, lv, "0") || ctl_tok_eq(tv, lv, "off")) {
                out->u8_d = 0U;
                return true;
            }
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "policy")) {
            const char *td = NULL, *ta = NULL;
            size_t ld = 0U, la = 0U;
            uint8_t act = 0U;

            if (
                !ctl_next_tok(buf, len, &pos, &td, &ld)
                || !ctl_next_tok(buf, len, &pos, &ta, &la)
                || !ctl_at_end(buf, len, pos)
                || !ctl_parse_action(ta, la, &act)
            ) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_FW_SET_STATE;
            if (ctl_tok_eq(td, ld, "in")) {
                out->flags = MICROS_NET_FW_SET_IN_POLICY;
                out->u8_b = act;
                return true;
            }
            if (ctl_tok_eq(td, ld, "out")) {
                out->flags = MICROS_NET_FW_SET_OUT_POLICY;
                out->u8_c = act;
                return true;
            }
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "add")) {
            /* fw add <pos> <dir> <act> <af> <proto> <iface> <src> <dst> <sport> <dport> <flags> */
            const char *t[11];
            size_t l[11];

            for (size_t i = 0U; i < 11U; ++i) {
                if (!ctl_next_tok(buf, len, &pos, &t[i], &l[i])) {
                    return false;
                }
            }
            if (!ctl_at_end(buf, len, pos)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_FW_RULE_ADD;
            if (!ctl_parse_u32(t[0], l[0], MICROS_NET_FW_RULE_CAPACITY + 1U, &out->id_or_pos)) {
                return false;
            }
            if (ctl_tok_eq(t[1], l[1], "in")) {
                out->u8_a = MICROS_NET_FW_DIR_IN;
            } else if (ctl_tok_eq(t[1], l[1], "out")) {
                out->u8_a = MICROS_NET_FW_DIR_OUT;
            } else {
                return false;
            }
            if (!ctl_parse_action(t[2], l[2], &out->u8_b)) {
                return false;
            }
            if (ctl_tok_eq(t[3], l[3], "any")) {
                out->u8_c = MICROS_NET_FW_AF_ANY;
            } else if (ctl_tok_eq(t[3], l[3], "ipv4")) {
                out->u8_c = MICROS_NET_FW_AF_IPV4;
            } else if (ctl_tok_eq(t[3], l[3], "ipv6")) {
                out->u8_c = MICROS_NET_FW_AF_IPV6;
            } else {
                return false;
            }
            if (ctl_tok_eq(t[4], l[4], "any")) {
                out->u8_d = 0U;
            } else if (ctl_tok_eq(t[4], l[4], "icmp")) {
                out->u8_d = MICROS_VFS_IPPROTO_ICMP;
            } else if (ctl_tok_eq(t[4], l[4], "tcp")) {
                out->u8_d = MICROS_VFS_IPPROTO_TCP;
            } else if (ctl_tok_eq(t[4], l[4], "udp")) {
                out->u8_d = MICROS_VFS_IPPROTO_UDP;
            } else if (ctl_tok_eq(t[4], l[4], "icmpv6")) {
                out->u8_d = MICROS_VFS_IPPROTO_ICMPV6;
            } else {
                return false;
            }
            if (!ctl_parse_iface_or_name(t[5], l[5], true, &out->u8_e, out->ifname)) {
                return false;
            }
            if (
                !ctl_parse_cidr(t[6], l[6], &out->u8_c, out->ip_a, &out->u8_f)
                || !ctl_parse_cidr(t[7], l[7], &out->u8_c, out->ip_b, &out->u8_g)
                || !ctl_parse_port_range(t[8], l[8], &out->u16_a, &out->u16_b)
                || !ctl_parse_port_range(t[9], l[9], &out->u16_c, &out->u16_d)
                || !ctl_parse_fw_flags(t[10], l[10], &out->flags)
            ) {
                return false;
            }
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "del")) {
            const char *tid = NULL;
            size_t lid = 0U;

            if (
                !ctl_next_tok(buf, len, &pos, &tid, &lid)
                || !ctl_at_end(buf, len, pos)
                || !ctl_parse_u32(tid, lid, UINT32_MAX, &out->id_or_pos)
                || out->id_or_pos == 0U
            ) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_FW_RULE_DEL;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "flush")) {
            if (!ctl_at_end(buf, len, pos)) return false;
            out->cmd = MICROS_NET_CFG_FW_FLUSH;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "zero")) {
            if (!ctl_at_end(buf, len, pos)) return false;
            out->cmd = MICROS_NET_CFG_FW_ZERO;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "ct-flush")) {
            if (!ctl_at_end(buf, len, pos)) return false;
            out->cmd = MICROS_NET_CFG_CT_FLUSH;
            return true;
        }
        return false;
    }

    /* wg <iface|entropy|ipv6|peer|psk|allow|del|flush> ... */
    if (ctl_tok_eq(t0, l0, "wg")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "iface")) {
            out->cmd = MICROS_NET_CFG_WG_SET_IFACE;
            const char *tk = NULL;
            size_t lk = 0U;

            while (ctl_next_tok(buf, len, &pos, &tk, &lk)) {
                if (ctl_tok_eq(tk, lk, "privkey")) {
                    const char *tv = NULL;
                    size_t lv = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_b64_32(tv, lv, out->key_a)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_WG_IFACE_SET_PRIVKEY;
                } else if (ctl_tok_eq(tk, lk, "port")) {
                    const char *tv = NULL;
                    size_t lv = 0U;
                    uint32_t port = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_u32(tv, lv, 65535U, &port)
                        || port == 0U) {
                        return false;
                    }
                    out->u16_a = (uint16_t)port;
                    out->flags |= MICROS_NET_WG_IFACE_SET_PORT;
                } else {
                    return false;
                }
            }
            return out->flags != 0U;
        }
        if (ctl_tok_eq(sub, lsub, "entropy")) {
            const char *tv = NULL;
            size_t lv = 0U;
            uint8_t raw[32];

            if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                || !ctl_at_end(buf, len, pos)
                || !ctl_parse_b64_32(tv, lv, raw)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_WG_SET_IFACE;
            out->flags = MICROS_NET_WG_IFACE_SET_ENTROPY;
            for (size_t i = 0U; i < 16U; ++i) {
                out->ip_a[i] = raw[i];
                out->ip_b[i] = raw[16U + i];
            }
            ctl_zero_secret(raw, sizeof(raw));
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "ipv6")) {
            const char *tv = NULL;
            size_t lv = 0U;
            uint8_t fam = MICROS_NET_FW_AF_IPV6;

            if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                || !ctl_at_end(buf, len, pos)
                || ctl_tok_eq(tv, lv, "any")
                || !ctl_parse_cidr(tv, lv, &fam, out->ip_a, &out->u8_a)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_WG_SET_IFACE;
            out->flags = MICROS_NET_WG_IFACE_SET_IPV6;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "peer")) {
            const char *tpub = NULL;
            size_t lpub = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tpub, &lpub)
                || !ctl_parse_b64_32(tpub, lpub, out->key_a)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_WG_SET_PEER;
            const char *tk = NULL;
            size_t lk = 0U;

            while (ctl_next_tok(buf, len, &pos, &tk, &lk)) {
                if (ctl_tok_eq(tk, lk, "endpoint")) {
                    const char *tv = NULL;
                    size_t lv = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_endpoint(tv, lv, &out->u8_a, out->ip_a, &out->u16_a)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_WG_PEER_SET_ENDPOINT;
                } else if (ctl_tok_eq(tk, lk, "keepalive")) {
                    const char *tv = NULL;
                    size_t lv = 0U;
                    uint32_t ka = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_u32(tv, lv, 65535U, &ka)) {
                        return false;
                    }
                    out->u16_b = (uint16_t)ka;
                    out->flags |= MICROS_NET_WG_PEER_SET_KEEPALIVE;
                } else if (ctl_tok_eq(tk, lk, "replace-allowed")) {
                    out->flags |= MICROS_NET_WG_PEER_REPLACE_ALLOWED;
                } else if (ctl_tok_eq(tk, lk, "initiate")) {
                    out->flags |= MICROS_NET_WG_PEER_INITIATE;
                } else {
                    return false;
                }
            }
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "psk")) {
            const char *tpub = NULL, *tpsk = NULL;
            size_t lpub = 0U, lpsk = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tpub, &lpub)
                || !ctl_next_tok(buf, len, &pos, &tpsk, &lpsk)
                || !ctl_at_end(buf, len, pos)
                || !ctl_parse_b64_32(tpub, lpub, out->key_a)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_WG_SET_PEER_PSK;
            if (ctl_tok_eq(tpsk, lpsk, "none")) {
                return true;
            }
            uint8_t raw[32];

            if (!ctl_parse_b64_32(tpsk, lpsk, raw)) {
                return false;
            }
            for (size_t i = 0U; i < 16U; ++i) {
                out->ip_a[i] = raw[i];
                out->ip_b[i] = raw[16U + i];
            }
            ctl_zero_secret(raw, sizeof(raw));
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "allow")) {
            const char *tpub = NULL, *tcidr = NULL;
            size_t lpub = 0U, lcidr = 0U;
            uint8_t fam = MICROS_NET_FW_AF_ANY;

            if (!ctl_next_tok(buf, len, &pos, &tpub, &lpub)
                || !ctl_next_tok(buf, len, &pos, &tcidr, &lcidr)
                || !ctl_at_end(buf, len, pos)
                || !ctl_parse_b64_32(tpub, lpub, out->key_a)
                || ctl_tok_eq(tcidr, lcidr, "any")
                || !ctl_parse_cidr(tcidr, lcidr, &fam, out->ip_a, &out->u8_b)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
            out->u8_a = (fam == MICROS_NET_FW_AF_IPV6) ? 6U : 4U;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "del")) {
            const char *tpub = NULL;
            size_t lpub = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tpub, &lpub)
                || !ctl_at_end(buf, len, pos)
                || !ctl_parse_b64_32(tpub, lpub, out->key_a)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_WG_DEL_PEER;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "flush")) {
            if (!ctl_at_end(buf, len, pos)) return false;
            out->cmd = MICROS_NET_CFG_WG_FLUSH;
            return true;
        }
        return false;
    }

    /* veth add <name_a> <name_b> [netns <ns_b>] | veth del <name> | veth set <name> ... */
    if (ctl_tok_eq(t0, l0, "veth")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "add")) {
            const char *ta = NULL, *tb = NULL, *tk = NULL, *tv = NULL;
            size_t la = 0U, lb = 0U, lk = 0U, lv = 0U;
            char name_a[MICROS_NET_IFNAME_MAX];
            char name_b[MICROS_NET_IFNAME_MAX];
            uint32_t ns_b = 0U;

            if (!ctl_next_tok(buf, len, &pos, &ta, &la)
                || !ctl_next_tok(buf, len, &pos, &tb, &lb)
                || !ctl_copy_ifname(ta, la, name_a)
                || !ctl_copy_ifname(tb, lb, name_b)) {
                return false;
            }
            if (ctl_next_tok(buf, len, &pos, &tk, &lk)) {
                if (!ctl_tok_eq(tk, lk, "netns")
                    || !ctl_next_tok(buf, len, &pos, &tv, &lv)
                    || !ctl_parse_u32(tv, lv, MICROS_NET_NS_MAX - 1U, &ns_b)
                    || !ctl_at_end(buf, len, pos)) {
                    return false;
                }
            }
            out->cmd = MICROS_NET_CFG_VETH_ADD;
            out->u8_a = 0U;
            out->u8_b = (uint8_t)ns_b;
            vfs_copy_bytes(&out->key_a[0], name_a, la + 1U);
            vfs_copy_bytes(&out->key_a[16], name_b, lb + 1U);
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "del")) {
            const char *tn = NULL;
            size_t ln = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tn, &ln)
                || !ctl_at_end(buf, len, pos)
                || !ctl_copy_ifname(tn, ln, out->ifname)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_VETH_DEL;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "set")) {
            const char *tn = NULL;
            size_t ln = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tn, &ln)
                || !ctl_copy_ifname(tn, ln, out->ifname)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_VETH_SET;
            const char *tk = NULL;
            size_t lk = 0U;

            while (ctl_next_tok(buf, len, &pos, &tk, &lk)) {
                if (ctl_tok_eq(tk, lk, "up")) {
                    out->flags |= MICROS_NET_VETH_SET_LINK_UP;
                    out->u8_a = 1U;
                } else if (ctl_tok_eq(tk, lk, "down")) {
                    out->flags |= MICROS_NET_VETH_SET_LINK_UP;
                    out->u8_a = 0U;
                } else if (ctl_tok_eq(tk, lk, "ip")) {
                    const char *tv = NULL;
                    size_t lv = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_ipv4_cidr(tv, lv, &out->ipv4_a, &out->u8_b)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_VETH_SET_IPV4;
                } else if (ctl_tok_eq(tk, lk, "delip")) {
                    out->flags |= MICROS_NET_VETH_DEL_IPV4;
                } else if (ctl_tok_eq(tk, lk, "ip6")) {
                    const char *tv = NULL;
                    size_t lv = 0U;
                    uint8_t fam = MICROS_NET_FW_AF_IPV6;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || ctl_tok_eq(tv, lv, "any")
                        || !ctl_parse_cidr(tv, lv, &fam, out->ip_a, &out->u8_d)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_VETH_SET_IPV6;
                } else if (ctl_tok_eq(tk, lk, "delip6")) {
                    out->flags |= MICROS_NET_VETH_DEL_IPV6;
                } else if (ctl_tok_eq(tk, lk, "mtu")) {
                    const char *tv = NULL;
                    size_t lv = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_u32(tv, lv, 65535U, &out->mtu)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_VETH_SET_MTU;
                } else if (ctl_tok_eq(tk, lk, "netns")) {
                    const char *tv = NULL;
                    size_t lv = 0U;
                    uint32_t ns_val = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_u32(tv, lv, MICROS_NET_NS_MAX - 1U, &ns_val)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_VETH_SET_NETNS;
                    out->u8_c = (uint8_t)ns_val;
                } else if (ctl_tok_eq(tk, lk, "master")) {
                    const char *tv = NULL;
                    size_t lv = 0U;
                    char br_name[MICROS_NET_IFNAME_MAX];

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_copy_ifname(tv, lv, br_name)) {
                        return false;
                    }
                    vfs_copy_bytes(&out->key_a[0], br_name, lv + 1U);
                    out->flags |= MICROS_NET_VETH_SET_MASTER;
                } else if (ctl_tok_eq(tk, lk, "nomaster")) {
                    out->flags |= MICROS_NET_VETH_DEL_MASTER;
                } else {
                    return false;
                }
            }
            return out->flags != 0U;
        }
        return false;
    }

    /* bridge add <name> | bridge del <name> | bridge set <name> [up|down|ip <cidr>|delip|ip6 <cidr>|delip6|mtu <n>] */
    if (ctl_tok_eq(t0, l0, "bridge")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "add") || ctl_tok_eq(sub, lsub, "del")) {
            const char *tn = NULL;
            size_t ln = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tn, &ln)
                || !ctl_at_end(buf, len, pos)
                || !ctl_copy_ifname(tn, ln, out->ifname)) {
                return false;
            }
            out->cmd = ctl_tok_eq(sub, lsub, "add")
                ? MICROS_NET_CFG_BRIDGE_ADD : MICROS_NET_CFG_BRIDGE_DEL;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "set")) {
            const char *tn = NULL;
            size_t ln = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tn, &ln)
                || !ctl_copy_ifname(tn, ln, out->ifname)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_BRIDGE_SET;
            const char *tk = NULL;
            size_t lk = 0U;

            while (ctl_next_tok(buf, len, &pos, &tk, &lk)) {
                if (ctl_tok_eq(tk, lk, "up")) {
                    out->flags |= MICROS_NET_VETH_SET_LINK_UP;
                    out->u8_a = 1U;
                } else if (ctl_tok_eq(tk, lk, "down")) {
                    out->flags |= MICROS_NET_VETH_SET_LINK_UP;
                    out->u8_a = 0U;
                } else if (ctl_tok_eq(tk, lk, "ip")) {
                    const char *tv = NULL;
                    size_t lv = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_ipv4_cidr(tv, lv, &out->ipv4_a, &out->u8_b)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_VETH_SET_IPV4;
                } else if (ctl_tok_eq(tk, lk, "delip")) {
                    out->flags |= MICROS_NET_VETH_DEL_IPV4;
                } else if (ctl_tok_eq(tk, lk, "ip6")) {
                    const char *tv = NULL;
                    size_t lv = 0U;
                    uint8_t fam = MICROS_NET_FW_AF_IPV6;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || ctl_tok_eq(tv, lv, "any")
                        || !ctl_parse_cidr(tv, lv, &fam, out->ip_a, &out->u8_d)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_VETH_SET_IPV6;
                } else if (ctl_tok_eq(tk, lk, "delip6")) {
                    out->flags |= MICROS_NET_VETH_DEL_IPV6;
                } else if (ctl_tok_eq(tk, lk, "mtu")) {
                    const char *tv = NULL;
                    size_t lv = 0U;

                    if (!ctl_next_tok(buf, len, &pos, &tv, &lv)
                        || !ctl_parse_u32(tv, lv, 65535U, &out->mtu)) {
                        return false;
                    }
                    out->flags |= MICROS_NET_VETH_SET_MTU;
                } else {
                    return false;
                }
            }
            return out->flags != 0U;
        }
        return false;
    }

    /* route6 add <dest>/<pfx> <gw> <metric> <iface> | route6 del <dest>/<pfx> [<gw>] */
    if (ctl_tok_eq(t0, l0, "route6")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "add")) {
            const char *td = NULL, *tg = NULL, *tm = NULL, *ti = NULL;
            size_t ld = 0U, lg = 0U, lm = 0U, li = 0U;
            uint8_t fam = MICROS_NET_FW_AF_IPV6;

            if (!ctl_next_tok(buf, len, &pos, &td, &ld)
                || !ctl_next_tok(buf, len, &pos, &tg, &lg)
                || !ctl_next_tok(buf, len, &pos, &tm, &lm)
                || !ctl_next_tok(buf, len, &pos, &ti, &li)
                || !ctl_at_end(buf, len, pos)) {
                return false;
            }
            if (ctl_tok_eq(td, ld, "default") || ctl_tok_eq(td, ld, "::/0")) {
                vfs_zero_bytes(out->ip_a, 16U);
                out->u8_b = 0U;
            } else if (ctl_tok_eq(td, ld, "any")
                       || !ctl_parse_cidr(td, ld, &fam, out->ip_a, &out->u8_b)) {
                return false;
            }
            if (!ctl_tok_eq(tg, lg, "::") && !ctl_tok_eq(tg, lg, "none")) {
                if (!ctl_parse_ipv6(tg, lg, out->ip_b)) {
                    return false;
                }
            }
            if (!ctl_parse_u32(tm, lm, 65535U, &out->id_or_pos)
                || !ctl_parse_iface_or_name(ti, li, true, &out->u8_a, out->ifname)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_ROUTE6_ADD;
            return true;
        }
        if (ctl_tok_eq(sub, lsub, "del")) {
            const char *td = NULL, *tg = NULL;
            size_t ld = 0U, lg = 0U;
            uint8_t fam = MICROS_NET_FW_AF_IPV6;

            if (!ctl_next_tok(buf, len, &pos, &td, &ld)) {
                return false;
            }
            if (ctl_tok_eq(td, ld, "default") || ctl_tok_eq(td, ld, "::/0")) {
                vfs_zero_bytes(out->ip_a, 16U);
                out->u8_b = 0U;
            } else if (ctl_tok_eq(td, ld, "any")
                       || !ctl_parse_cidr(td, ld, &fam, out->ip_a, &out->u8_b)) {
                return false;
            }
            if (ctl_next_tok(buf, len, &pos, &tg, &lg)) {
                if (!ctl_at_end(buf, len, pos) || !ctl_parse_ipv6(tg, lg, out->ip_b)) {
                    return false;
                }
                out->flags = MICROS_NET_ROUTE_DEL_MATCH_GW;
            }
            out->cmd = MICROS_NET_CFG_ROUTE6_DEL;
            return true;
        }
        return false;
    }

    /* nat forward {on|off} | nat forward6 {on|off} | nat masq {on|off} | ... */
    if (ctl_tok_eq(t0, l0, "nat")) {
        const char *sub = NULL;
        size_t lsub = 0U;

        if (!ctl_next_tok(buf, len, &pos, &sub, &lsub)) {
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "forward6")) {
            const char *tv = NULL;
            size_t lv = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_at_end(buf, len, pos)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_NAT_SET;
            out->flags = MICROS_NET_NAT_SET_FORWARD6;
            if (ctl_tok_eq(tv, lv, "on") || ctl_tok_eq(tv, lv, "1")) {
                out->u8_c = 1U;
                return true;
            }
            if (ctl_tok_eq(tv, lv, "off") || ctl_tok_eq(tv, lv, "0")) {
                out->u8_c = 0U;
                return true;
            }
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "forward")) {
            const char *tv = NULL;
            size_t lv = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_at_end(buf, len, pos)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_NAT_SET;
            out->flags = MICROS_NET_NAT_SET_FORWARD;
            if (ctl_tok_eq(tv, lv, "on") || ctl_tok_eq(tv, lv, "1")) {
                out->u8_a = 1U;
                return true;
            }
            if (ctl_tok_eq(tv, lv, "off") || ctl_tok_eq(tv, lv, "0")) {
                out->u8_a = 0U;
                return true;
            }
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "masq")) {
            const char *tv = NULL;
            size_t lv = 0U;

            if (!ctl_next_tok(buf, len, &pos, &tv, &lv) || !ctl_at_end(buf, len, pos)) {
                return false;
            }
            out->cmd = MICROS_NET_CFG_NAT_SET;
            out->flags = MICROS_NET_NAT_SET_MASQ;
            if (ctl_tok_eq(tv, lv, "on") || ctl_tok_eq(tv, lv, "1")) {
                out->u8_b = 1U;
                return true;
            }
            if (ctl_tok_eq(tv, lv, "off") || ctl_tok_eq(tv, lv, "0")) {
                out->u8_b = 0U;
                return true;
            }
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "dnat")) {
            const char *act = NULL;
            size_t lact = 0U;

            if (!ctl_next_tok(buf, len, &pos, &act, &lact)) {
                return false;
            }
            if (ctl_tok_eq(act, lact, "add")) {
                const char *tp = NULL, *te = NULL, *td = NULL;
                size_t lp = 0U, le = 0U, ld = 0U;
                uint32_t ep = 0U;

                if (!ctl_next_tok(buf, len, &pos, &tp, &lp)
                    || !ctl_next_tok(buf, len, &pos, &te, &le)
                    || !ctl_next_tok(buf, len, &pos, &td, &ld)
                    || !ctl_at_end(buf, len, pos)) {
                    return false;
                }
                if (ctl_tok_eq(tp, lp, "tcp")) {
                    out->u8_a = MICROS_VFS_IPPROTO_TCP;
                } else if (ctl_tok_eq(tp, lp, "udp")) {
                    out->u8_a = MICROS_VFS_IPPROTO_UDP;
                } else {
                    return false;
                }
                if (!ctl_parse_u32(te, le, 65535U, &ep) || ep == 0U
                    || !ctl_parse_ipv4_port(td, ld, &out->ipv4_a, &out->u16_b)) {
                    return false;
                }
                out->cmd = MICROS_NET_CFG_NAT_DNAT_ADD;
                out->u16_a = (uint16_t)ep;
                return true;
            }
            if (ctl_tok_eq(act, lact, "del")) {
                const char *ti = NULL;
                size_t li = 0U;

                if (!ctl_next_tok(buf, len, &pos, &ti, &li)
                    || !ctl_at_end(buf, len, pos)
                    || !ctl_parse_u32(ti, li, 255U, &out->id_or_pos)
                    || out->id_or_pos == 0U) {
                    return false;
                }
                out->cmd = MICROS_NET_CFG_NAT_DNAT_DEL;
                return true;
            }
            return false;
        }
        if (ctl_tok_eq(sub, lsub, "flush")) {
            const char *tk = NULL;
            size_t lk = 0U;

            out->cmd = MICROS_NET_CFG_NAT_FLUSH;
            if (!ctl_next_tok(buf, len, &pos, &tk, &lk)) {
                out->flags = MICROS_NET_NAT_FLUSH_RULES | MICROS_NET_NAT_FLUSH_ENTRIES;
                return true;
            }
            if (!ctl_at_end(buf, len, pos)) {
                return false;
            }
            if (ctl_tok_eq(tk, lk, "all")) {
                out->flags = MICROS_NET_NAT_FLUSH_RULES | MICROS_NET_NAT_FLUSH_ENTRIES;
                return true;
            }
            if (ctl_tok_eq(tk, lk, "rules")) {
                out->flags = MICROS_NET_NAT_FLUSH_RULES;
                return true;
            }
            if (ctl_tok_eq(tk, lk, "entries")) {
                out->flags = MICROS_NET_NAT_FLUSH_ENTRIES;
                return true;
            }
            return false;
        }
        return false;
    }

    return false;
}
