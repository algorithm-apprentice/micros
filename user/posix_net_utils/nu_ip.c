#define _POSIX_C_SOURCE 200809L

#include "user/posix_net_utils/nu_core.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __riscv
#include <sched.h>
int (*nu_setns_fn)(int ns_id, int nstype) = setns;
#else
#ifndef CLONE_NEWNET
#define CLONE_NEWNET 0x40000000
#endif
static int nu_host_stub_setns(int ns_id, int nstype)
{
    (void)ns_id;
    (void)nstype;
    errno = ENOSYS;
    return -1;
}
int (*nu_setns_fn)(int ns_id, int nstype) = nu_host_stub_setns;
#endif
int (*nu_execvp_fn)(const char *file, char *const argv[]) = execvp;

static int ip_send_ctl_fmt(const char *fmt, ...)
{
    char cmd[256];
    va_list ap;

    va_start(ap, fmt);
    int w = vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    if (w < 0 || (size_t)w >= sizeof(cmd)) {
        (void)fprintf(stderr, "ip: control command too long\n");
        return 2;
    }
    return nu_write_proc_net_ctl("ip", cmd);
}

static unsigned ip_get_self_ns(void)
{
    size_t len = 0U;
    char *raw = nu_read_proc_net_file("netns", &len);
    unsigned self_ns = 0U;

    if (raw != NULL) {
        const char *ns_hdr = strstr(raw, "ns id=");

        if (ns_hdr != NULL) {
            (void)sscanf(ns_hdr, "ns id=%u", &self_ns);
        }
        free(raw);
    }
    return self_ns;
}

static bool ip_dev_is_veth(const char *dev)
{
    size_t len = 0U;
    char *raw = nu_read_proc_net_file("netns", &len);
    bool found = false;

    if (raw == NULL) {
        return false;
    }
    unsigned self_ns = 0U;
    const char *ns_hdr = strstr(raw, "ns id=");

    if (ns_hdr != NULL) {
        (void)sscanf(ns_hdr, "ns id=%u", &self_ns);
    }
    char needle[48];
    int nw = snprintf(needle, sizeof(needle), " name=%s ns=%u ", dev, self_ns);

    if (nw > 0 && (size_t)nw < sizeof(needle) && strstr(raw, needle) != NULL) {
        found = true;
    }
    free(raw);
    return found;
}

static bool ip_dev_is_bridge(const char *dev)
{
    size_t len = 0U;
    char *raw = nu_read_proc_net_file("bridge", &len);
    bool found = false;

    if (raw == NULL) {
        return false;
    }
    unsigned self_ns = ip_get_self_ns();
    char needle[48];
    int nw = snprintf(needle, sizeof(needle), " name=%s ns=%u ", dev, self_ns);

    if (nw > 0 && (size_t)nw < sizeof(needle) && strstr(raw, needle) != NULL) {
        found = true;
    }
    free(raw);
    return found;
}

static void ip_usage(void)
{
    (void)fprintf(
        stderr,
        "usage: ip [-6] <link|addr|route|bridge|netns|nat> ...\n"
        "  ip link [show]\n"
        "  ip link add <name> type veth peer name <peer> [netns <id>]\n"
        "  ip link add <name> type bridge\n"
        "  ip link del <name>\n"
        "  ip link set [dev] <name> [up|down] [mtu <n>] [netns <id>] [master <br>|nomaster]\n"
        "  ip addr [show]\n"
        "  ip addr add <ip>/<prefix> dev <name>\n"
        "  ip addr del <ip>/<prefix> dev <name>\n"
        "  ip [-6] route [show]\n"
        "  ip [-6] route add {<dest>[/<pfx>]|default} [via <gw>] [dev <name>] [metric <m>]\n"
        "  ip [-6] route del {<dest>[/<pfx>]|default} [via <gw>]\n"
        "  ip bridge [show]\n"
        "  ip netns [list|show]\n"
        "  ip netns exec <id> <cmd> [args...]\n"
        "  ip nat [show|forward {on|off}|forward6 {on|off}|masq {on|off}|dnat add {tcp|udp} <port> <ip>:<port>|dnat del <idx>|flush [all|rules|entries]]\n"
    );
}

static size_t ip_split_fields(char *line, char **fields, size_t max_fields)
{
    size_t n = 0U;
    char *p = line;

    while (*p != '\0' && n < max_fields) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        fields[n++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            ++p;
        }
        if (*p != '\0') {
            *p++ = '\0';
        }
    }
    return n;
}

static bool ip_prefix_to_mask_str(uint32_t prefix, char out[32])
{
    if (prefix > 32U) {
        return false;
    }
    uint32_t m = prefix == 0U ? 0U
        : (prefix == 32U ? UINT32_C(0xffffffff) : (UINT32_C(0xffffffff) << (32U - prefix)));

    (void)snprintf(
        out, 32U, "%u.%u.%u.%u",
        (unsigned)((m >> 24) & 0xffU),
        (unsigned)((m >> 16) & 0xffU),
        (unsigned)((m >> 8) & 0xffU),
        (unsigned)(m & 0xffU)
    );
    return true;
}

static bool ip_mask_str_to_prefix(const char *mask_str, unsigned *pfx_out)
{
    unsigned a = 0U, b = 0U, c = 0U, d = 0U;

    if (sscanf(mask_str, "%u.%u.%u.%u", &a, &b, &c, &d) != 4
        || a > 255U || b > 255U || c > 255U || d > 255U) {
        return false;
    }
    uint32_t m = ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)c << 8) | (uint32_t)d;
    unsigned pfx = 0U;

    while ((m & UINT32_C(0x80000000)) != 0U) {
        ++pfx;
        m <<= 1;
    }
    *pfx_out = pfx;
    return m == 0U;
}

static bool ip_parse_v4_cidr(const char *s, char ip_out[32], char mask_out[32], uint32_t *pfx_out)
{
    if (s == NULL || !nu_ctl_arg_is_safe(s)) {
        return false;
    }
    const char *sl = strchr(s, '/');

    if (sl == NULL) {
        size_t len = strlen(s);
        if (len == 0U || len >= 32U) {
            return false;
        }
        memcpy(ip_out, s, len + 1U);
        (void)snprintf(mask_out, 32U, "255.255.255.255");
        if (pfx_out != NULL) {
            *pfx_out = 32U;
        }
        return true;
    }
    size_t iplen = (size_t)(sl - s);
    uint32_t pfx = 0U;

    if (iplen == 0U || iplen >= 32U || !nu_parse_u32_range(sl + 1, 0U, 32U, &pfx)) {
        return false;
    }
    memcpy(ip_out, s, iplen);
    ip_out[iplen] = '\0';
    if (!ip_prefix_to_mask_str(pfx, mask_out)) {
        return false;
    }
    if (pfx_out != NULL) {
        *pfx_out = pfx;
    }
    return true;
}

static int ip_show_links_or_addrs(bool show_addrs)
{
    size_t len = 0U;
    char *raw = nu_read_proc_net_file("dev", &len);

    if (raw == NULL) {
        (void)fprintf(stderr, "ip: cannot read %s/dev: %s\n", nu_proc_net_root, strerror(errno));
        return 1;
    }
    unsigned idx = 1U;
    char *line = raw;
    bool first = true;

    while (line != NULL && *line != '\0') {
        char *nl = strchr(line, '\n');
        if (nl != NULL) {
            *nl = '\0';
        }
        if (first) {
            first = false;
        } else {
            char *f[16];
            size_t nf = ip_split_fields(line, f, 16U);

            if (nf >= 15U) {
                const char *name = f[0];
                const char *state = f[1];
                const char *mtu = f[2];
                const char *mac = f[3];
                const char *ipv4 = f[4];
                const char *mask = f[5];
                const char *ip6g = f[8];
                const char *ip6l = f[9];

                (void)printf("%u: %s: <%s> mtu %s state %s\n", idx++, name, state, mtu, state);
                (void)printf("    link/ether %s\n", mac);
                if (show_addrs) {
                    if (strcmp(ipv4, "0.0.0.0") != 0) {
                        unsigned pfx = 32U;
                        (void)ip_mask_str_to_prefix(mask, &pfx);
                        (void)printf("    inet %s/%u\n", ipv4, pfx);
                    }
                    if (strcmp(ip6g, "-") != 0) {
                        (void)printf("    inet6 %s scope global\n", ip6g);
                    }
                    if (strcmp(ip6l, "-") != 0) {
                        (void)printf("    inet6 %s scope link\n", ip6l);
                    }
                }
            }
        }
        line = (nl != NULL) ? (nl + 1) : NULL;
    }
    free(raw);
    return 0;
}

static int ip_handle_link(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "show") == 0 || strcmp(argv[2], "list") == 0) {
        return ip_show_links_or_addrs(false);
    }
    if (strcmp(argv[2], "add") == 0) {
        /* ip link add <name> type bridge */
        if (argc == 6 && strcmp(argv[4], "type") == 0 && strcmp(argv[5], "bridge") == 0) {
            if (!nu_ctl_arg_is_safe(argv[3])) {
                ip_usage();
                return 2;
            }
            return ip_send_ctl_fmt("bridge add %s\n", argv[3]);
        }
        /* ip link add <name_a> type veth peer name <name_b> [netns <id>] */
        if (argc < 8 || strcmp(argv[4], "type") != 0 || strcmp(argv[5], "veth") != 0
            || strcmp(argv[6], "peer") != 0) {
            ip_usage();
            return 2;
        }
        const char *name_a = argv[3];
        const char *name_b = NULL;
        const char *netns_str = NULL;
        int i = 7;

        if (i < argc && strcmp(argv[i], "name") == 0) {
            ++i;
        }
        if (i >= argc) {
            ip_usage();
            return 2;
        }
        name_b = argv[i++];
        if (i < argc) {
            if (i + 1 >= argc || strcmp(argv[i], "netns") != 0) {
                ip_usage();
                return 2;
            }
            netns_str = argv[i + 1];
            i += 2;
        }
        if (i != argc || !nu_ctl_arg_is_safe(name_a) || !nu_ctl_arg_is_safe(name_b)) {
            ip_usage();
            return 2;
        }
        if (netns_str != NULL) {
            uint32_t nsid = 0U;
            if (!nu_parse_u32_range(netns_str, 0U, 3U, &nsid)) {
                (void)fprintf(stderr, "ip: invalid netns '%s'\n", netns_str);
                return 2;
            }
            return ip_send_ctl_fmt("veth add %s %s netns %u\n", name_a, name_b, nsid);
        }
        return ip_send_ctl_fmt("veth add %s %s\n", name_a, name_b);
    }
    if (strcmp(argv[2], "del") == 0 || strcmp(argv[2], "delete") == 0) {
        int idx = 3;

        if (idx < argc && strcmp(argv[idx], "dev") == 0) {
            ++idx;
        }
        if (idx + 1 != argc || !nu_ctl_arg_is_safe(argv[idx])) {
            ip_usage();
            return 2;
        }
        if (ip_dev_is_bridge(argv[idx])) {
            return ip_send_ctl_fmt("bridge del %s\n", argv[idx]);
        }
        return ip_send_ctl_fmt("veth del %s\n", argv[idx]);
    }
    if (strcmp(argv[2], "set") == 0) {
        int i = 3;

        if (i < argc && strcmp(argv[i], "dev") == 0) {
            ++i;
        }
        if (i >= argc || !nu_ctl_arg_is_safe(argv[i])) {
            ip_usage();
            return 2;
        }
        const char *dev = argv[i++];
        bool use_veth_set = false;
        bool has_opt = false;
        char opts[192];
        size_t opos = 0U;

        opts[0] = '\0';
        while (i < argc) {
            if (strcmp(argv[i], "up") == 0 || strcmp(argv[i], "down") == 0) {
                int w = snprintf(opts + opos, sizeof(opts) - opos, " %s", argv[i]);
                if (w < 0 || (size_t)w >= sizeof(opts) - opos) return 2;
                opos += (size_t)w;
                has_opt = true;
                ++i;
            } else if (strcmp(argv[i], "mtu") == 0 && i + 1 < argc) {
                uint32_t mtu = 0U;
                if (!nu_parse_u32_range(argv[i + 1], 576U, 1500U, &mtu)) {
                    (void)fprintf(stderr, "ip: invalid mtu '%s'\n", argv[i + 1]);
                    return 2;
                }
                int w = snprintf(opts + opos, sizeof(opts) - opos, " mtu %u", mtu);
                if (w < 0 || (size_t)w >= sizeof(opts) - opos) return 2;
                opos += (size_t)w;
                has_opt = true;
                i += 2;
            } else if (strcmp(argv[i], "netns") == 0 && i + 1 < argc) {
                uint32_t nsid = 0U;
                if (!nu_parse_u32_range(argv[i + 1], 0U, 3U, &nsid)) {
                    (void)fprintf(stderr, "ip: invalid netns '%s'\n", argv[i + 1]);
                    return 2;
                }
                int w = snprintf(opts + opos, sizeof(opts) - opos, " netns %u", nsid);
                if (w < 0 || (size_t)w >= sizeof(opts) - opos) return 2;
                opos += (size_t)w;
                use_veth_set = true;
                has_opt = true;
                i += 2;
            } else if (strcmp(argv[i], "master") == 0 && i + 1 < argc) {
                if (!nu_ctl_arg_is_safe(argv[i + 1])) return 2;
                int w = snprintf(opts + opos, sizeof(opts) - opos, " master %s", argv[i + 1]);
                if (w < 0 || (size_t)w >= sizeof(opts) - opos) return 2;
                opos += (size_t)w;
                use_veth_set = true;
                has_opt = true;
                i += 2;
            } else if (strcmp(argv[i], "nomaster") == 0) {
                int w = snprintf(opts + opos, sizeof(opts) - opos, " nomaster");
                if (w < 0 || (size_t)w >= sizeof(opts) - opos) return 2;
                opos += (size_t)w;
                use_veth_set = true;
                has_opt = true;
                ++i;
            } else {
                ip_usage();
                return 2;
            }
        }
        if (!has_opt) {
            ip_usage();
            return 2;
        }
        if (use_veth_set) {
            return ip_send_ctl_fmt("veth set %s%s\n", dev, opts);
        }
        return ip_send_ctl_fmt("iface %s%s\n", dev, opts);
    }
    ip_usage();
    return 2;
}

static int ip_handle_addr(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "show") == 0 || strcmp(argv[2], "list") == 0) {
        return ip_show_links_or_addrs(true);
    }
    if ((strcmp(argv[2], "add") == 0 || strcmp(argv[2], "del") == 0)
        && argc == 6 && strcmp(argv[4], "dev") == 0) {
        const char *cidr = argv[3];
        const char *dev = argv[5];

        if (!nu_ctl_arg_is_safe(cidr) || !nu_ctl_arg_is_safe(dev)) {
            ip_usage();
            return 2;
        }
        bool is_del = strcmp(argv[2], "del") == 0;
        bool is_v6 = strchr(cidr, ':') != NULL;
        bool is_br = ip_dev_is_bridge(dev);

        if (is_del) {
            return ip_send_ctl_fmt(
                "%s set %s %s\n", is_br ? "bridge" : "veth", dev, is_v6 ? "delip6" : "delip"
            );
        }
        if (is_v6) {
            if (!is_br && strcmp(dev, "wg0") == 0 && !ip_dev_is_veth("wg0")) {
                return ip_send_ctl_fmt("wg ipv6 %s\n", cidr);
            }
            return ip_send_ctl_fmt("%s set %s ip6 %s\n", is_br ? "bridge" : "veth", dev, cidr);
        }
        char ip_str[32];
        char mask_str[32];
        uint32_t pfx = 0U;

        if (!ip_parse_v4_cidr(cidr, ip_str, mask_str, &pfx) || pfx == 0U) {
            (void)fprintf(stderr, "ip: invalid IPv4 CIDR '%s'\n", cidr);
            return 2;
        }
        return ip_send_ctl_fmt("iface %s addr %s mask %s\n", dev, ip_str, mask_str);
    }
    ip_usage();
    return 2;
}

static int ip_handle_route(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "show") == 0 || strcmp(argv[2], "list") == 0) {
        size_t len = 0U;
        char *raw = nu_read_proc_net_file("route", &len);

        if (raw == NULL) {
            (void)fprintf(stderr, "ip: cannot read %s/route: %s\n", nu_proc_net_root, strerror(errno));
            return 1;
        }
        char *line = raw;
        bool first = true;

        while (line != NULL && *line != '\0') {
            char *nl = strchr(line, '\n');
            if (nl != NULL) {
                *nl = '\0';
            }
            if (first) {
                first = false;
            } else {
                char *f[12];
                size_t nf = ip_split_fields(line, f, 12U);

                if (nf >= 9U) {
                    const char *iface = f[0];
                    const char *dest = f[1];
                    const char *gw = f[2];
                    const char *metric = f[6];
                    const char *mask = f[7];
                    unsigned pfx = 0U;

                    (void)ip_mask_str_to_prefix(mask, &pfx);
                    if (strcmp(dest, "0.0.0.0") == 0 && pfx == 0U) {
                        (void)printf("default");
                    } else {
                        (void)printf("%s/%u", dest, pfx);
                    }
                    if (strcmp(gw, "0.0.0.0") != 0) {
                        (void)printf(" via %s", gw);
                    }
                    (void)printf(" dev %s metric %s\n", iface, metric);
                }
            }
            line = (nl != NULL) ? (nl + 1) : NULL;
        }
        free(raw);
        return 0;
    }
    if (strcmp(argv[2], "add") == 0 && argc >= 4) {
        char dest_ip[32];
        char mask_ip[32];

        if (strcmp(argv[3], "default") == 0) {
            (void)snprintf(dest_ip, sizeof(dest_ip), "0.0.0.0");
            (void)snprintf(mask_ip, sizeof(mask_ip), "0.0.0.0");
        } else if (!ip_parse_v4_cidr(argv[3], dest_ip, mask_ip, NULL)) {
            (void)fprintf(stderr, "ip: invalid destination '%s'\n", argv[3]);
            return 2;
        }
        const char *gw = "0.0.0.0";
        const char *dev = NULL;
        uint32_t metric = 0U;
        int i = 4;

        while (i < argc) {
            if (strcmp(argv[i], "via") == 0 && i + 1 < argc) {
                gw = argv[i + 1];
                if (!nu_ctl_arg_is_safe(gw)) return 2;
                i += 2;
            } else if (strcmp(argv[i], "dev") == 0 && i + 1 < argc) {
                dev = argv[i + 1];
                if (!nu_ctl_arg_is_safe(dev)) return 2;
                i += 2;
            } else if (strcmp(argv[i], "metric") == 0 && i + 1 < argc) {
                if (!nu_parse_u32_range(argv[i + 1], 0U, 65535U, &metric)) return 2;
                i += 2;
            } else {
                ip_usage();
                return 2;
            }
        }
        if (dev == NULL) {
            dev = "any";
        }
        return ip_send_ctl_fmt("route add %s %s %s %u %s\n", dest_ip, mask_ip, gw, metric, dev);
    }
    if (strcmp(argv[2], "del") == 0 && argc >= 4) {
        char dest_ip[32];
        char mask_ip[32];

        if (strcmp(argv[3], "default") == 0) {
            (void)snprintf(dest_ip, sizeof(dest_ip), "0.0.0.0");
            (void)snprintf(mask_ip, sizeof(mask_ip), "0.0.0.0");
        } else if (!ip_parse_v4_cidr(argv[3], dest_ip, mask_ip, NULL)) {
            (void)fprintf(stderr, "ip: invalid destination '%s'\n", argv[3]);
            return 2;
        }
        const char *gw = NULL;
        int i = 4;

        while (i < argc) {
            if (strcmp(argv[i], "via") == 0 && i + 1 < argc) {
                gw = argv[i + 1];
                if (!nu_ctl_arg_is_safe(gw)) return 2;
                i += 2;
            } else if (strcmp(argv[i], "dev") == 0 && i + 1 < argc) {
                if (!nu_ctl_arg_is_safe(argv[i + 1])) return 2;
                i += 2;
            } else {
                ip_usage();
                return 2;
            }
        }
        if (gw != NULL) {
            return ip_send_ctl_fmt("route del %s %s %s\n", dest_ip, mask_ip, gw);
        }
        return ip_send_ctl_fmt("route del %s %s\n", dest_ip, mask_ip);
    }
    ip_usage();
    return 2;
}

static int ip_handle_route6(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "show") == 0 || strcmp(argv[2], "list") == 0) {
        size_t len = 0U;
        char *raw = nu_read_proc_net_file("ipv6_route", &len);

        if (raw == NULL) {
            (void)fprintf(stderr, "ip: cannot read %s/ipv6_route: %s\n", nu_proc_net_root, strerror(errno));
            return 1;
        }
        char *line = raw;
        bool first = true;

        while (line != NULL && *line != '\0') {
            char *nl = strchr(line, '\n');
            if (nl != NULL) {
                *nl = '\0';
            }
            if (first) {
                first = false;
            } else {
                char *f[10];
                size_t nf = ip_split_fields(line, f, 10U);

                if (nf >= 8U) {
                    const char *iface = f[0];
                    const char *dest = f[1];
                    const char *pfx = f[2];
                    const char *gw = f[3];
                    const char *metric = f[6];

                    if (strcmp(dest, "::") == 0 && strcmp(pfx, "0") == 0) {
                        (void)printf("default");
                    } else {
                        (void)printf("%s/%s", dest, pfx);
                    }
                    if (strcmp(gw, "::") != 0) {
                        (void)printf(" via %s", gw);
                    }
                    (void)printf(" dev %s metric %s\n", iface, metric);
                }
            }
            line = (nl != NULL) ? (nl + 1) : NULL;
        }
        free(raw);
        return 0;
    }
    if (strcmp(argv[2], "add") == 0 && argc >= 4) {
        const char *dest = argv[3];
        const char *gw = "::";
        const char *dev = "any";
        uint32_t metric = 0U;
        int i = 4;

        if (!nu_ctl_arg_is_safe(dest)) return 2;
        while (i < argc) {
            if (strcmp(argv[i], "via") == 0 && i + 1 < argc) {
                gw = argv[i + 1];
                if (!nu_ctl_arg_is_safe(gw)) return 2;
                i += 2;
            } else if (strcmp(argv[i], "dev") == 0 && i + 1 < argc) {
                dev = argv[i + 1];
                if (!nu_ctl_arg_is_safe(dev)) return 2;
                i += 2;
            } else if (strcmp(argv[i], "metric") == 0 && i + 1 < argc) {
                if (!nu_parse_u32_range(argv[i + 1], 0U, 65535U, &metric)) return 2;
                i += 2;
            } else {
                ip_usage();
                return 2;
            }
        }
        return ip_send_ctl_fmt("route6 add %s %s %u %s\n", dest, gw, metric, dev);
    }
    if (strcmp(argv[2], "del") == 0 && argc >= 4) {
        const char *dest = argv[3];
        const char *gw = NULL;
        int i = 4;

        if (!nu_ctl_arg_is_safe(dest)) return 2;
        while (i < argc) {
            if (strcmp(argv[i], "via") == 0 && i + 1 < argc) {
                gw = argv[i + 1];
                if (!nu_ctl_arg_is_safe(gw)) return 2;
                i += 2;
            } else if (strcmp(argv[i], "dev") == 0 && i + 1 < argc) {
                if (!nu_ctl_arg_is_safe(argv[i + 1])) return 2;
                i += 2;
            } else {
                ip_usage();
                return 2;
            }
        }
        if (gw != NULL) {
            return ip_send_ctl_fmt("route6 del %s %s\n", dest, gw);
        }
        return ip_send_ctl_fmt("route6 del %s\n", dest);
    }
    ip_usage();
    return 2;
}

static int ip_handle_bridge(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[2], "show") != 0 && strcmp(argv[2], "list") != 0) {
        ip_usage();
        return 2;
    }
    size_t len = 0U;
    char *raw = nu_read_proc_net_file("bridge", &len);

    if (raw == NULL) {
        (void)fprintf(stderr, "ip: cannot read %s/bridge: %s\n", nu_proc_net_root, strerror(errno));
        return 1;
    }
    if (len > 0U) {
        (void)fwrite(raw, 1U, len, stdout);
    }
    free(raw);
    return 0;
}

static int ip_handle_netns(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[2], "exec") == 0) {
        uint32_t nsid = 0U;

        if (argc < 5 || !nu_parse_u32_range(argv[3], 0U, 3U, &nsid)) {
            ip_usage();
            return 2;
        }
        if (nu_setns_fn((int)nsid, CLONE_NEWNET) != 0) {
            (void)fprintf(stderr, "ip: setns netns %u failed: %s\n", nsid, strerror(errno));
            return 1;
        }
        (void)nu_execvp_fn(argv[4], &argv[4]);
        (void)fprintf(stderr, "ip: exec '%s' failed: %s\n", argv[4], strerror(errno));
        return 127;
    }
    if (argc >= 3 && strcmp(argv[2], "list") != 0 && strcmp(argv[2], "show") != 0) {
        ip_usage();
        return 2;
    }
    size_t len = 0U;
    char *raw = nu_read_proc_net_file("netns", &len);

    if (raw == NULL) {
        (void)fprintf(stderr, "ip: cannot read %s/netns: %s\n", nu_proc_net_root, strerror(errno));
        return 1;
    }
    if (len > 0U) {
        (void)fwrite(raw, 1U, len, stdout);
    }
    free(raw);
    return 0;
}

static int ip_handle_nat(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "show") == 0 || strcmp(argv[2], "status") == 0) {
        size_t len = 0U;
        char *raw = nu_read_proc_net_file("nat", &len);

        if (raw == NULL) {
            (void)fprintf(stderr, "ip: cannot read %s/nat: %s\n", nu_proc_net_root, strerror(errno));
            return 1;
        }
        if (len > 0U) {
            (void)fwrite(raw, 1U, len, stdout);
        }
        free(raw);
        return 0;
    }
    if (strcmp(argv[2], "forward") == 0 && argc == 4) {
        if (!nu_ctl_arg_is_safe(argv[3])) return 2;
        return ip_send_ctl_fmt("nat forward %s\n", argv[3]);
    }
    if (strcmp(argv[2], "forward6") == 0 && argc == 4) {
        if (!nu_ctl_arg_is_safe(argv[3])) return 2;
        return ip_send_ctl_fmt("nat forward6 %s\n", argv[3]);
    }
    if (strcmp(argv[2], "masq") == 0 && argc == 4) {
        if (!nu_ctl_arg_is_safe(argv[3])) return 2;
        return ip_send_ctl_fmt("nat masq %s\n", argv[3]);
    }
    if (strcmp(argv[2], "dnat") == 0 && argc >= 4) {
        if (strcmp(argv[3], "add") == 0 && argc == 7) {
            if (!nu_ctl_arg_is_safe(argv[4]) || !nu_ctl_arg_is_safe(argv[5])
                || !nu_ctl_arg_is_safe(argv[6])) {
                return 2;
            }
            return ip_send_ctl_fmt("nat dnat add %s %s %s\n", argv[4], argv[5], argv[6]);
        }
        if (strcmp(argv[3], "del") == 0 && argc == 5) {
            uint32_t idx = 0U;
            if (!nu_parse_u32_range(argv[4], 1U, 255U, &idx)) return 2;
            return ip_send_ctl_fmt("nat dnat del %u\n", idx);
        }
    }
    if (strcmp(argv[2], "flush") == 0 && (argc == 3 || argc == 4)) {
        if (argc == 4) {
            if (!nu_ctl_arg_is_safe(argv[3])) return 2;
            return ip_send_ctl_fmt("nat flush %s\n", argv[3]);
        }
        return ip_send_ctl_fmt("nat flush all\n");
    }
    ip_usage();
    return 2;
}

int nu_cmd_ip(int argc, char **argv)
{
    bool family_v6 = false;

    if (argc >= 3 && argv != NULL && argv[1] != NULL && strcmp(argv[1], "-6") == 0) {
        family_v6 = true;
        --argc;
        ++argv;
    }
    if (argc < 2 || argv == NULL || argv[1] == NULL) {
        ip_usage();
        return 2;
    }
    const char *obj = argv[1];

    if (strcmp(obj, "link") == 0 || strcmp(obj, "l") == 0) {
        return ip_handle_link(argc, argv);
    }
    if (strcmp(obj, "addr") == 0 || strcmp(obj, "address") == 0 || strcmp(obj, "a") == 0) {
        return ip_handle_addr(argc, argv);
    }
    if (strcmp(obj, "route") == 0 || strcmp(obj, "r") == 0) {
        return family_v6 ? ip_handle_route6(argc, argv) : ip_handle_route(argc, argv);
    }
    if (strcmp(obj, "bridge") == 0 || strcmp(obj, "br") == 0) {
        return ip_handle_bridge(argc, argv);
    }
    if (strcmp(obj, "netns") == 0) {
        return ip_handle_netns(argc, argv);
    }
    if (strcmp(obj, "nat") == 0) {
        return ip_handle_nat(argc, argv);
    }
    ip_usage();
    return 2;
}
