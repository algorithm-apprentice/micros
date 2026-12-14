#include "user/posix_net_utils/nu_core.h"
#include "user/posix_net_utils/nu_tls.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool wg_is_b64_key(const char *s)
{
    uint8_t raw[32];
    size_t out_len = 0U;

    if (s == NULL || strlen(s) != 44U || s[43] != '=') {
        return false;
    }
    bool ok = ssh_b64_decode(s, 44U, raw, sizeof(raw), &out_len) && out_len == 32U;

    ssh_zero_mem(raw, sizeof(raw));
    return ok;
}

static bool wg_seed_entropy(void)
{
    uint8_t ent[32];
    char b64[48];
    char cmd[80];

    if (!ssh_random_bytes(ent, sizeof(ent))) {
        return false;
    }
    size_t blen = ssh_b64_encode(ent, sizeof(ent), b64, sizeof(b64), true);

    ssh_zero_mem(ent, sizeof(ent));
    if (blen != 44U) {
        ssh_zero_mem(b64, sizeof(b64));
        return false;
    }
    (void)snprintf(cmd, sizeof(cmd), "wg entropy %s\n", b64);
    ssh_zero_mem(b64, sizeof(b64));
    int rc = nu_write_proc_net_ctl("wg", cmd);

    ssh_zero_mem(cmd, sizeof(cmd));
    return rc == 0;
}

static bool wg_read_key_stream(FILE *fp, char out_b64[45])
{
    char raw[96];

    if (fgets(raw, (int)sizeof(raw), fp) == NULL) {
        ssh_zero_mem(raw, sizeof(raw));
        return false;
    }
    char *s = raw;

    while (*s != '\0' && isspace((unsigned char)*s)) {
        ++s;
    }
    size_t len = strlen(s);

    while (len > 0U && isspace((unsigned char)s[len - 1U])) {
        s[--len] = '\0';
    }
    bool ok = wg_is_b64_key(s);

    if (ok) {
        memcpy(out_b64, s, 45U);
    }
    ssh_zero_mem(raw, sizeof(raw));
    return ok;
}

static bool wg_read_key_file(const char *path, char out_b64[45])
{
    if (path == NULL) {
        return false;
    }
    if (strcmp(path, "-") == 0 || strcmp(path, "/dev/stdin") == 0) {
        return wg_read_key_stream(stdin, out_b64);
    }
    FILE *fp = fopen(path, "r");

    if (fp == NULL) {
        (void)fprintf(stderr, "wg: cannot open key file '%s': %s\n", path, strerror(errno));
        return false;
    }
    bool ok = wg_read_key_stream(fp, out_b64);

    (void)fclose(fp);
    if (!ok) {
        (void)fprintf(stderr, "wg: invalid WireGuard key in '%s'\n", path);
    }
    return ok;
}

static bool wg_prefix_to_mask_str(uint32_t pfx, char out[20])
{
    if (pfx > 32U) {
        return false;
    }
    uint32_t m = pfx == 0U ? 0U : (UINT32_C(0xffffffff) << (32U - pfx));

    (void)snprintf(
        out, 20U, "%u.%u.%u.%u",
        (unsigned)((m >> 24) & 0xffU),
        (unsigned)((m >> 16) & 0xffU),
        (unsigned)((m >> 8) & 0xffU),
        (unsigned)(m & 0xffU)
    );
    return true;
}

static int wg_apply_address_list(const char *val)
{
    if (val == NULL || *val == '\0') {
        return 2;
    }
    const char *p = val;

    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;

        while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t') {
            ++p;
        }
        size_t tlen = (size_t)(p - start);
        char tok[64];

        if (tlen == 0U || tlen >= sizeof(tok)) {
            (void)fprintf(stderr, "wg: invalid address specification\n");
            return 2;
        }
        memcpy(tok, start, tlen);
        tok[tlen] = '\0';

        char cmd[128];

        if (strchr(tok, ':') != NULL) {
            if (!nu_ctl_arg_is_safe(tok)) {
                (void)fprintf(stderr, "wg: invalid IPv6 address '%s'\n", tok);
                return 2;
            }
            (void)snprintf(cmd, sizeof(cmd), "wg ipv6 %s\n", tok);
        } else {
            char *sl = strchr(tok, '/');
            uint32_t pfx = 32U;
            char mask[20];

            if (sl != NULL) {
                *sl = '\0';
                if (!nu_parse_u32_range(sl + 1, 0U, 32U, &pfx)) {
                    (void)fprintf(stderr, "wg: invalid IPv4 prefix in '%s'\n", tok);
                    return 2;
                }
            }
            if (!nu_ctl_arg_is_safe(tok) || !wg_prefix_to_mask_str(pfx, mask)) {
                (void)fprintf(stderr, "wg: invalid IPv4 address '%s'\n", tok);
                return 2;
            }
            (void)snprintf(cmd, sizeof(cmd), "iface wg0 addr %s mask %s\n", tok, mask);
        }
        int rc = nu_write_proc_net_ctl("wg", cmd);

        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

static int wg_apply_allowed_ips(const char *pub_b64, const char *val)
{
    if (val == NULL || *val == '\0') {
        return 0;
    }
    const char *p = val;

    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;

        while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t') {
            ++p;
        }
        size_t tlen = (size_t)(p - start);
        char cidr[64];

        if (tlen == 0U || tlen >= sizeof(cidr)) {
            (void)fprintf(stderr, "wg: invalid AllowedIPs entry\n");
            return 2;
        }
        memcpy(cidr, start, tlen);
        cidr[tlen] = '\0';
        if (!nu_ctl_arg_is_safe(cidr)) {
            (void)fprintf(stderr, "wg: unsafe AllowedIPs entry '%s'\n", cidr);
            return 2;
        }
        char cmd[160];

        (void)snprintf(cmd, sizeof(cmd), "wg allow %s %s\n", pub_b64, cidr);
        int rc = nu_write_proc_net_ctl("wg", cmd);

        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

static int wg_cmd_genkey(bool clamp)
{
    uint8_t key[32];
    char b64[48];

    if (!ssh_random_bytes(key, sizeof(key))) {
        (void)fprintf(stderr, "wg: failed to read random bytes from /dev/urandom\n");
        return 1;
    }
    if (clamp) {
        key[0] &= 248U;
        key[31] &= 127U;
        key[31] |= 64U;
    }
    size_t n = ssh_b64_encode(key, sizeof(key), b64, sizeof(b64), true);

    ssh_zero_mem(key, sizeof(key));
    if (n != 44U) {
        ssh_zero_mem(b64, sizeof(b64));
        return 1;
    }
    (void)printf("%s\n", b64);
    ssh_zero_mem(b64, sizeof(b64));
    return 0;
}

static int wg_cmd_pubkey(void)
{
    char priv_b64[45];
    uint8_t priv[32];
    uint8_t pub[32];
    char pub_b64[48];
    size_t out_len = 0U;

    if (!wg_read_key_stream(stdin, priv_b64)) {
        (void)fprintf(stderr, "wg: Key is not the correct length or format\n");
        return 1;
    }
    bool ok = ssh_b64_decode(priv_b64, 44U, priv, sizeof(priv), &out_len)
        && out_len == 32U
        && ssh_x25519_base(pub, priv);

    ssh_zero_mem(priv_b64, sizeof(priv_b64));
    ssh_zero_mem(priv, sizeof(priv));
    if (!ok) {
        ssh_zero_mem(pub, sizeof(pub));
        (void)fprintf(stderr, "wg: failed to derive public key\n");
        return 1;
    }
    size_t n = ssh_b64_encode(pub, sizeof(pub), pub_b64, sizeof(pub_b64), true);

    ssh_zero_mem(pub, sizeof(pub));
    if (n != 44U) {
        return 1;
    }
    (void)printf("%s\n", pub_b64);
    return 0;
}

static const char *wg_find_kv(char *const *fields, size_t nf, const char *key)
{
    size_t klen = strlen(key);

    for (size_t i = 0U; i < nf; ++i) {
        if (strncmp(fields[i], key, klen) == 0 && fields[i][klen] == '=') {
            return fields[i] + klen + 1U;
        }
    }
    return NULL;
}

static size_t wg_split_ws(char *line, char **out, size_t cap)
{
    size_t n = 0U;
    char *p = line;

    while (*p != '\0' && n < cap) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        out[n++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            ++p;
        }
        if (*p != '\0') {
            *p++ = '\0';
        }
    }
    return n;
}

static int wg_cmd_show(const char *iface)
{
    if (iface != NULL && strcmp(iface, "all") != 0 && strcmp(iface, "wg0") != 0) {
        (void)fprintf(stderr, "wg: unable to access interface '%s': No such device\n", iface);
        return 1;
    }
    char *data = nu_read_proc_net_file("wg", NULL);

    if (data == NULL) {
        (void)fprintf(stderr, "wg: cannot read %s/wg: %s\n",
                      nu_proc_net_root != NULL ? nu_proc_net_root : "/proc/net",
                      strerror(errno));
        return 1;
    }
    char *p = data;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (p[0] != '\0') {
            char *f[24];
            size_t nf = wg_split_ws(p, f, 24U);

            if (nf >= 2U && strcmp(f[0], "wg0") == 0) {
                const char *st = f[1];
                const char *port = wg_find_kv(f + 2, nf - 2U, "port");
                const char *mtu = wg_find_kv(f + 2, nf - 2U, "mtu");
                const char *pub = wg_find_kv(f + 2, nf - 2U, "pub");
                const char *ipv4 = wg_find_kv(f + 2, nf - 2U, "ipv4");
                const char *mask = wg_find_kv(f + 2, nf - 2U, "mask");
                const char *ipv6 = wg_find_kv(f + 2, nf - 2U, "ipv6");
                const char *rxp = wg_find_kv(f + 2, nf - 2U, "rx_pkts");
                const char *rxb = wg_find_kv(f + 2, nf - 2U, "rx_bytes");
                const char *txp = wg_find_kv(f + 2, nf - 2U, "tx_pkts");
                const char *txb = wg_find_kv(f + 2, nf - 2U, "tx_bytes");
                const char *hs = wg_find_kv(f + 2, nf - 2U, "handshakes");
                const char *rep = wg_find_kv(f + 2, nf - 2U, "replay_drops");
                const char *ckr = wg_find_kv(f + 2, nf - 2U, "ckr_drops");

                (void)printf("interface: wg0\n");
                (void)printf("  state: %s\n", st);
                if (pub != NULL && strcmp(pub, "none") != 0) {
                    (void)printf("  public key: %s\n", pub);
                }
                (void)printf("  listening port: %s\n", port != NULL ? port : "0");
                (void)printf("  mtu: %s\n", mtu != NULL ? mtu : "1420");
                if (ipv4 != NULL && strcmp(ipv4, "0.0.0.0") != 0) {
                    (void)printf("  ipv4: %s/%s\n", ipv4, mask != NULL ? mask : "255.255.255.0");
                }
                if (ipv6 != NULL && strcmp(ipv6, "-") != 0) {
                    (void)printf("  ipv6: %s\n", ipv6);
                }
                (void)printf(
                    "  transfer: %s B received, %s B sent (%s rx, %s tx, %s handshakes, %s replay drops, %s ckr drops)\n",
                    rxb != NULL ? rxb : "0", txb != NULL ? txb : "0",
                    rxp != NULL ? rxp : "0", txp != NULL ? txp : "0",
                    hs != NULL ? hs : "0", rep != NULL ? rep : "0", ckr != NULL ? ckr : "0"
                );
            } else if (nf >= 2U && strcmp(f[0], "peer") == 0) {
                const char *pub = f[1];
                const char *ep = wg_find_kv(f + 2, nf - 2U, "endpoint");
                const char *psk = wg_find_kv(f + 2, nf - 2U, "psk");
                const char *sess = wg_find_kv(f + 2, nf - 2U, "session");
                const char *ka = wg_find_kv(f + 2, nf - 2U, "keepalive");
                const char *hs_ms = wg_find_kv(f + 2, nf - 2U, "handshake_ms");
                const char *rxb = wg_find_kv(f + 2, nf - 2U, "rx_bytes");
                const char *txb = wg_find_kv(f + 2, nf - 2U, "tx_bytes");
                const char *all = wg_find_kv(f + 2, nf - 2U, "allowed");

                (void)printf("\npeer: %s\n", pub);
                if (psk != NULL && strcmp(psk, "yes") == 0) {
                    (void)printf("  preshared key: (hidden)\n");
                }
                if (ep != NULL && strcmp(ep, "none") != 0) {
                    (void)printf("  endpoint: %s\n", ep);
                }
                (void)printf("  allowed ips: %s\n", all != NULL ? all : "(none)");
                if (sess != NULL && strcmp(sess, "up") == 0) {
                    (void)printf("  latest handshake: %s ms (active)\n", hs_ms != NULL ? hs_ms : "0");
                }
                (void)printf("  transfer: %s B received, %s B sent\n",
                             rxb != NULL ? rxb : "0", txb != NULL ? txb : "0");
                if (ka != NULL && strcmp(ka, "0") != 0) {
                    (void)printf("  persistent keepalive: every %s seconds\n", ka);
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

static bool wg_append_str(char *buf, size_t cap, size_t *pos_io, const char *s)
{
    size_t slen = strlen(s);

    if (*pos_io >= cap || slen >= cap - *pos_io) {
        return false;
    }
    memcpy(buf + *pos_io, s, slen);
    *pos_io += slen;
    buf[*pos_io] = '\0';
    return true;
}

static bool wg_copy_field(char *dst, size_t cap, const char *src, bool append_csv)
{
    size_t cur = append_csv ? strlen(dst) : 0U;
    size_t slen = strlen(src);
    size_t extra = (append_csv && cur > 0U) ? 1U : 0U;

    if (cur >= cap || slen + extra >= cap - cur) {
        return false;
    }
    if (extra > 0U) {
        dst[cur++] = ',';
    }
    memcpy(dst + cur, src, slen);
    dst[cur + slen] = '\0';
    return true;
}

static int wg_cmd_set(int argc, char **argv)
{
    if (argc < 4 || strcmp(argv[2], "wg0") != 0) {
        (void)fprintf(
            stderr,
            "usage: wg set wg0 [listen-port <p>] [private-key <file>] [address <cidr>] "
            "[peer <b64> [remove] [endpoint <ip:port>] [preshared-key <file|none>] "
            "[allowed-ips <cidr,...>] [persistent-keepalive <sec|off>] [initiate]]...\n"
        );
        return 2;
    }

    int i = 3;
    bool seeded = false;

    while (i < argc) {
        if (strcmp(argv[i], "listen-port") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "wg: listen-port requires an argument\n");
                return 2;
            }
            uint32_t port = 0U;

            if (!nu_parse_u32_range(argv[i + 1], 1U, 65535U, &port)) {
                (void)fprintf(stderr, "wg: invalid listen-port '%s'\n", argv[i + 1]);
                return 2;
            }
            char cmd[64];

            (void)snprintf(cmd, sizeof(cmd), "wg iface port %u\n", (unsigned)port);
            int rc = nu_write_proc_net_ctl("wg", cmd);

            if (rc != 0) {
                return rc;
            }
            i += 2;
        } else if (strcmp(argv[i], "private-key") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "wg: private-key requires a file path\n");
                return 2;
            }
            char key_b64[45];
            char cmd[96];

            if (!wg_read_key_file(argv[i + 1], key_b64)) {
                return 1;
            }
            if (!seeded) {
                if (!wg_seed_entropy()) {
                    ssh_zero_mem(key_b64, sizeof(key_b64));
                    return 1;
                }
                seeded = true;
            }
            (void)snprintf(cmd, sizeof(cmd), "wg iface privkey %s\n", key_b64);
            ssh_zero_mem(key_b64, sizeof(key_b64));
            int rc = nu_write_proc_net_ctl("wg", cmd);

            ssh_zero_mem(cmd, sizeof(cmd));
            if (rc != 0) {
                return rc;
            }
            i += 2;
        } else if (strcmp(argv[i], "address") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "wg: address requires a CIDR argument\n");
                return 2;
            }
            int rc = wg_apply_address_list(argv[i + 1]);

            if (rc != 0) {
                return rc;
            }
            i += 2;
        } else if (strcmp(argv[i], "peer") == 0) {
            if (i + 1 >= argc || !wg_is_b64_key(argv[i + 1])) {
                (void)fprintf(stderr, "wg: invalid peer public key\n");
                return 2;
            }
            const char *pub = argv[i + 1];

            i += 2;
            bool do_remove = false;
            bool do_initiate = false;
            const char *endpoint = NULL;
            const char *psk_path = NULL;
            const char *allowed = NULL;
            const char *keepalive = NULL;

            while (i < argc && strcmp(argv[i], "peer") != 0
                   && strcmp(argv[i], "listen-port") != 0
                   && strcmp(argv[i], "private-key") != 0
                   && strcmp(argv[i], "address") != 0) {
                if (strcmp(argv[i], "remove") == 0) {
                    do_remove = true;
                    ++i;
                } else if (strcmp(argv[i], "initiate") == 0) {
                    do_initiate = true;
                    ++i;
                } else if (strcmp(argv[i], "endpoint") == 0 && i + 1 < argc) {
                    endpoint = argv[i + 1];
                    i += 2;
                } else if (strcmp(argv[i], "preshared-key") == 0 && i + 1 < argc) {
                    psk_path = argv[i + 1];
                    i += 2;
                } else if (strcmp(argv[i], "allowed-ips") == 0 && i + 1 < argc) {
                    allowed = argv[i + 1];
                    i += 2;
                } else if (strcmp(argv[i], "persistent-keepalive") == 0 && i + 1 < argc) {
                    keepalive = strcmp(argv[i + 1], "off") == 0 ? "0" : argv[i + 1];
                    i += 2;
                } else {
                    (void)fprintf(stderr, "wg: unknown peer option '%s'\n", argv[i]);
                    return 2;
                }
            }
            if (do_remove) {
                char cmd[80];

                (void)snprintf(cmd, sizeof(cmd), "wg del %s\n", pub);
                int rc = nu_write_proc_net_ctl("wg", cmd);

                if (rc != 0) {
                    return rc;
                }
                continue;
            }
            if (do_initiate && !seeded) {
                if (!wg_seed_entropy()) {
                    return 1;
                }
                seeded = true;
            }
            /* Read and validate PSK BEFORE registering peer in NET (atomic fail-closed). */
            bool has_psk_val = false;
            char psk_b64[45];

            psk_b64[0] = '\0';
            if (psk_path != NULL
                && strcmp(psk_path, "none") != 0
                && strcmp(psk_path, "/dev/null") != 0) {
                if (!wg_read_key_file(psk_path, psk_b64)) {
                    ssh_zero_mem(psk_b64, sizeof(psk_b64));
                    return 1;
                }
                has_psk_val = true;
            }

            char cmd[220];
            size_t pos = 0U;
            bool ok = wg_append_str(cmd, sizeof(cmd), &pos, "wg peer ")
                && wg_append_str(cmd, sizeof(cmd), &pos, pub);

            if (ok && endpoint != NULL) {
                if (!nu_ctl_arg_is_safe(endpoint)) {
                    ssh_zero_mem(psk_b64, sizeof(psk_b64));
                    (void)fprintf(stderr, "wg: invalid endpoint '%s'\n", endpoint);
                    return 2;
                }
                ok = wg_append_str(cmd, sizeof(cmd), &pos, " endpoint ")
                    && wg_append_str(cmd, sizeof(cmd), &pos, endpoint);
            }
            if (ok && keepalive != NULL) {
                uint32_t ka = 0U;
                char kabuf[16];

                if (!nu_parse_u32_range(keepalive, 0U, 65535U, &ka)) {
                    ssh_zero_mem(psk_b64, sizeof(psk_b64));
                    (void)fprintf(stderr, "wg: invalid keepalive '%s'\n", keepalive);
                    return 2;
                }
                (void)snprintf(kabuf, sizeof(kabuf), "%u", (unsigned)ka);
                ok = wg_append_str(cmd, sizeof(cmd), &pos, " keepalive ")
                    && wg_append_str(cmd, sizeof(cmd), &pos, kabuf);
            }
            if (ok && allowed != NULL) {
                ok = wg_append_str(cmd, sizeof(cmd), &pos, " replace-allowed");
            }
            if (ok && do_initiate && psk_path == NULL && allowed == NULL) {
                ok = wg_append_str(cmd, sizeof(cmd), &pos, " initiate");
            }
            if (!ok || !wg_append_str(cmd, sizeof(cmd), &pos, "\n")) {
                ssh_zero_mem(psk_b64, sizeof(psk_b64));
                (void)fprintf(stderr, "wg: peer command too long\n");
                return 2;
            }
            int rc = nu_write_proc_net_ctl("wg", cmd);

            if (rc != 0) {
                ssh_zero_mem(psk_b64, sizeof(psk_b64));
                return rc;
            }
            if (psk_path != NULL) {
                char psk_cmd[128];

                if (!has_psk_val) {
                    (void)snprintf(psk_cmd, sizeof(psk_cmd), "wg psk %s none\n", pub);
                } else {
                    (void)snprintf(psk_cmd, sizeof(psk_cmd), "wg psk %s %s\n", pub, psk_b64);
                }
                ssh_zero_mem(psk_b64, sizeof(psk_b64));
                rc = nu_write_proc_net_ctl("wg", psk_cmd);
                ssh_zero_mem(psk_cmd, sizeof(psk_cmd));
                if (rc != 0) {
                    return rc;
                }
            } else {
                ssh_zero_mem(psk_b64, sizeof(psk_b64));
            }
            if (allowed != NULL) {
                rc = wg_apply_allowed_ips(pub, allowed);
                if (rc != 0) {
                    return rc;
                }
            }
            if (do_initiate && (psk_path != NULL || allowed != NULL)) {
                (void)snprintf(cmd, sizeof(cmd), "wg peer %s initiate\n", pub);
                rc = nu_write_proc_net_ctl("wg", cmd);
                if (rc != 0) {
                    return rc;
                }
            }
        } else {
            (void)fprintf(stderr, "wg: unknown set parameter '%s'\n", argv[i]);
            return 2;
        }
    }
    return 0;
}

struct wg_conf_peer {
    char pub[48];
    char psk[48];
    char endpoint[80];
    char allowed[192];
    char keepalive[16];
};

static int wg_flush_conf_peer(const struct wg_conf_peer *p)
{
    if (p->pub[0] == '\0') {
        (void)fprintf(stderr, "wg: [Peer] section missing PublicKey\n");
        return 2;
    }
    if (!wg_is_b64_key(p->pub)) {
        (void)fprintf(stderr, "wg: invalid peer PublicKey\n");
        return 2;
    }
    if (p->psk[0] != '\0' && !wg_is_b64_key(p->psk)) {
        (void)fprintf(stderr, "wg: invalid PresharedKey\n");
        return 2;
    }
    char cmd[220];
    size_t pos = 0U;
    bool ok = wg_append_str(cmd, sizeof(cmd), &pos, "wg peer ")
        && wg_append_str(cmd, sizeof(cmd), &pos, p->pub);

    if (ok && p->endpoint[0] != '\0') {
        if (!nu_ctl_arg_is_safe(p->endpoint)) {
            (void)fprintf(stderr, "wg: invalid Endpoint '%s'\n", p->endpoint);
            return 2;
        }
        ok = wg_append_str(cmd, sizeof(cmd), &pos, " endpoint ")
            && wg_append_str(cmd, sizeof(cmd), &pos, p->endpoint);
    }
    if (ok && p->keepalive[0] != '\0') {
        uint32_t ka = 0U;
        char kabuf[16];

        if (!nu_parse_u32_range(p->keepalive, 0U, 65535U, &ka)) {
            (void)fprintf(stderr, "wg: invalid PersistentKeepalive '%s'\n", p->keepalive);
            return 2;
        }
        (void)snprintf(kabuf, sizeof(kabuf), "%u", (unsigned)ka);
        ok = wg_append_str(cmd, sizeof(cmd), &pos, " keepalive ")
            && wg_append_str(cmd, sizeof(cmd), &pos, kabuf);
    }
    if (ok && p->allowed[0] != '\0') {
        ok = wg_append_str(cmd, sizeof(cmd), &pos, " replace-allowed");
    }
    if (!ok || !wg_append_str(cmd, sizeof(cmd), &pos, "\n")) {
        (void)fprintf(stderr, "wg: peer config command too long\n");
        return 2;
    }
    int rc = nu_write_proc_net_ctl("wg", cmd);

    if (rc != 0) {
        return rc;
    }
    if (p->psk[0] != '\0') {
        char psk_cmd[128];

        (void)snprintf(psk_cmd, sizeof(psk_cmd), "wg psk %s %s\n", p->pub, p->psk);
        rc = nu_write_proc_net_ctl("wg", psk_cmd);
        ssh_zero_mem(psk_cmd, sizeof(psk_cmd));
        if (rc != 0) {
            return rc;
        }
    }
    if (p->allowed[0] != '\0') {
        rc = wg_apply_allowed_ips(p->pub, p->allowed);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

static char *wg_trim(char *s)
{
    while (*s != '\0' && isspace((unsigned char)*s)) {
        ++s;
    }
    size_t len = strlen(s);

    while (len > 0U && isspace((unsigned char)s[len - 1U])) {
        s[--len] = '\0';
    }
    return s;
}

static int wg_cmd_setconf(int argc, char **argv, bool flush_first)
{
    if (argc != 4 || strcmp(argv[2], "wg0") != 0) {
        (void)fprintf(stderr, "usage: wg %s wg0 <config-file>\n", flush_first ? "setconf" : "addconf");
        return 2;
    }
    FILE *fp = fopen(argv[3], "r");

    if (fp == NULL) {
        (void)fprintf(stderr, "wg: cannot open '%s': %s\n", argv[3], strerror(errno));
        return 1;
    }
    if (flush_first) {
        int rc = nu_write_proc_net_ctl("wg", "wg flush\n");

        if (rc != 0) {
            (void)fclose(fp);
            return rc;
        }
    }
    if (!wg_seed_entropy()) {
        (void)fclose(fp);
        return 1;
    }

    struct wg_conf_peer *cur_peer = (struct wg_conf_peer *)calloc(1U, sizeof(*cur_peer));
    char *line = (char *)malloc(256U);

    if (cur_peer == NULL || line == NULL) {
        free(cur_peer);
        free(line);
        (void)fclose(fp);
        return 1;
    }

    int sec = 0; /* 0=none, 1=Interface, 2=Peer */
    bool bring_up = false;
    int rc = 0;

    while (rc == 0 && fgets(line, 256, fp) != NULL) {
        if (strchr(line, '\n') == NULL && !feof(fp)) {
            (void)fprintf(stderr, "wg: config line too long\n");
            rc = 2;
            break;
        }
        char *hash = strchr(line, '#');

        if (hash != NULL) {
            *hash = '\0';
        }
        char *s = wg_trim(line);

        if (*s == '\0') {
            continue;
        }
        if (*s == '[') {
            if (sec == 2) {
                rc = wg_flush_conf_peer(cur_peer);
                ssh_zero_mem(cur_peer, sizeof(*cur_peer));
                if (rc != 0) {
                    break;
                }
            }
            if (strcmp(s, "[Interface]") == 0) {
                sec = 1;
            } else if (strcmp(s, "[Peer]") == 0) {
                sec = 2;
            } else {
                (void)fprintf(stderr, "wg: unknown section '%s'\n", s);
                rc = 2;
                break;
            }
            continue;
        }
        char *eq = strchr(s, '=');

        if (eq == NULL || sec == 0) {
            (void)fprintf(stderr, "wg: malformed config line\n");
            rc = 2;
            break;
        }
        *eq = '\0';
        char *k = wg_trim(s);
        char *v = wg_trim(eq + 1);

        if (sec == 1) {
            if (strcmp(k, "PrivateKey") == 0) {
                if (!wg_is_b64_key(v)) {
                    (void)fprintf(stderr, "wg: invalid PrivateKey\n");
                    rc = 2;
                    break;
                }
                char cmd[96];

                (void)snprintf(cmd, sizeof(cmd), "wg iface privkey %s\n", v);
                rc = nu_write_proc_net_ctl("wg", cmd);
                ssh_zero_mem(cmd, sizeof(cmd));
            } else if (strcmp(k, "ListenPort") == 0) {
                uint32_t port = 0U;

                if (!nu_parse_u32_range(v, 1U, 65535U, &port)) {
                    (void)fprintf(stderr, "wg: invalid ListenPort '%s'\n", v);
                    rc = 2;
                    break;
                }
                char cmd[64];

                (void)snprintf(cmd, sizeof(cmd), "wg iface port %u\n", (unsigned)port);
                rc = nu_write_proc_net_ctl("wg", cmd);
            } else if (strcmp(k, "Address") == 0) {
                rc = wg_apply_address_list(v);
                bring_up = true;
            } else if (strcmp(k, "MTU") == 0) {
                uint32_t mtu = 0U;

                if (!nu_parse_u32_range(v, 576U, 1420U, &mtu)) {
                    (void)fprintf(stderr, "wg: invalid MTU '%s'\n", v);
                    rc = 2;
                    break;
                }
                char cmd[64];

                (void)snprintf(cmd, sizeof(cmd), "iface wg0 mtu %u\n", (unsigned)mtu);
                rc = nu_write_proc_net_ctl("wg", cmd);
            } else {
                (void)fprintf(stderr, "wg: unknown [Interface] key '%s'\n", k);
                rc = 2;
                break;
            }
        } else if (sec == 2) {
            bool fit = true;

            if (strcmp(k, "PublicKey") == 0) {
                fit = wg_copy_field(cur_peer->pub, sizeof(cur_peer->pub), v, false);
            } else if (strcmp(k, "PresharedKey") == 0) {
                fit = wg_copy_field(cur_peer->psk, sizeof(cur_peer->psk), v, false);
            } else if (strcmp(k, "Endpoint") == 0) {
                fit = wg_copy_field(cur_peer->endpoint, sizeof(cur_peer->endpoint), v, false);
            } else if (strcmp(k, "AllowedIPs") == 0) {
                fit = wg_copy_field(cur_peer->allowed, sizeof(cur_peer->allowed), v, true);
            } else if (strcmp(k, "PersistentKeepalive") == 0) {
                fit = wg_copy_field(cur_peer->keepalive, sizeof(cur_peer->keepalive), v, false);
            } else {
                (void)fprintf(stderr, "wg: unknown [Peer] key '%s'\n", k);
                rc = 2;
                break;
            }
            if (!fit) {
                (void)fprintf(stderr, "wg: [Peer] field '%s' too long\n", k);
                rc = 2;
                break;
            }
        }
    }
    if (rc == 0 && sec == 2) {
        rc = wg_flush_conf_peer(cur_peer);
    }
    if (rc == 0 && bring_up) {
        rc = nu_write_proc_net_ctl("wg", "iface wg0 up\n");
    }
    ssh_zero_mem(cur_peer, sizeof(*cur_peer));
    ssh_zero_mem(line, 256U);
    free(cur_peer);
    free(line);
    (void)fclose(fp);
    return rc;
}

int nu_cmd_wg(int argc, char **argv)
{
    if (argc < 2) {
        return wg_cmd_show(NULL);
    }
    const char *sub = argv[1];

    if (strcmp(sub, "show") == 0) {
        if (argc > 3) {
            (void)fprintf(stderr, "usage: wg show [wg0|all]\n");
            return 2;
        }
        return wg_cmd_show(argc == 3 ? argv[2] : NULL);
    }
    if (strcmp(sub, "genkey") == 0) {
        if (argc != 2) return 2;
        return wg_cmd_genkey(true);
    }
    if (strcmp(sub, "genpsk") == 0) {
        if (argc != 2) return 2;
        return wg_cmd_genkey(false);
    }
    if (strcmp(sub, "pubkey") == 0) {
        if (argc != 2) return 2;
        return wg_cmd_pubkey();
    }
    if (strcmp(sub, "set") == 0) {
        return wg_cmd_set(argc, argv);
    }
    if (strcmp(sub, "setconf") == 0) {
        return wg_cmd_setconf(argc, argv, true);
    }
    if (strcmp(sub, "addconf") == 0) {
        return wg_cmd_setconf(argc, argv, false);
    }
    if (strcmp(sub, "up") == 0) {
        if (argc != 3 || strcmp(argv[2], "wg0") != 0) return 2;
        return nu_write_proc_net_ctl("wg", "iface wg0 up\n");
    }
    if (strcmp(sub, "down") == 0) {
        if (argc != 3 || strcmp(argv[2], "wg0") != 0) return 2;
        return nu_write_proc_net_ctl("wg", "iface wg0 down\n");
    }
    if (strcmp(sub, "flush") == 0) {
        if (argc > 3 || (argc == 3 && strcmp(argv[2], "wg0") != 0)) return 2;
        return nu_write_proc_net_ctl("wg", "wg flush\n");
    }
    (void)fprintf(
        stderr,
        "usage: wg <show|genkey|pubkey|genpsk|set|setconf|addconf|up|down|flush> ...\n"
    );
    return 2;
}
