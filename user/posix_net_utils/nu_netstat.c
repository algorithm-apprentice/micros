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

static char *read_proc_net_file(const char *leaf, size_t *len_out)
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

                        (void)printf(
                            "%s: flags=%s%s  mtu %s\n",
                            iface,
                            is_up ? "UP," : "DOWN,",
                            is_lo ? "LOOPBACK,RUNNING" : "BROADCAST,RUNNING",
                            mtu
                        );
                        if (!is_lo) {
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

int nu_cmd_ifconfig(int argc, char **argv)
{
    bool show_all = false;
    bool short_mode = false;
    const char *iface = NULL;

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

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                if (filter_host != NULL || i + 2 < argc) {
                    (void)fprintf(stderr, "usage: arp [-a] [-n] [host]\n");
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
            (void)fprintf(stderr, "usage: arp [-a] [-n] [host]\n");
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
                        (void)printf("? (%s) at %s [ether] on %s\n", ip, mac, dev);
                    } else {
                        const char *fl = (strcmp(flags, "0x2") == 0) ? "C" : flags;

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
            (void)fprintf(stderr, "usage: route [-n]\n");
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
