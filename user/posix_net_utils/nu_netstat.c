#include "user/posix_net_utils/nu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *nu_proc_net_root = "/proc/net";

static const char *proc_net_root_or_default(void)
{
    return (nu_proc_net_root != NULL && nu_proc_net_root[0] != '\0')
        ? nu_proc_net_root : "/proc/net";
}

char *nu_read_proc_net_file(const char *leaf, size_t *len_out)
{
    const char *root = proc_net_root_or_default();
    size_t rlen = strlen(root);
    size_t llen = strlen(leaf);
    char *path = (char *)malloc(rlen + 1U + llen + 1U);

    if (path == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    memcpy(path, root, rlen);
    path[rlen] = '/';
    memcpy(path + rlen + 1U, leaf, llen + 1U);

    int fd = open(path, O_RDONLY);
    int saved_err = errno;

    free(path);
    if (fd < 0) {
        errno = saved_err;
        return NULL;
    }
    size_t cap = 2048U;
    size_t len = 0U;
    char *buf = (char *)malloc(cap);

    if (buf == NULL) {
        (void)close(fd);
        errno = ENOMEM;
        return NULL;
    }
    for (;;) {
        if (len + 256U >= cap) {
            if (cap >= 65536U) {
                break;
            }
            size_t ncap = cap * 2U;
            char *nb = (char *)realloc(buf, ncap);

            if (nb == NULL) {
                free(buf);
                (void)close(fd);
                errno = ENOMEM;
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1U);

        if (n < 0) {
            if (errno == EINTR) continue;
            saved_err = errno;
            free(buf);
            (void)close(fd);
            errno = saved_err;
            return NULL;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    (void)close(fd);
    buf[len] = '\0';
    if (len_out != NULL) {
        *len_out = len;
    }
    return buf;
}

bool nu_ctl_arg_is_safe(const char *s)
{
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        unsigned char ch = (unsigned char)*p;

        if (ch <= 0x20U || ch >= 0x7fU) {
            return false;
        }
    }
    return true;
}

int nu_write_proc_net_ctl(const char *prog, const char *cmd)
{
    const char *root = proc_net_root_or_default();
    size_t rlen = strlen(root);
    char *path = (char *)malloc(rlen + 5U);

    if (path == NULL) {
        (void)fprintf(stderr, "%s: out of memory\n", prog);
        return 1;
    }
    memcpy(path, root, rlen);
    memcpy(path + rlen, "/ctl", 5U);

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int saved_err = errno;

    free(path);
    if (fd < 0) {
        (void)fprintf(stderr, "%s: cannot open %s/ctl: %s\n", prog, root, strerror(saved_err));
        return 1;
    }
    size_t clen = strlen(cmd);
    ssize_t wr = write(fd, cmd, clen);
    saved_err = errno;
    (void)close(fd);
    if (wr < 0 || (size_t)wr != clen) {
        (void)fprintf(stderr, "%s: %s\n", prog, wr < 0 ? strerror(saved_err) : "short write");
        return 1;
    }
    return 0;
}

static char *read_proc_net_file(const char *leaf, size_t *len_out)
{
    return nu_read_proc_net_file(leaf, len_out);
}

static size_t split_ws_fields(char *line, char **fields, size_t max_fields)
{
    size_t n = 0U;
    char *p = line;

    while (*p != '\0' && n < max_fields) {
        while (*p == ' ' || *p == '\t' || *p == '\r') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        fields[n++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r') {
            ++p;
        }
        if (*p != '\0') {
            *p++ = '\0';
        }
    }
    return n;
}

static int print_iface_table(const char *prog, const char *filter_iface, bool short_mode, bool show_all)
{
    char *data = read_proc_net_file("dev", NULL);

    if (data == NULL) {
        (void)fprintf(stderr, "%s: cannot read %s/dev: %s\n", prog, proc_net_root_or_default(), strerror(errno));
        return 1;
    }
    bool found = false;
    bool first_line = true;
    char *p = data;

    if (short_mode) {
        (void)printf("%-8s %-6s %-15s %10s %10s %8s %10s %10s\n",
                     "Iface", "MTU", "IPv4", "RX-OK", "RX-Bytes", "RX-DRP", "TX-OK", "TX-Bytes");
    }
    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (first_line) {
            first_line = false;
        } else if (p[0] != '\0') {
            char *f[16];
            size_t nf = split_ws_fields(p, f, 16U);

            if (nf >= 15U) {
                const char *iface = f[0];
                const char *state = f[1];
                const char *mtu = f[2];
                const char *mac = f[3];
                const char *ipv4 = f[4];
                const char *mask = f[5];
                const char *gw = f[6];
                const char *dns = f[7];
                const char *v6g = f[8];
                const char *v6ll = f[9];
                const char *rxp = f[10];
                const char *rxb = f[11];
                const char *rxd = f[12];
                const char *txp = f[13];
                const char *txb = f[14];
                bool is_up = strcmp(state, "UP") == 0;

                if (filter_iface != NULL ? strcmp(filter_iface, iface) == 0 : (show_all || is_up)) {
                    found = true;
                    if (short_mode) {
                        (void)printf("%-8s %-6s %-15s %10s %10s %8s %10s %10s\n",
                                     iface, mtu, ipv4, rxp, rxb, rxd, txp, txb);
                    } else {
                        bool is_lo = strcmp(iface, "lo") == 0;
                        bool is_wg = strcmp(iface, "wg0") == 0
                            && strcmp(mac, "00:00:00:00:00:00") == 0;

                        (void)printf(
                            "%s: flags=%s%s  mtu %s\n",
                            iface,
                            is_up ? "UP," : "DOWN,",
                            is_lo ? "LOOPBACK,RUNNING"
                                  : (is_wg ? "POINTOPOINT,NOARP,RUNNING" : "BROADCAST,RUNNING"),
                            mtu
                        );
                        if (!is_lo && !is_wg) {
                            (void)printf("        ether %s\n", mac);
                        }
                        if (strcmp(gw, "0.0.0.0") != 0 || strcmp(dns, "0.0.0.0") != 0) {
                            (void)printf(
                                "        inet %s  netmask %s  gateway %s  dns %s\n",
                                ipv4, mask, gw, dns
                            );
                        } else {
                            (void)printf("        inet %s  netmask %s\n", ipv4, mask);
                        }
                        if (strcmp(v6g, "-") != 0) {
                            (void)printf("        inet6 %s\n", v6g);
                        }
                        if (strcmp(v6ll, "-") != 0) {
                            (void)printf("        inet6 %s (link)\n", v6ll);
                        }
                        (void)printf("        RX packets %s  bytes %s  drops %s\n", rxp, rxb, rxd);
                        (void)printf("        TX packets %s  bytes %s\n", txp, txb);
                    }
                }
            }
        }
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    free(data);
    if (filter_iface != NULL && !found) {
        (void)fprintf(stderr, "%s: %s: device not found\n", prog, filter_iface);
        return 1;
    }
    return 0;
}

static bool looks_like_ipv4(const char *s)
{
    int dots = 0;

    if (s == NULL || *s == '\0') {
        return false;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        if (*p == '.') {
            ++dots;
        } else if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return dots == 3;
}

static bool append_cmd_fmt(char *buf, size_t cap, size_t *pos_io, const char *tok)
{
    if (!nu_ctl_arg_is_safe(tok)) {
        return false;
    }
    size_t tlen = strlen(tok);

    if (*pos_io + tlen + 2U >= cap) {
        return false;
    }
    if (*pos_io > 0U) {
        buf[(*pos_io)++] = ' ';
    }
    memcpy(buf + *pos_io, tok, tlen);
    *pos_io += tlen;
    buf[*pos_io] = '\0';
    return true;
}

int nu_cmd_ifconfig(int argc, char **argv)
{
    bool show_all = false;
    bool short_mode = false;
    const char *iface = NULL;

    /* Check for configuration form: ifconfig <iface> <up|down|mtu|netmask|dns|ip>... */
    if (argc >= 3 && argv[1][0] != '-') {
        char cmd[256];
        size_t pos = 0U;

        cmd[0] = '\0';
        if (!append_cmd_fmt(cmd, sizeof(cmd), &pos, "iface")
            || !append_cmd_fmt(cmd, sizeof(cmd), &pos, argv[1])) {
            (void)fprintf(stderr, "ifconfig: invalid interface name\n");
            return 2;
        }
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "up") == 0 || strcmp(argv[i], "down") == 0) {
                if (!append_cmd_fmt(cmd, sizeof(cmd), &pos, argv[i])) {
                    (void)fprintf(stderr, "ifconfig: command too long\n");
                    return 2;
                }
            } else if (strcmp(argv[i], "mtu") == 0) {
                if (i + 1 >= argc) {
                    (void)fprintf(stderr, "ifconfig: mtu requires an argument\n");
                    return 2;
                }
                if (!append_cmd_fmt(cmd, sizeof(cmd), &pos, "mtu")
                    || !append_cmd_fmt(cmd, sizeof(cmd), &pos, argv[++i])) {
                    (void)fprintf(stderr, "ifconfig: invalid mtu value\n");
                    return 2;
                }
            } else if (strcmp(argv[i], "netmask") == 0) {
                if (i + 1 >= argc) {
                    (void)fprintf(stderr, "ifconfig: netmask requires an argument\n");
                    return 2;
                }
                if (!append_cmd_fmt(cmd, sizeof(cmd), &pos, "mask")
                    || !append_cmd_fmt(cmd, sizeof(cmd), &pos, argv[++i])) {
                    (void)fprintf(stderr, "ifconfig: invalid netmask value\n");
                    return 2;
                }
            } else if (strcmp(argv[i], "dns") == 0) {
                if (i + 1 >= argc) {
                    (void)fprintf(stderr, "ifconfig: dns requires an argument\n");
                    return 2;
                }
                if (!append_cmd_fmt(cmd, sizeof(cmd), &pos, "dns")
                    || !append_cmd_fmt(cmd, sizeof(cmd), &pos, argv[++i])) {
                    (void)fprintf(stderr, "ifconfig: invalid dns value\n");
                    return 2;
                }
            } else if (looks_like_ipv4(argv[i])) {
                if (!append_cmd_fmt(cmd, sizeof(cmd), &pos, "addr")
                    || !append_cmd_fmt(cmd, sizeof(cmd), &pos, argv[i])) {
                    (void)fprintf(stderr, "ifconfig: invalid address\n");
                    return 2;
                }
            } else {
                (void)fprintf(stderr, "ifconfig: unsupported parameter '%s'\n", argv[i]);
                return 2;
            }
        }
        cmd[pos++] = '\n';
        cmd[pos] = '\0';
        return nu_write_proc_net_ctl("ifconfig", cmd);
    }

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                if (iface != NULL || i + 2 < argc) {
                    (void)fprintf(stderr, "ifconfig: extra operand '%s'\n", argv[iface != NULL ? i + 1 : i + 2]);
                    return 2;
                }
                iface = argv[i + 1];
            }
            break;
        }
        if (strcmp(argv[i], "-a") == 0) {
            show_all = true;
        } else if (strcmp(argv[i], "-s") == 0) {
            short_mode = true;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                if (argv[i][k] == 'a') {
                    show_all = true;
                } else if (argv[i][k] == 's') {
                    short_mode = true;
                } else {
                    (void)fprintf(stderr, "ifconfig: unsupported option '-%c'\n", argv[i][k]);
                    return 2;
                }
            }
        } else if (iface == NULL) {
            iface = argv[i];
        } else {
            (void)fprintf(stderr, "ifconfig: extra operand '%s'\n", argv[i]);
            return 2;
        }
    }
    return print_iface_table("ifconfig", iface, short_mode, show_all);
}

static void format_netstat_addr(const char *raw, bool wild_zero_port, char *out, size_t cap)
{
    size_t len = strlen(raw);

    if (wild_zero_port && len >= 2U && raw[len - 2U] == ':' && raw[len - 1U] == '0') {
        size_t copy_n = len - 1U;

        if (copy_n + 2U > cap) {
            copy_n = cap > 2U ? (cap - 2U) : 0U;
        }
        memcpy(out, raw, copy_n);
        out[copy_n] = '*';
        out[copy_n + 1U] = '\0';
        return;
    }
    (void)snprintf(out, cap, "%s", raw);
}

static int print_netstat_proto(const char *leaf, bool show_all, bool listen_only)
{
    char *data = read_proc_net_file(leaf, NULL);

    if (data == NULL) {
        (void)fprintf(stderr, "netstat: cannot read %s/%s: %s\n", proc_net_root_or_default(), leaf, strerror(errno));
        return 1;
    }
    bool first_line = true;
    char *p = data;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (first_line) {
            first_line = false;
        } else if (p[0] != '\0') {
            char *f[8];
            size_t nf = split_ws_fields(p, f, 8U);

            if (nf >= 6U) {
                const char *proto = f[0];
                const char *local = f[1];
                const char *remote = f[2];
                const char *state = f[3];
                const char *rxq = f[4];
                const char *txq = f[5];
                bool is_listen = (strcmp(state, "LISTEN") == 0 || strcmp(state, "UNCONN") == 0);
                bool is_closed = strcmp(state, "CLOSE") == 0;
                bool want = show_all || (listen_only ? is_listen : (!is_listen && !is_closed));

                if (want) {
                    char lbuf[64], rbuf[64];

                    format_netstat_addr(local, false, lbuf, sizeof(lbuf));
                    format_netstat_addr(remote, is_listen, rbuf, sizeof(rbuf));
                    (void)printf("%-6s %6s %6s  %-24s %-24s %s\n", proto, rxq, txq, lbuf, rbuf, state);
                }
            }
        }
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    free(data);
    return 0;
}

int nu_cmd_netstat(int argc, char **argv)
{
    bool show_all = false;
    bool listen_only = false;
    bool want_tcp = false;
    bool want_udp = false;
    bool want_ifaces = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                (void)fprintf(stderr, "netstat: extra operand '%s'\n", argv[i + 1]);
                return 2;
            }
            break;
        }
        if (strcmp(argv[i], "--all") == 0) {
            show_all = true;
        } else if (strcmp(argv[i], "--listening") == 0) {
            listen_only = true;
        } else if (strcmp(argv[i], "--tcp") == 0) {
            want_tcp = true;
        } else if (strcmp(argv[i], "--udp") == 0) {
            want_udp = true;
        } else if (strcmp(argv[i], "--numeric") == 0) {
            /* numeric is always enabled */
        } else if (strcmp(argv[i], "--interfaces") == 0) {
            want_ifaces = true;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0' && argv[i][1] != '-') {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                switch (argv[i][k]) {
                case 'a': show_all = true; break;
                case 'l': listen_only = true; break;
                case 't': want_tcp = true; break;
                case 'u': want_udp = true; break;
                case 'n': break;
                case 'i': want_ifaces = true; break;
                default:
                    (void)fprintf(stderr, "netstat: invalid option -- '%c'\n", argv[i][k]);
                    return 2;
                }
            }
        } else {
            (void)fprintf(stderr, "netstat: unrecognized option '%s'\n", argv[i]);
            return 2;
        }
    }
    if (want_ifaces) {
        return print_iface_table("netstat", NULL, true, true);
    }
    if (!want_tcp && !want_udp) {
        want_tcp = true;
        want_udp = true;
    }
    (void)printf("Proto  Recv-Q Send-Q  %-24s %-24s State\n", "Local Address", "Foreign Address");
    int rc = 0;

    if (want_tcp && print_netstat_proto("tcp", show_all, listen_only) != 0) {
        rc = 1;
    }
    if (want_udp && print_netstat_proto("udp", show_all, listen_only) != 0) {
        rc = 1;
    }
    return rc;
}

int nu_cmd_arp(int argc, char **argv)
{
    bool bsd_style = false;
    const char *filter_host = NULL;

    /* Admin mutation modes: arp -s <ip> <mac> | arp -d <ip> | arp -F [all] */
    if (argc >= 2 && strcmp(argv[1], "-s") == 0) {
        if (argc != 4 || !nu_ctl_arg_is_safe(argv[2]) || !nu_ctl_arg_is_safe(argv[3])) {
            (void)fprintf(stderr, "usage: arp -s <ip> <mac>\n");
            return 2;
        }
        char cmd[128];
        int n = snprintf(cmd, sizeof(cmd), "arp set %s %s\n", argv[2], argv[3]);

        if (n <= 0 || (size_t)n >= sizeof(cmd)) {
            (void)fprintf(stderr, "arp: argument too long\n");
            return 2;
        }
        return nu_write_proc_net_ctl("arp", cmd);
    }
    if (argc >= 2 && strcmp(argv[1], "-d") == 0) {
        if (argc != 3 || !nu_ctl_arg_is_safe(argv[2])) {
            (void)fprintf(stderr, "usage: arp -d <ip>\n");
            return 2;
        }
        char cmd[96];
        int n = snprintf(cmd, sizeof(cmd), "arp del %s\n", argv[2]);

        if (n <= 0 || (size_t)n >= sizeof(cmd)) {
            (void)fprintf(stderr, "arp: argument too long\n");
            return 2;
        }
        return nu_write_proc_net_ctl("arp", cmd);
    }
    if (argc >= 2 && strcmp(argv[1], "-F") == 0) {
        if (argc == 2) {
            return nu_write_proc_net_ctl("arp", "arp flush\n");
        }
        if (argc == 3 && strcmp(argv[2], "all") == 0) {
            return nu_write_proc_net_ctl("arp", "arp flush all\n");
        }
        (void)fprintf(stderr, "usage: arp -F [all]\n");
        return 2;
    }

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                if (filter_host != NULL || i + 2 < argc) {
                    (void)fprintf(stderr, "usage: arp [-a] [-n] [host] | arp -s <ip> <mac> | arp -d <ip> | arp -F [all]\n");
                    return 2;
                }
                filter_host = argv[i + 1];
            }
            break;
        }
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                switch (argv[i][k]) {
                case 'a': bsd_style = true; break;
                case 'n': break; /* numeric output always */
                default:
                    (void)fprintf(stderr, "arp: invalid option -- '%c'\n", argv[i][k]);
                    return 2;
                }
            }
        } else if (filter_host == NULL) {
            filter_host = argv[i];
        } else {
            (void)fprintf(stderr, "usage: arp [-a] [-n] [host] | arp -s <ip> <mac> | arp -d <ip> | arp -F [all]\n");
            return 2;
        }
    }

    char *data = read_proc_net_file("arp", NULL);

    if (data == NULL) {
        (void)fprintf(stderr, "arp: cannot read %s/arp: %s\n", proc_net_root_or_default(), strerror(errno));
        return 1;
    }
    if (!bsd_style) {
        (void)printf("%-18s %-8s %-18s %-6s %s\n", "Address", "HWtype", "HWaddress", "Flags", "Iface");
    }
    bool first_line = true;
    char *p = data;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) *nl = '\0';
        if (first_line) {
            first_line = false;
        } else if (p[0] != '\0') {
            char *f[8];
            size_t nf = split_ws_fields(p, f, 8U);

            if (nf >= 6U) {
                const char *ip = f[0];
                const char *flags = f[2];
                const char *mac = f[3];
                const char *dev = f[5];

                if (filter_host == NULL || strcmp(ip, filter_host) == 0) {
                    if (bsd_style) {
                        (void)printf("? (%s) at %s [ether]%s on %s\n",
                                     ip, mac, strcmp(flags, "0x6") == 0 ? " PERM" : "", dev);
                    } else {
                        const char *fl = strcmp(flags, "0x6") == 0 ? "CM"
                            : (strcmp(flags, "0x2") == 0 ? "C" : flags);

                        (void)printf("%-18s %-8s %-18s %-6s %s\n", ip, "ether", mac, fl, dev);
                    }
                }
            }
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    free(data);
    (void)fflush(stdout);
    return 0;
}

static bool prefix_to_mask_str(uint32_t pfx, char out[20])
{
    if (pfx > 32U) {
        return false;
    }
    uint32_t m = pfx == 0U ? 0U : (UINT32_C(0xffffffff) << (32U - pfx));

    (void)snprintf(
        out, 20U, "%u.%u.%u.%u",
        (unsigned int)((m >> 24) & 0xffU),
        (unsigned int)((m >> 16) & 0xffU),
        (unsigned int)((m >> 8) & 0xffU),
        (unsigned int)(m & 0xffU)
    );
    return true;
}

static int route_mutate(bool is_add, int argc, char **argv)
{
    if (argc < 3) {
        (void)fprintf(stderr, "usage: route add|del <default|-net <net[/pfx]>|-host <ip>> [netmask <mask>] [gw <gw>] [metric <m>] [dev <if>]\n");
        return 2;
    }
    char dest_buf[32];
    char mask_buf[20];
    const char *gw = "0.0.0.0";
    bool has_gw = false;
    const char *metric = "0";
    const char *dev = "any";
    int i = 2;

    dest_buf[0] = '\0';
    mask_buf[0] = '\0';

    if (strcmp(argv[i], "default") == 0) {
        (void)snprintf(dest_buf, sizeof(dest_buf), "0.0.0.0");
        (void)snprintf(mask_buf, sizeof(mask_buf), "0.0.0.0");
        ++i;
    } else if (strcmp(argv[i], "-host") == 0) {
        if (i + 1 >= argc || !nu_ctl_arg_is_safe(argv[i + 1])) {
            (void)fprintf(stderr, "route: -host requires a valid IP\n");
            return 2;
        }
        int dn = snprintf(dest_buf, sizeof(dest_buf), "%s", argv[i + 1]);

        if (dn <= 0 || (size_t)dn >= sizeof(dest_buf)) {
            (void)fprintf(stderr, "route: host argument too long\n");
            return 2;
        }
        (void)snprintf(mask_buf, sizeof(mask_buf), "255.255.255.255");
        i += 2;
    } else if (strcmp(argv[i], "-net") == 0) {
        if (i + 1 >= argc || !nu_ctl_arg_is_safe(argv[i + 1])) {
            (void)fprintf(stderr, "route: -net requires a valid network\n");
            return 2;
        }
        const char *spec = argv[i + 1];
        const char *sl = strchr(spec, '/');

        if (sl != NULL) {
            size_t nlen = (size_t)(sl - spec);
            uint32_t pfx = 0U;

            if (nlen == 0U || nlen >= sizeof(dest_buf) || !nu_parse_u32_range(sl + 1, 0U, 32U, &pfx)) {
                (void)fprintf(stderr, "route: invalid CIDR '%s'\n", spec);
                return 2;
            }
            memcpy(dest_buf, spec, nlen);
            dest_buf[nlen] = '\0';
            (void)prefix_to_mask_str(pfx, mask_buf);
        } else {
            int dn = snprintf(dest_buf, sizeof(dest_buf), "%s", spec);

            if (dn <= 0 || (size_t)dn >= sizeof(dest_buf)) {
                (void)fprintf(stderr, "route: network argument too long\n");
                return 2;
            }
        }
        i += 2;
    } else {
        (void)fprintf(stderr, "route: expected default, -net, or -host\n");
        return 2;
    }

    while (i < argc) {
        if (strcmp(argv[i], "netmask") == 0 && i + 1 < argc) {
            const char *mv = argv[++i];
            int mn;

            if (!nu_ctl_arg_is_safe(mv)
                || (mn = snprintf(mask_buf, sizeof(mask_buf), "%s", mv)) <= 0
                || (size_t)mn >= sizeof(mask_buf)) {
                (void)fprintf(stderr, "route: invalid netmask\n");
                return 2;
            }
        } else if (strcmp(argv[i], "gw") == 0 && i + 1 < argc) {
            gw = argv[++i];
            if (!nu_ctl_arg_is_safe(gw)) {
                (void)fprintf(stderr, "route: invalid gateway\n");
                return 2;
            }
            has_gw = true;
        } else if (strcmp(argv[i], "metric") == 0 && i + 1 < argc) {
            metric = argv[++i];
            if (!nu_ctl_arg_is_safe(metric)) {
                (void)fprintf(stderr, "route: invalid metric\n");
                return 2;
            }
        } else if (strcmp(argv[i], "dev") == 0 && i + 1 < argc) {
            dev = argv[++i];
            if (!nu_ctl_arg_is_safe(dev)) {
                (void)fprintf(stderr, "route: invalid device\n");
                return 2;
            }
        } else {
            (void)fprintf(stderr, "route: invalid parameter '%s'\n", argv[i]);
            return 2;
        }
        ++i;
    }
    if (mask_buf[0] == '\0') {
        (void)fprintf(stderr, "route: missing netmask\n");
        return 2;
    }

    char cmd[200];
    int cn;

    if (is_add) {
        cn = snprintf(cmd, sizeof(cmd), "route add %s %s %s %s %s\n", dest_buf, mask_buf, gw, metric, dev);
    } else if (has_gw) {
        cn = snprintf(cmd, sizeof(cmd), "route del %s %s %s\n", dest_buf, mask_buf, gw);
    } else {
        cn = snprintf(cmd, sizeof(cmd), "route del %s %s\n", dest_buf, mask_buf);
    }
    if (cn <= 0 || (size_t)cn >= sizeof(cmd)) {
        (void)fprintf(stderr, "route: command too long\n");
        return 2;
    }
    return nu_write_proc_net_ctl("route", cmd);
}

static void format_route_flags(const char *hex_flags, char out[8])
{
    unsigned long fl = strtoul(hex_flags, NULL, 16);
    size_t pos = 0U;

    if ((fl & 0x1UL) != 0UL) out[pos++] = 'U';
    if ((fl & 0x2UL) != 0UL) out[pos++] = 'G';
    if ((fl & 0x4UL) != 0UL) out[pos++] = 'H';
    if (pos == 0U) out[pos++] = '-';
    out[pos] = '\0';
}

int nu_cmd_route(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "add") == 0) {
        return route_mutate(true, argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "del") == 0) {
        return route_mutate(false, argc, argv);
    }
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                (void)fprintf(stderr, "route: extra operand '%s'\n", argv[i + 1]);
                return 2;
            }
            break;
        }
        if (strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "-e") == 0 || strcmp(argv[i], "-ne") == 0) {
            /* Numeric kernel routing table */
        } else {
            (void)fprintf(stderr, "usage: route [-n] | route add|del ...\n");
            return 2;
        }
    }

    char *data = read_proc_net_file("route", NULL);

    if (data == NULL) {
        (void)fprintf(stderr, "route: cannot read %s/route: %s\n", proc_net_root_or_default(), strerror(errno));
        return 1;
    }
    (void)printf("Kernel IP routing table\n");
    (void)printf("%-16s %-16s %-16s %-6s %-6s %-4s %-4s %s\n",
                 "Destination", "Gateway", "Genmask", "Flags", "Metric", "Ref", "Use", "Iface");
    bool first_line = true;
    char *p = data;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) *nl = '\0';
        if (first_line) {
            first_line = false;
        } else if (p[0] != '\0') {
            char *f[12];
            size_t nf = split_ws_fields(p, f, 12U);

            if (nf >= 8U) {
                char flbuf[8];

                format_route_flags(f[3], flbuf);
                (void)printf("%-16s %-16s %-16s %-6s %-6s %-4s %-4s %s\n",
                             f[1], f[2], f[7], flbuf, f[6], f[4], f[5], f[0]);
            }
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    free(data);
    (void)fflush(stdout);
    return 0;
}
