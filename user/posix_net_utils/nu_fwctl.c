#include "user/posix_net_utils/nu_core.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t fw_split_ws(char *line, char **fields, size_t max_fields)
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

static const char *kv_after(const char *tok, const char *key)
{
    size_t klen = strlen(key);

    if (strncmp(tok, key, klen) == 0 && tok[klen] == '=') {
        return tok + klen + 1U;
    }
    return NULL;
}

static int fw_show_status(void)
{
    char *data = nu_read_proc_net_file("fw", NULL);

    if (data == NULL) {
        (void)fprintf(stderr, "fwctl: cannot read %s/fw: %s\n",
                      nu_proc_net_root != NULL ? nu_proc_net_root : "/proc/net", strerror(errno));
        return 1;
    }
    char *p = data;
    int line_no = 0;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (line_no == 0) {
            char *f[16];
            size_t nf = fw_split_ws(p, f, 16U);
            const char *en = "0", *inp = "allow", *outp = "allow", *slo = "1";
            const char *idp = "0", *idb = "0", *odp = "0", *odb = "0", *rej = "0", *ct = "0";

            for (size_t i = 0U; i < nf; ++i) {
                const char *v;
                if ((v = kv_after(f[i], "enabled")) != NULL) en = v;
                else if ((v = kv_after(f[i], "in_policy")) != NULL) inp = v;
                else if ((v = kv_after(f[i], "out_policy")) != NULL) outp = v;
                else if ((v = kv_after(f[i], "skip_lo")) != NULL) slo = v;
                else if ((v = kv_after(f[i], "conntrack")) != NULL) ct = v;
                else if ((v = kv_after(f[i], "in_def_pkts")) != NULL) idp = v;
                else if ((v = kv_after(f[i], "in_def_bytes")) != NULL) idb = v;
                else if ((v = kv_after(f[i], "out_def_pkts")) != NULL) odp = v;
                else if ((v = kv_after(f[i], "out_def_bytes")) != NULL) odb = v;
                else if ((v = kv_after(f[i], "reject_sent")) != NULL) rej = v;
            }
            (void)printf("firewall: %s (in=%s, out=%s, skip-lo=%s)\n",
                         strcmp(en, "1") == 0 ? "enabled" : "disabled",
                         inp, outp, strcmp(slo, "1") == 0 ? "on" : "off");
            (void)printf("counters: in-default=%s/%sB out-default=%s/%sB reject=%s conntrack=%s\n",
                         idp, idb, odp, odb, rej, ct);
            (void)printf("%-4s %-4s %-7s %-5s %-7s %-6s %-18s %-18s %-11s %-11s %-9s %8s %10s\n",
                         "ID", "DIR", "ACTION", "AF", "PROTO", "IFACE",
                         "SRC", "DST", "SPORT", "DPORT", "FLAGS", "PKTS", "BYTES");
        } else if (line_no >= 2 && p[0] != '\0') {
            char *f[16];
            size_t nf = fw_split_ws(p, f, 16U);

            if (nf >= 13U) {
                (void)printf("%-4s %-4s %-7s %-5s %-7s %-6s %-18s %-18s %-11s %-11s %-9s %8s %10s\n",
                             f[0], f[1], f[2], f[3], f[4], f[5],
                             f[6], f[7], f[8], f[9], f[10], f[11], f[12]);
            }
        }
        ++line_no;
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    free(data);
    (void)fflush(stdout);
    return 0;
}

static int fw_show_conntrack(void)
{
    char *data = nu_read_proc_net_file("conntrack", NULL);

    if (data == NULL) {
        (void)fprintf(stderr, "fwctl: cannot read %s/conntrack: %s\n",
                      nu_proc_net_root != NULL ? nu_proc_net_root : "/proc/net", strerror(errno));
        return 1;
    }
    (void)printf("%-4s %-5s %-7s %-12s %-6s %-24s %-24s %8s %8s %10s\n",
                 "ID", "AF", "PROTO", "STATE", "IFACE", "ORIG", "REPLY", "TTL_MS", "PKTS", "BYTES");
    char *p = data;
    bool first = true;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (first) {
            first = false;
        } else if (p[0] != '\0') {
            char *f[12];
            size_t nf = fw_split_ws(p, f, 12U);

            if (nf >= 10U) {
                (void)printf("%-4s %-5s %-7s %-12s %-6s %-24s %-24s %8s %8s %10s\n",
                             f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9]);
            }
        }
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    free(data);
    (void)fflush(stdout);
    return 0;
}

static int fw_parse_and_add(uint32_t pos, int argc, char **argv, int start_idx)
{
    if (start_idx + 2 > argc) {
        (void)fprintf(
            stderr,
            "usage: fwctl add|insert [pos] <in|out> <allow|drop|reject> "
            "[ipv4|ipv6] [proto <tcp|udp|icmp|icmpv6>] [iface <eth0|lo|wg0|any>] "
            "[src <cidr>] [dst <cidr>] [sport <p|lo:hi>] [dport <p|lo:hi>] [syn] [nostate]\n"
        );
        return 2;
    }
    const char *dir = argv[start_idx];
    const char *act = argv[start_idx + 1];

    if (strcmp(dir, "in") != 0 && strcmp(dir, "out") != 0) {
        (void)fprintf(stderr, "fwctl: invalid direction '%s'\n", dir);
        return 2;
    }
    if (strcmp(act, "allow") != 0 && strcmp(act, "drop") != 0 && strcmp(act, "reject") != 0) {
        (void)fprintf(stderr, "fwctl: invalid action '%s'\n", act);
        return 2;
    }

    const char *af = "any";
    const char *proto = "any";
    const char *iface = "any";
    const char *src = "any";
    const char *dst = "any";
    const char *sport = "any";
    const char *dport = "any";
    bool f_syn = false;
    bool f_nostate = false;

    for (int i = start_idx + 2; i < argc; ++i) {
        const char *a = argv[i];

        if (strcmp(a, "ipv4") == 0 || strcmp(a, "ipv6") == 0 || strcmp(a, "any") == 0) {
            af = a;
        } else if (strcmp(a, "af") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "fwctl: af requires an argument\n");
                return 2;
            }
            af = argv[++i];
        } else if (
            strcmp(a, "tcp") == 0
            || strcmp(a, "udp") == 0
            || strcmp(a, "icmp") == 0
            || strcmp(a, "icmpv6") == 0
        ) {
            proto = a;
        } else if (strcmp(a, "proto") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "fwctl: proto requires an argument\n");
                return 2;
            }
            proto = argv[++i];
        } else if (strcmp(a, "iface") == 0 || strcmp(a, "on") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "fwctl: %s requires an argument\n", a);
                return 2;
            }
            iface = argv[++i];
        } else if (strcmp(a, "src") == 0 || strcmp(a, "from") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "fwctl: %s requires an argument\n", a);
                return 2;
            }
            src = argv[++i];
        } else if (strcmp(a, "dst") == 0 || strcmp(a, "to") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "fwctl: %s requires an argument\n", a);
                return 2;
            }
            dst = argv[++i];
        } else if (strcmp(a, "sport") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "fwctl: sport requires an argument\n");
                return 2;
            }
            sport = argv[++i];
        } else if (strcmp(a, "dport") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "fwctl: dport requires an argument\n");
                return 2;
            }
            dport = argv[++i];
        } else if (strcmp(a, "syn") == 0) {
            f_syn = true;
        } else if (strcmp(a, "nostate") == 0) {
            f_nostate = true;
        } else {
            (void)fprintf(stderr, "fwctl: unknown rule token '%s'\n", a);
            return 2;
        }
    }

    const char *flags = "none";
    if (f_syn && f_nostate) {
        flags = "syn,nostate";
    } else if (f_syn) {
        flags = "syn";
    } else if (f_nostate) {
        flags = "nostate";
    }

    if (
        !nu_ctl_arg_is_safe(af)
        || !nu_ctl_arg_is_safe(proto)
        || !nu_ctl_arg_is_safe(iface)
        || !nu_ctl_arg_is_safe(src)
        || !nu_ctl_arg_is_safe(dst)
        || !nu_ctl_arg_is_safe(sport)
        || !nu_ctl_arg_is_safe(dport)
    ) {
        (void)fprintf(stderr, "fwctl: invalid or empty rule field\n");
        return 2;
    }

    char cmd[256];
    int n = snprintf(
        cmd, sizeof(cmd),
        "fw add %u %s %s %s %s %s %s %s %s %s %s\n",
        (unsigned int)pos, dir, act, af, proto, iface, src, dst, sport, dport, flags
    );

    if (n <= 0 || (size_t)n >= sizeof(cmd)) {
        (void)fprintf(stderr, "fwctl: rule specification too long\n");
        return 2;
    }
    return nu_write_proc_net_ctl("fwctl", cmd);
}

int nu_cmd_fwctl(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0 || strcmp(argv[1], "list") == 0) {
        if (argc > 2) {
            (void)fprintf(stderr, "usage: fwctl [status|list]\n");
            return 2;
        }
        return fw_show_status();
    }
    const char *sub = argv[1];

    if (strcmp(sub, "enable") == 0) {
        if (argc != 2) return 2;
        return nu_write_proc_net_ctl("fwctl", "fw enable\n");
    }
    if (strcmp(sub, "disable") == 0) {
        if (argc != 2) return 2;
        return nu_write_proc_net_ctl("fwctl", "fw disable\n");
    }
    if (strcmp(sub, "flush") == 0) {
        if (argc != 2) return 2;
        return nu_write_proc_net_ctl("fwctl", "fw flush\n");
    }
    if (strcmp(sub, "zero") == 0) {
        if (argc != 2) return 2;
        return nu_write_proc_net_ctl("fwctl", "fw zero\n");
    }
    if (strcmp(sub, "skip-lo") == 0) {
        if (argc != 3) {
            (void)fprintf(stderr, "usage: fwctl skip-lo <on|off>\n");
            return 2;
        }
        if (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0) {
            return nu_write_proc_net_ctl("fwctl", "fw skip-lo 1\n");
        }
        if (strcmp(argv[2], "off") == 0 || strcmp(argv[2], "0") == 0) {
            return nu_write_proc_net_ctl("fwctl", "fw skip-lo 0\n");
        }
        (void)fprintf(stderr, "fwctl: skip-lo expects on or off\n");
        return 2;
    }
    if (strcmp(sub, "policy") == 0) {
        if (argc != 4) {
            (void)fprintf(stderr, "usage: fwctl policy <in|out> <allow|drop|reject>\n");
            return 2;
        }
        if (strcmp(argv[2], "in") != 0 && strcmp(argv[2], "out") != 0) {
            (void)fprintf(stderr, "fwctl: invalid direction '%s'\n", argv[2]);
            return 2;
        }
        if (strcmp(argv[3], "allow") != 0 && strcmp(argv[3], "drop") != 0 && strcmp(argv[3], "reject") != 0) {
            (void)fprintf(stderr, "fwctl: invalid policy '%s'\n", argv[3]);
            return 2;
        }
        char cmd[64];
        (void)snprintf(cmd, sizeof(cmd), "fw policy %s %s\n", argv[2], argv[3]);
        return nu_write_proc_net_ctl("fwctl", cmd);
    }
    if (strcmp(sub, "add") == 0) {
        return fw_parse_and_add(0U, argc, argv, 2);
    }
    if (strcmp(sub, "insert") == 0) {
        uint32_t pos = 0U;

        if (argc < 5 || !nu_parse_u32_range(argv[2], 1U, 64U, &pos)) {
            (void)fprintf(stderr, "usage: fwctl insert <pos> <in|out> <allow|drop|reject> ...\n");
            return 2;
        }
        return fw_parse_and_add(pos, argc, argv, 3);
    }
    if (strcmp(sub, "del") == 0) {
        uint32_t id = 0U;

        if (argc != 3 || !nu_parse_u32_range(argv[2], 1U, 1000000U, &id)) {
            (void)fprintf(stderr, "usage: fwctl del <id>\n");
            return 2;
        }
        char cmd[48];
        (void)snprintf(cmd, sizeof(cmd), "fw del %u\n", (unsigned int)id);
        return nu_write_proc_net_ctl("fwctl", cmd);
    }
    if (strcmp(sub, "conntrack") == 0 || strcmp(sub, "ct") == 0) {
        if (argc == 2 || (argc == 3 && strcmp(argv[2], "list") == 0)) {
            return fw_show_conntrack();
        }
        if (argc == 3 && strcmp(argv[2], "flush") == 0) {
            return nu_write_proc_net_ctl("fwctl", "fw ct-flush\n");
        }
        (void)fprintf(stderr, "usage: fwctl conntrack [list|flush]\n");
        return 2;
    }
    (void)fprintf(
        stderr,
        "usage: fwctl <status|list|enable|disable|skip-lo|policy|add|insert|del|flush|zero|conntrack> ...\n"
    );
    return 2;
}
