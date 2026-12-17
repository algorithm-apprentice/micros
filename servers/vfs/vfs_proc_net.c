#include "servers/vfs/vfs_virtual_internal.h"

static size_t append_hex_byte(char *dst, size_t cap, size_t pos, uint8_t b)
{
    static const char hex[16] = "0123456789abcdef";

    if (pos < cap) dst[pos++] = hex[(b >> 4) & 0xfU];
    if (pos < cap) dst[pos++] = hex[b & 0xfU];
    return pos;
}

static size_t append_mac(char *dst, size_t cap, size_t pos, const uint8_t mac[6])
{
    for (size_t i = 0U; i < 6U; ++i) {
        if (i > 0U) {
            pos = vfs_virt_append_str(dst, cap, pos, ":");
        }
        pos = append_hex_byte(dst, cap, pos, mac[i]);
    }
    return pos;
}

static size_t append_ipv4_bytes(char *dst, size_t cap, size_t pos, const uint8_t ip[4])
{
    for (size_t i = 0U; i < 4U; ++i) {
        if (i > 0U) {
            pos = vfs_virt_append_str(dst, cap, pos, ".");
        }
        pos = vfs_virt_append_u64(dst, cap, pos, ip[i]);
    }
    return pos;
}

static size_t append_ipv4_be(char *dst, size_t cap, size_t pos, uint32_t ip_be)
{
    uint8_t b[4] = {
        (uint8_t)(ip_be & 0xffU),
        (uint8_t)((ip_be >> 8) & 0xffU),
        (uint8_t)((ip_be >> 16) & 0xffU),
        (uint8_t)((ip_be >> 24) & 0xffU),
    };

    return append_ipv4_bytes(dst, cap, pos, b);
}

static bool ipv6_is_all_zero(const uint8_t ip[16])
{
    for (size_t i = 0U; i < 16U; ++i) {
        if (ip[i] != 0U) {
            return false;
        }
    }
    return true;
}

static size_t append_hex_u16_min(char *dst, size_t cap, size_t pos, uint16_t v)
{
    static const char hex[16] = "0123456789abcdef";
    char tmp[4];
    size_t n = 0U;

    if (v == 0U) {
        return vfs_virt_append_str(dst, cap, pos, "0");
    }
    while (v != 0U && n < 4U) {
        tmp[n++] = hex[v & 0xfU];
        v >>= 4;
    }
    while (n > 0U && pos < cap) {
        dst[pos++] = tmp[--n];
    }
    return pos;
}

static size_t append_ipv6(char *dst, size_t cap, size_t pos, const uint8_t ip[16])
{
    uint16_t words[8];
    size_t best_start = 8U;
    size_t best_len = 0U;
    size_t cur_start = 8U;
    size_t cur_len = 0U;

    for (size_t i = 0U; i < 8U; ++i) {
        words[i] = (uint16_t)(((uint16_t)ip[i * 2U] << 8) | ip[i * 2U + 1U]);
        if (words[i] == 0U) {
            if (cur_len == 0U) {
                cur_start = i;
            }
            ++cur_len;
            if (cur_len > best_len) {
                best_start = cur_start;
                best_len = cur_len;
            }
        } else {
            cur_len = 0U;
        }
    }
    if (best_len < 2U) {
        best_start = 8U;
        best_len = 0U;
    }
    for (size_t i = 0U; i < 8U;) {
        if (i == best_start) {
            pos = vfs_virt_append_str(dst, cap, pos, "::");
            i += best_len;
            continue;
        }
        if (i > 0U && i != best_start + best_len) {
            pos = vfs_virt_append_str(dst, cap, pos, ":");
        }
        pos = append_hex_u16_min(dst, cap, pos, words[i]);
        ++i;
    }
    return pos;
}

static const char *tcp_state_label(uint8_t st)
{
    switch (st) {
    case MICROS_TCP_CLOSED: return "CLOSE";
    case MICROS_TCP_LISTEN: return "LISTEN";
    case MICROS_TCP_SYN_SENT: return "SYN_SENT";
    case MICROS_TCP_SYN_RCVD: return "SYN_RECV";
    case MICROS_TCP_ESTABLISHED: return "ESTABLISHED";
    case MICROS_TCP_FIN_WAIT_1: return "FIN_WAIT1";
    case MICROS_TCP_FIN_WAIT_2: return "FIN_WAIT2";
    case MICROS_TCP_CLOSE_WAIT: return "CLOSE_WAIT";
    case MICROS_TCP_CLOSING: return "CLOSING";
    case MICROS_TCP_LAST_ACK: return "LAST_ACK";
    case MICROS_TCP_TIME_WAIT: return "TIME_WAIT";
    default: return "UNKNOWN";
    }
}

static size_t append_sock_endpoint(
    char *dst,
    size_t cap,
    size_t pos,
    uint8_t domain,
    const uint8_t ip[16],
    uint16_t port
)
{
    if (domain == MICROS_VFS_AF_INET6) {
        pos = vfs_virt_append_str(dst, cap, pos, "[");
        pos = append_ipv6(dst, cap, pos, ip);
        pos = vfs_virt_append_str(dst, cap, pos, "]:");
    } else {
        pos = append_ipv4_bytes(dst, cap, pos, ip);
        pos = vfs_virt_append_str(dst, cap, pos, ":");
    }
    return vfs_virt_append_u64(dst, cap, pos, port);
}

static const char *fw_action_str(uint8_t a)
{
    switch (a) {
    case MICROS_NET_FW_ACT_ALLOW: return "allow";
    case MICROS_NET_FW_ACT_DROP: return "drop";
    case MICROS_NET_FW_ACT_REJECT: return "reject";
    default: return "unknown";
    }
}

static const char *fw_proto_str(uint8_t p)
{
    switch (p) {
    case 0U: return "any";
    case MICROS_VFS_IPPROTO_ICMP: return "icmp";
    case MICROS_VFS_IPPROTO_TCP: return "tcp";
    case MICROS_VFS_IPPROTO_UDP: return "udp";
    case MICROS_VFS_IPPROTO_ICMPV6: return "icmpv6";
    default: return "other";
    }
}

static char vfs_veth_route_names[MICROS_NET_VETH_EP_CAPACITY][16];
static char vfs_bridge_route_names[MICROS_NET_BRIDGE_CAPACITY][16];

static void vfs_load_ns_iface_names(uint8_t caller_ns, const struct micros_vfs_io *io)
{
    vfs_zero_bytes(vfs_veth_route_names, sizeof(vfs_veth_route_names));
    vfs_zero_bytes(vfs_bridge_route_names, sizeof(vfs_bridge_route_names));
    if (io == NULL) {
        return;
    }
    if (io->query_net_netns != NULL) {
        vfs_zero_bytes(&vfs_net_snap_scratch.netns, sizeof(vfs_net_snap_scratch.netns));
        if (io->query_net_netns(io->context, caller_ns, &vfs_net_snap_scratch.netns)) {
            uint32_t vc = vfs_net_snap_scratch.netns.veth_count <= MICROS_NET_VETH_EP_CAPACITY
                ? vfs_net_snap_scratch.netns.veth_count : MICROS_NET_VETH_EP_CAPACITY;

            for (uint32_t vi = 0U; vi < vc; ++vi) {
                const struct micros_net_veth_info *ve = &vfs_net_snap_scratch.netns.veths[vi];

                if (ve->slot < MICROS_NET_VETH_EP_CAPACITY && ve->net_ns == caller_ns) {
                    vfs_copy_bytes(vfs_veth_route_names[ve->slot], ve->name, 15U);
                    vfs_veth_route_names[ve->slot][15] = '\0';
                }
            }
        }
    }
    if (io->query_net_bridge != NULL) {
        vfs_zero_bytes(&vfs_net_snap_scratch.bridge, sizeof(vfs_net_snap_scratch.bridge));
        if (io->query_net_bridge(io->context, caller_ns, &vfs_net_snap_scratch.bridge)) {
            uint32_t bc = vfs_net_snap_scratch.bridge.bridge_count <= MICROS_NET_BRIDGE_CAPACITY
                ? vfs_net_snap_scratch.bridge.bridge_count : MICROS_NET_BRIDGE_CAPACITY;

            for (uint32_t bi = 0U; bi < bc; ++bi) {
                const struct micros_net_bridge_info *be = &vfs_net_snap_scratch.bridge.bridges[bi];

                if (be->slot < MICROS_NET_BRIDGE_CAPACITY && be->net_ns == caller_ns) {
                    vfs_copy_bytes(vfs_bridge_route_names[be->slot], be->name, 15U);
                    vfs_bridge_route_names[be->slot][15] = '\0';
                }
            }
        }
    }
}

static const char *fw_iface_str(uint8_t iface)
{
    if (MICROS_NET_IFACE_IS_VETH(iface)) {
        const char *vn = vfs_veth_route_names[MICROS_NET_IFACE_VETH_SLOT(iface)];

        return vn[0] != '\0' ? vn : "veth";
    }
    if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
        const char *bn = vfs_bridge_route_names[MICROS_NET_IFACE_BRIDGE_SLOT(iface)];

        return bn[0] != '\0' ? bn : "br";
    }
    switch (iface) {
    case MICROS_NET_IFACE_ETH0: return "eth0";
    case MICROS_NET_IFACE_LO: return "lo";
    case MICROS_NET_IFACE_WG0: return "wg0";
    default: return "any";
    }
}

static size_t append_b64_32(char *dst, size_t cap, size_t pos, const uint8_t in[32])
{
    static const char k_b64[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    for (size_t i = 0U; i < 30U; i += 3U) {
        uint32_t v = ((uint32_t)in[i] << 16)
            | ((uint32_t)in[i + 1U] << 8)
            | (uint32_t)in[i + 2U];

        if (pos < cap) dst[pos++] = k_b64[(v >> 18) & 63U];
        if (pos < cap) dst[pos++] = k_b64[(v >> 12) & 63U];
        if (pos < cap) dst[pos++] = k_b64[(v >> 6) & 63U];
        if (pos < cap) dst[pos++] = k_b64[v & 63U];
    }
    uint32_t v = ((uint32_t)in[30] << 16) | ((uint32_t)in[31] << 8);

    if (pos < cap) dst[pos++] = k_b64[(v >> 18) & 63U];
    if (pos < cap) dst[pos++] = k_b64[(v >> 12) & 63U];
    if (pos < cap) dst[pos++] = k_b64[(v >> 6) & 63U];
    if (pos < cap) dst[pos++] = '=';
    return pos;
}

static size_t format_proc_net_wg(
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    bool ok = false;

    vfs_zero_bytes(&vfs_net_snap_scratch.wg, sizeof(vfs_net_snap_scratch.wg));
    if (io != NULL && io->query_net_wg != NULL) {
        ok = io->query_net_wg(io->context, &vfs_net_snap_scratch.wg);
    }
    const struct micros_net_wg_snapshot *wg = &vfs_net_snap_scratch.wg;

    pos = vfs_virt_append_str(buf, cap, pos, "wg0 ");
    pos = vfs_virt_append_str(
        buf, cap, pos,
        (ok && (wg->flags & MICROS_NET_WG_SNAP_LINK_UP) != 0U) ? "UP" : "DOWN"
    );
    pos = vfs_virt_append_str(buf, cap, pos, " port=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->listen_port : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " mtu=");
    pos = vfs_virt_append_u64(buf, cap, pos, (ok && wg->mtu != 0U) ? wg->mtu : MICROS_NET_WG_MTU_DEFAULT);
    pos = vfs_virt_append_str(buf, cap, pos, " pub=");
    if (ok && (wg->flags & MICROS_NET_WG_SNAP_HAS_PRIVKEY) != 0U) {
        pos = append_b64_32(buf, cap, pos, wg->public_key);
    } else {
        pos = vfs_virt_append_str(buf, cap, pos, "none");
    }
    pos = vfs_virt_append_str(buf, cap, pos, " ipv4=");
    pos = append_ipv4_be(buf, cap, pos, ok ? wg->ipv4_be : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " mask=");
    pos = append_ipv4_be(buf, cap, pos, ok ? wg->netmask_be : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " ipv6=");
    if (ok && !ipv6_is_all_zero(wg->ipv6)) {
        pos = append_ipv6(buf, cap, pos, wg->ipv6);
        pos = vfs_virt_append_str(buf, cap, pos, "/");
        pos = vfs_virt_append_u64(buf, cap, pos, wg->ipv6_prefix_len != 0U ? wg->ipv6_prefix_len : 64U);
    } else {
        pos = vfs_virt_append_str(buf, cap, pos, "-");
    }
    pos = vfs_virt_append_str(buf, cap, pos, " peers=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->peer_count : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " rx_pkts=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->rx_packets : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " rx_bytes=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->rx_bytes : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " tx_pkts=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->tx_packets : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " tx_bytes=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->tx_bytes : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " rx_drops=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->rx_drops : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " handshakes=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->handshakes_ok : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " replay_drops=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->replay_drops : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " ckr_drops=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? wg->ckr_drops : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");
    if (!ok) {
        return pos;
    }

    uint8_t n = wg->peer_count <= MICROS_NET_WG_PEER_CAPACITY
        ? wg->peer_count : MICROS_NET_WG_PEER_CAPACITY;

    for (uint8_t i = 0U; i < n; ++i) {
        const struct micros_net_wg_peer_info *p = &wg->peers[i];
        size_t row_start = pos;

        pos = vfs_virt_append_str(buf, cap, pos, "peer ");
        pos = append_b64_32(buf, cap, pos, p->public_key);
        pos = vfs_virt_append_str(buf, cap, pos, " endpoint=");
        if (p->endpoint_family == 4U && p->endpoint_port != 0U) {
            uint32_t ep4 = (uint32_t)p->endpoint_ip[0]
                | ((uint32_t)p->endpoint_ip[1] << 8)
                | ((uint32_t)p->endpoint_ip[2] << 16)
                | ((uint32_t)p->endpoint_ip[3] << 24);

            pos = append_ipv4_be(buf, cap, pos, ep4);
            pos = vfs_virt_append_str(buf, cap, pos, ":");
            pos = vfs_virt_append_u64(buf, cap, pos, p->endpoint_port);
        } else if (p->endpoint_family == 6U && p->endpoint_port != 0U) {
            pos = vfs_virt_append_str(buf, cap, pos, "[");
            pos = append_ipv6(buf, cap, pos, p->endpoint_ip);
            pos = vfs_virt_append_str(buf, cap, pos, "]:");
            pos = vfs_virt_append_u64(buf, cap, pos, p->endpoint_port);
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, "none");
        }
        pos = vfs_virt_append_str(buf, cap, pos, " psk=");
        pos = vfs_virt_append_str(buf, cap, pos, p->has_psk != 0U ? "yes" : "no");
        pos = vfs_virt_append_str(buf, cap, pos, " session=");
        pos = vfs_virt_append_str(buf, cap, pos, p->has_session != 0U ? "up" : "none");
        pos = vfs_virt_append_str(buf, cap, pos, " keepalive=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->keepalive_sec);
        pos = vfs_virt_append_str(buf, cap, pos, " handshake_ms=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->latest_handshake_ms);
        pos = vfs_virt_append_str(buf, cap, pos, " rx_bytes=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->rx_bytes);
        pos = vfs_virt_append_str(buf, cap, pos, " tx_bytes=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->tx_bytes);
        pos = vfs_virt_append_str(buf, cap, pos, " rx_pkts=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->rx_packets);
        pos = vfs_virt_append_str(buf, cap, pos, " tx_pkts=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->tx_packets);
        pos = vfs_virt_append_str(buf, cap, pos, " allowed=");
        uint8_t ac = p->allowed_count <= MICROS_NET_WG_ALLOWED_IPS_MAX
            ? p->allowed_count : MICROS_NET_WG_ALLOWED_IPS_MAX;

        if (ac == 0U) {
            pos = vfs_virt_append_str(buf, cap, pos, "none");
        } else {
            for (uint8_t j = 0U; j < ac; ++j) {
                if (j > 0U) {
                    pos = vfs_virt_append_str(buf, cap, pos, ",");
                }
                if (p->allowed[j].family == 6U) {
                    pos = append_ipv6(buf, cap, pos, p->allowed[j].ip);
                } else {
                    uint32_t a4 = (uint32_t)p->allowed[j].ip[0]
                        | ((uint32_t)p->allowed[j].ip[1] << 8)
                        | ((uint32_t)p->allowed[j].ip[2] << 16)
                        | ((uint32_t)p->allowed[j].ip[3] << 24);

                    pos = append_ipv4_be(buf, cap, pos, a4);
                }
                pos = vfs_virt_append_str(buf, cap, pos, "/");
                pos = vfs_virt_append_u64(buf, cap, pos, p->allowed[j].prefix_len);
            }
        }
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static size_t append_hex_u16_fixed4(char *dst, size_t cap, size_t pos, uint16_t val)
{
    static const char hex[] = "0123456789abcdef";

    for (int shift = 12; shift >= 0; shift -= 4) {
        if (pos < cap) {
            dst[pos++] = hex[(val >> shift) & 0xfU];
        }
    }
    return pos;
}

static size_t format_proc_net_fw_and_ct(
    uint16_t special,
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    vfs_load_ns_iface_names(caller_ns, io);
    if (special == MICROS_VFS_VIRT_PROC_NET_FW) {
        bool ok = false;

        vfs_zero_bytes(&vfs_net_snap_scratch.fw, sizeof(vfs_net_snap_scratch.fw));
        if (io != NULL) {
            if (io->query_net_fw_ns != NULL) {
                ok = io->query_net_fw_ns(io->context, caller_ns, &vfs_net_snap_scratch.fw);
            } else if (caller_ns == 0U && io->query_net_fw != NULL) {
                ok = io->query_net_fw(io->context, &vfs_net_snap_scratch.fw);
            }
        }
        const struct micros_net_fw_snapshot *fw = &vfs_net_snap_scratch.fw;

        pos = vfs_virt_append_str(buf, cap, pos, "fw enabled=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->enabled : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " in_policy=");
        pos = vfs_virt_append_str(buf, cap, pos, ok ? fw_action_str(fw->in_policy) : "allow");
        pos = vfs_virt_append_str(buf, cap, pos, " out_policy=");
        pos = vfs_virt_append_str(buf, cap, pos, ok ? fw_action_str(fw->out_policy) : "allow");
        pos = vfs_virt_append_str(buf, cap, pos, " skip_lo=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->skip_lo : 1U);
        pos = vfs_virt_append_str(buf, cap, pos, " rules=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->rule_count : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " conntrack=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->conntrack_count : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " in_def_pkts=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->default_in_packets : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " in_def_bytes=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->default_in_bytes : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " out_def_pkts=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->default_out_packets : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " out_def_bytes=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->default_out_bytes : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " reject_sent=");
        pos = vfs_virt_append_u64(buf, cap, pos, ok ? fw->reject_sent : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, "\nid dir action af proto iface src dst sport dport flags pkts bytes\n");
        if (!ok) {
            return pos;
        }
        uint16_t cnt = fw->rule_count <= MICROS_NET_FW_RULE_CAPACITY
            ? fw->rule_count : MICROS_NET_FW_RULE_CAPACITY;

        for (uint16_t i = 0U; i < cnt; ++i) {
            const struct micros_net_fw_rule_info *r = &fw->rules[i];
            size_t row_start = pos;

            pos = vfs_virt_append_u64(buf, cap, pos, r->id);
            pos = vfs_virt_append_str(buf, cap, pos, r->dir == MICROS_NET_FW_DIR_IN ? " in " : " out ");
            pos = vfs_virt_append_str(buf, cap, pos, fw_action_str(r->action));
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_str(
                buf, cap, pos,
                r->family == MICROS_NET_FW_AF_IPV4 ? "ipv4"
                    : (r->family == MICROS_NET_FW_AF_IPV6 ? "ipv6" : "any")
            );
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_str(buf, cap, pos, fw_proto_str(r->proto));
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_str(buf, cap, pos, fw_iface_str(r->iface));
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            if (r->src_prefix == 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "any");
            } else if (r->family == MICROS_NET_FW_AF_IPV6) {
                pos = append_ipv6(buf, cap, pos, r->src_ip);
                pos = vfs_virt_append_str(buf, cap, pos, "/");
                pos = vfs_virt_append_u64(buf, cap, pos, r->src_prefix);
            } else {
                uint32_t v4 = (uint32_t)r->src_ip[0]
                    | ((uint32_t)r->src_ip[1] << 8)
                    | ((uint32_t)r->src_ip[2] << 16)
                    | ((uint32_t)r->src_ip[3] << 24);
                pos = append_ipv4_be(buf, cap, pos, v4);
                pos = vfs_virt_append_str(buf, cap, pos, "/");
                pos = vfs_virt_append_u64(buf, cap, pos, r->src_prefix);
            }
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            if (r->dst_prefix == 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "any");
            } else if (r->family == MICROS_NET_FW_AF_IPV6) {
                pos = append_ipv6(buf, cap, pos, r->dst_ip);
                pos = vfs_virt_append_str(buf, cap, pos, "/");
                pos = vfs_virt_append_u64(buf, cap, pos, r->dst_prefix);
            } else {
                uint32_t v4 = (uint32_t)r->dst_ip[0]
                    | ((uint32_t)r->dst_ip[1] << 8)
                    | ((uint32_t)r->dst_ip[2] << 16)
                    | ((uint32_t)r->dst_ip[3] << 24);
                pos = append_ipv4_be(buf, cap, pos, v4);
                pos = vfs_virt_append_str(buf, cap, pos, "/");
                pos = vfs_virt_append_u64(buf, cap, pos, r->dst_prefix);
            }
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            if (r->sport_min == 0U && r->sport_max == 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "any");
            } else {
                pos = vfs_virt_append_u64(buf, cap, pos, r->sport_min);
                pos = vfs_virt_append_str(buf, cap, pos, ":");
                pos = vfs_virt_append_u64(buf, cap, pos, r->sport_max);
            }
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            if (r->dport_min == 0U && r->dport_max == 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "any");
            } else {
                pos = vfs_virt_append_u64(buf, cap, pos, r->dport_min);
                pos = vfs_virt_append_str(buf, cap, pos, ":");
                pos = vfs_virt_append_u64(buf, cap, pos, r->dport_max);
            }
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            if (r->flags == 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "none");
            } else {
                bool first = true;
                if ((r->flags & MICROS_NET_FW_RULE_TCP_SYN) != 0U) {
                    pos = vfs_virt_append_str(buf, cap, pos, "syn");
                    first = false;
                }
                if ((r->flags & MICROS_NET_FW_RULE_NOSTATE) != 0U) {
                    if (!first) {
                        pos = vfs_virt_append_str(buf, cap, pos, ",");
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, "nostate");
                }
            }
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, r->packets);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, r->bytes);
            if (pos >= cap) {
                pos = row_start;
                break;
            }
            buf[pos++] = '\n';
        }
        return pos;
    }

    /* MICROS_VFS_VIRT_PROC_NET_CONNTRACK */
    bool ok = false;

    vfs_zero_bytes(&vfs_net_snap_scratch.ct, sizeof(vfs_net_snap_scratch.ct));
    if (io != NULL) {
        if (io->query_net_conntrack_ns != NULL) {
            ok = io->query_net_conntrack_ns(io->context, caller_ns, &vfs_net_snap_scratch.ct);
        } else if (caller_ns == 0U && io->query_net_conntrack != NULL) {
            ok = io->query_net_conntrack(io->context, &vfs_net_snap_scratch.ct);
        }
    }
    pos = vfs_virt_append_str(buf, cap, pos, "id af proto state iface orig reply ttl_ms pkts bytes\n");
    if (!ok) {
        return pos;
    }
    const struct micros_net_conntrack_snapshot *cts = &vfs_net_snap_scratch.ct;
    uint32_t cnt = cts->count <= MICROS_NET_CONNTRACK_CAPACITY
        ? cts->count : MICROS_NET_CONNTRACK_CAPACITY;

    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct micros_net_conntrack_info *e = &cts->entries[i];
        size_t row_start = pos;
        const char *st = e->ct_state == MICROS_NET_CT_ESTABLISHED ? "ESTABLISHED"
            : (e->ct_state == MICROS_NET_CT_CLOSING ? "CLOSING" : "NEW");

        pos = vfs_virt_append_u64(buf, cap, pos, e->id);
        pos = vfs_virt_append_str(buf, cap, pos, e->family == MICROS_NET_FW_AF_IPV6 ? " ipv6 " : " ipv4 ");
        pos = vfs_virt_append_str(buf, cap, pos, fw_proto_str(e->proto));
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_str(buf, cap, pos, st);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_str(buf, cap, pos, fw_iface_str(e->iface));
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        if (e->family == MICROS_NET_FW_AF_IPV6) {
            pos = vfs_virt_append_str(buf, cap, pos, "[");
            pos = append_ipv6(buf, cap, pos, e->orig_ip);
            pos = vfs_virt_append_str(buf, cap, pos, "]:");
            pos = vfs_virt_append_u64(buf, cap, pos, e->orig_port);
            pos = vfs_virt_append_str(buf, cap, pos, " [");
            pos = append_ipv6(buf, cap, pos, e->reply_ip);
            pos = vfs_virt_append_str(buf, cap, pos, "]:");
            pos = vfs_virt_append_u64(buf, cap, pos, e->reply_port);
        } else {
            uint32_t o4 = (uint32_t)e->orig_ip[0] | ((uint32_t)e->orig_ip[1] << 8)
                | ((uint32_t)e->orig_ip[2] << 16) | ((uint32_t)e->orig_ip[3] << 24);
            uint32_t r4 = (uint32_t)e->reply_ip[0] | ((uint32_t)e->reply_ip[1] << 8)
                | ((uint32_t)e->reply_ip[2] << 16) | ((uint32_t)e->reply_ip[3] << 24);
            pos = append_ipv4_be(buf, cap, pos, o4);
            pos = vfs_virt_append_str(buf, cap, pos, ":");
            pos = vfs_virt_append_u64(buf, cap, pos, e->orig_port);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, r4);
            pos = vfs_virt_append_str(buf, cap, pos, ":");
            pos = vfs_virt_append_u64(buf, cap, pos, e->reply_port);
        }
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, e->ttl_ms);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, e->packets);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, e->bytes);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}


static size_t format_proc_net_netns(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    if (io == NULL || io->query_net_netns == NULL) {
        pos = vfs_virt_append_str(buf, cap, pos, "ns id=");
        pos = vfs_virt_append_u64(buf, cap, pos, caller_ns);
        pos = vfs_virt_append_str(buf, cap, pos, " ifaces=1 sockets=0 routes=1 lo_rx=0 lo_tx=0\n");
        return pos;
    }
    vfs_zero_bytes(&vfs_net_snap_scratch.netns, sizeof(vfs_net_snap_scratch.netns));
    if (!io->query_net_netns(io->context, caller_ns, &vfs_net_snap_scratch.netns)) {
        return pos;
    }
    const struct micros_net_netns_snapshot *ns = &vfs_net_snap_scratch.netns;
    uint32_t ncnt = ns->ns_count <= MICROS_NET_NS_MAX ? ns->ns_count : MICROS_NET_NS_MAX;

    for (uint32_t i = 0U; i < ncnt; ++i) {
        const struct micros_net_ns_info *ni = &ns->namespaces[i];
        size_t row_start = pos;

        pos = vfs_virt_append_str(buf, cap, pos, "ns id=");
        pos = vfs_virt_append_u64(buf, cap, pos, ni->id);
        pos = vfs_virt_append_str(buf, cap, pos, " ifaces=");
        pos = vfs_virt_append_u64(buf, cap, pos, ni->iface_count);
        pos = vfs_virt_append_str(buf, cap, pos, " sockets=");
        pos = vfs_virt_append_u64(buf, cap, pos, ni->socket_count);
        pos = vfs_virt_append_str(buf, cap, pos, " routes=");
        pos = vfs_virt_append_u64(buf, cap, pos, ni->route_count);
        pos = vfs_virt_append_str(buf, cap, pos, " lo_rx=");
        pos = vfs_virt_append_u64(buf, cap, pos, ni->lo_rx_packets);
        pos = vfs_virt_append_str(buf, cap, pos, " lo_tx=");
        pos = vfs_virt_append_u64(buf, cap, pos, ni->lo_tx_packets);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    uint32_t vcnt = ns->veth_count <= MICROS_NET_VETH_EP_CAPACITY
        ? ns->veth_count : MICROS_NET_VETH_EP_CAPACITY;

    for (uint32_t i = 0U; i < vcnt; ++i) {
        const struct micros_net_veth_info *vi = &ns->veths[i];
        size_t row_start = pos;

        pos = vfs_virt_append_str(buf, cap, pos, "veth slot=");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->slot);
        pos = vfs_virt_append_str(buf, cap, pos, " name=");
        pos = vfs_virt_append_str(buf, cap, pos, vi->name);
        pos = vfs_virt_append_str(buf, cap, pos, " ns=");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->net_ns);
        pos = vfs_virt_append_str(buf, cap, pos, " peer=");
        pos = vfs_virt_append_str(buf, cap, pos, vi->peer_name[0] != '\0' ? vi->peer_name : "-");
        pos = vfs_virt_append_str(buf, cap, pos, " peer_ns=");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->peer_net_ns);
        pos = vfs_virt_append_str(buf, cap, pos, " state=");
        pos = vfs_virt_append_str(buf, cap, pos, vi->link_up != 0U ? "UP" : "DOWN");
        pos = vfs_virt_append_str(buf, cap, pos, " peer_state=");
        pos = vfs_virt_append_str(buf, cap, pos, vi->peer_link_up != 0U ? "UP" : "DOWN");
        pos = vfs_virt_append_str(buf, cap, pos, " mtu=");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->mtu != 0U ? vi->mtu : MICROS_NET_MTU_DEFAULT);
        pos = vfs_virt_append_str(buf, cap, pos, " mac=");
        pos = append_mac(buf, cap, pos, vi->mac);
        pos = vfs_virt_append_str(buf, cap, pos, " ip=");
        if (vi->ipv4_be != 0U) {
            pos = append_ipv4_be(buf, cap, pos, vi->ipv4_be);
            pos = vfs_virt_append_str(buf, cap, pos, "/");
            pos = vfs_virt_append_u64(buf, cap, pos, vi->ipv4_prefix_len != 0U ? vi->ipv4_prefix_len : 24U);
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, "-");
        }
        pos = vfs_virt_append_str(buf, cap, pos, " ip6=");
        if (!ipv6_is_all_zero(vi->ipv6)) {
            pos = append_ipv6(buf, cap, pos, vi->ipv6);
            pos = vfs_virt_append_str(buf, cap, pos, "/");
            pos = vfs_virt_append_u64(buf, cap, pos, vi->ipv6_prefix_len != 0U ? vi->ipv6_prefix_len : 64U);
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, "-");
        }
        pos = vfs_virt_append_str(buf, cap, pos, " rx=");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->rx_packets);
        pos = vfs_virt_append_str(buf, cap, pos, "/");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->rx_bytes);
        pos = vfs_virt_append_str(buf, cap, pos, " tx=");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->tx_packets);
        pos = vfs_virt_append_str(buf, cap, pos, "/");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->tx_bytes);
        pos = vfs_virt_append_str(buf, cap, pos, " drops=");
        pos = vfs_virt_append_u64(buf, cap, pos, vi->rx_drops);
        if (vi->master_bridge < MICROS_NET_BRIDGE_CAPACITY) {
            pos = vfs_virt_append_str(buf, cap, pos, " master_slot=");
            pos = vfs_virt_append_u64(buf, cap, pos, vi->master_bridge);
        }
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static const char *nat_proto_str(uint8_t proto)
{
    if (proto == MICROS_VFS_IPPROTO_TCP) return "tcp";
    if (proto == MICROS_VFS_IPPROTO_UDP) return "udp";
    if (proto == MICROS_VFS_IPPROTO_ICMP) return "icmp";
    return "other";
}

static size_t format_proc_net_nat(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    if (io == NULL || io->query_net_nat == NULL) {
        return vfs_virt_append_str(
            buf, cap, pos,
            "nat ip_forward=0 masquerade=0 fwd_pkts=0 fwd_bytes=0 fwd_drops=0 snat_pkts=0 dnat_pkts=0 nat_drops=0 ipv6_forward=0 v6_fwd_pkts=0 v6_fwd_bytes=0 v6_fwd_drops=0\n"
        );
    }
    vfs_zero_bytes(&vfs_net_snap_scratch.nat, sizeof(vfs_net_snap_scratch.nat));
    if (!io->query_net_nat(io->context, caller_ns, &vfs_net_snap_scratch.nat)) {
        return vfs_virt_append_str(
            buf, cap, pos,
            "nat ip_forward=0 masquerade=0 fwd_pkts=0 fwd_bytes=0 fwd_drops=0 snat_pkts=0 dnat_pkts=0 nat_drops=0 ipv6_forward=0 v6_fwd_pkts=0 v6_fwd_bytes=0 v6_fwd_drops=0\n"
        );
    }
    const struct micros_net_nat_snapshot *ns = &vfs_net_snap_scratch.nat;

    pos = vfs_virt_append_str(buf, cap, pos, "nat ip_forward=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->ip_forward);
    pos = vfs_virt_append_str(buf, cap, pos, " masquerade=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->masquerade);
    pos = vfs_virt_append_str(buf, cap, pos, " fwd_pkts=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->fwd_packets);
    pos = vfs_virt_append_str(buf, cap, pos, " fwd_bytes=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->fwd_bytes);
    pos = vfs_virt_append_str(buf, cap, pos, " fwd_drops=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->fwd_drops);
    pos = vfs_virt_append_str(buf, cap, pos, " snat_pkts=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->snat_packets);
    pos = vfs_virt_append_str(buf, cap, pos, " dnat_pkts=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->dnat_packets);
    pos = vfs_virt_append_str(buf, cap, pos, " nat_drops=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->nat_drops);
    pos = vfs_virt_append_str(buf, cap, pos, " ipv6_forward=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->ipv6_forward);
    pos = vfs_virt_append_str(buf, cap, pos, " v6_fwd_pkts=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->v6_fwd_packets);
    pos = vfs_virt_append_str(buf, cap, pos, " v6_fwd_bytes=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->v6_fwd_bytes);
    pos = vfs_virt_append_str(buf, cap, pos, " v6_fwd_drops=");
    pos = vfs_virt_append_u64(buf, cap, pos, ns->v6_fwd_drops);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");

    uint32_t rcnt = ns->dnat_rule_count <= MICROS_NET_DNAT_RULE_CAPACITY
        ? ns->dnat_rule_count : MICROS_NET_DNAT_RULE_CAPACITY;

    for (uint32_t i = 0U; i < rcnt; ++i) {
        const struct micros_net_dnat_rule_info *r = &ns->dnat_rules[i];
        size_t row_start = pos;

        pos = vfs_virt_append_str(buf, cap, pos, "dnat ");
        pos = vfs_virt_append_u64(buf, cap, pos, i + 1U);
        pos = vfs_virt_append_str(buf, cap, pos, " id=");
        pos = vfs_virt_append_u64(buf, cap, pos, r->id);
        pos = vfs_virt_append_str(buf, cap, pos, " proto=");
        pos = vfs_virt_append_str(buf, cap, pos, nat_proto_str(r->proto));
        pos = vfs_virt_append_str(buf, cap, pos, " ext_port=");
        pos = vfs_virt_append_u64(buf, cap, pos, r->ext_port);
        pos = vfs_virt_append_str(buf, cap, pos, " dst=");
        pos = append_ipv4_be(buf, cap, pos, r->dst_ip_be);
        pos = vfs_virt_append_str(buf, cap, pos, ":");
        pos = vfs_virt_append_u64(buf, cap, pos, r->dst_port);
        pos = vfs_virt_append_str(buf, cap, pos, " pkts=");
        pos = vfs_virt_append_u64(buf, cap, pos, r->packets);
        pos = vfs_virt_append_str(buf, cap, pos, " bytes=");
        pos = vfs_virt_append_u64(buf, cap, pos, r->bytes);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }

    uint32_t ecnt = ns->entry_count <= MICROS_NET_NAT_ENTRY_CAPACITY
        ? ns->entry_count : MICROS_NET_NAT_ENTRY_CAPACITY;

    for (uint32_t i = 0U; i < ecnt; ++i) {
        const struct micros_net_nat_entry_info *e = &ns->entries[i];
        size_t row_start = pos;

        pos = vfs_virt_append_str(buf, cap, pos, "entry id=");
        pos = vfs_virt_append_u64(buf, cap, pos, e->id);
        pos = vfs_virt_append_str(buf, cap, pos, " type=");
        pos = vfs_virt_append_str(buf, cap, pos, e->is_dnat != 0U ? "dnat" : "snat");
        pos = vfs_virt_append_str(buf, cap, pos, " proto=");
        pos = vfs_virt_append_str(buf, cap, pos, nat_proto_str(e->proto));
        pos = vfs_virt_append_str(buf, cap, pos, " ns=");
        pos = vfs_virt_append_u64(buf, cap, pos, e->inner_ns);
        pos = vfs_virt_append_str(buf, cap, pos, " orig=");
        pos = append_ipv4_be(buf, cap, pos, e->orig_src_be);
        pos = vfs_virt_append_str(buf, cap, pos, ":");
        pos = vfs_virt_append_u64(buf, cap, pos, e->orig_sport);
        pos = vfs_virt_append_str(buf, cap, pos, "->");
        pos = append_ipv4_be(buf, cap, pos, e->orig_dst_be);
        pos = vfs_virt_append_str(buf, cap, pos, ":");
        pos = vfs_virt_append_u64(buf, cap, pos, e->orig_dport);
        pos = vfs_virt_append_str(buf, cap, pos, " nat=");
        pos = append_ipv4_be(buf, cap, pos, e->nat_ip_be);
        pos = vfs_virt_append_str(buf, cap, pos, ":");
        pos = vfs_virt_append_u64(buf, cap, pos, e->nat_port);
        pos = vfs_virt_append_str(buf, cap, pos, " ttl_ms=");
        pos = vfs_virt_append_u64(buf, cap, pos, e->ttl_ms);
        pos = vfs_virt_append_str(buf, cap, pos, " pkts=");
        pos = vfs_virt_append_u64(buf, cap, pos, e->packets);
        pos = vfs_virt_append_str(buf, cap, pos, " bytes=");
        pos = vfs_virt_append_u64(buf, cap, pos, e->bytes);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

static size_t format_proc_net_bridge(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    if (io == NULL || io->query_net_bridge == NULL) {
        return pos;
    }
    vfs_load_ns_iface_names(caller_ns, io);
    vfs_zero_bytes(&vfs_net_snap_scratch.bridge, sizeof(vfs_net_snap_scratch.bridge));
    if (!io->query_net_bridge(io->context, caller_ns, &vfs_net_snap_scratch.bridge)) {
        return pos;
    }
    const struct micros_net_bridge_snapshot *bs = &vfs_net_snap_scratch.bridge;
    uint32_t bcnt = bs->bridge_count <= MICROS_NET_BRIDGE_CAPACITY
        ? bs->bridge_count : MICROS_NET_BRIDGE_CAPACITY;

    for (uint32_t i = 0U; i < bcnt; ++i) {
        const struct micros_net_bridge_info *bi = &bs->bridges[i];
        size_t row_start = pos;

        pos = vfs_virt_append_str(buf, cap, pos, "bridge slot=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->slot);
        pos = vfs_virt_append_str(buf, cap, pos, " name=");
        pos = vfs_virt_append_str(buf, cap, pos, bi->name);
        pos = vfs_virt_append_str(buf, cap, pos, " ns=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->net_ns);
        pos = vfs_virt_append_str(buf, cap, pos, " state=");
        pos = vfs_virt_append_str(buf, cap, pos, bi->link_up != 0U ? "UP" : "DOWN");
        pos = vfs_virt_append_str(buf, cap, pos, " mtu=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->mtu != 0U ? bi->mtu : MICROS_NET_MTU_DEFAULT);
        pos = vfs_virt_append_str(buf, cap, pos, " mac=");
        pos = append_mac(buf, cap, pos, bi->mac);
        pos = vfs_virt_append_str(buf, cap, pos, " ip=");
        if (bi->ipv4_be != 0U) {
            pos = append_ipv4_be(buf, cap, pos, bi->ipv4_be);
            pos = vfs_virt_append_str(buf, cap, pos, "/");
            pos = vfs_virt_append_u64(buf, cap, pos, bi->ipv4_prefix_len != 0U ? bi->ipv4_prefix_len : 24U);
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, "-");
        }
        pos = vfs_virt_append_str(buf, cap, pos, " ip6=");
        if (!ipv6_is_all_zero(bi->ipv6)) {
            pos = append_ipv6(buf, cap, pos, bi->ipv6);
            pos = vfs_virt_append_str(buf, cap, pos, "/");
            pos = vfs_virt_append_u64(buf, cap, pos, bi->ipv6_prefix_len != 0U ? bi->ipv6_prefix_len : 64U);
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, "-");
        }
        pos = vfs_virt_append_str(buf, cap, pos, " ports=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->port_count);
        pos = vfs_virt_append_str(buf, cap, pos, " fdb=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->fdb_count);
        pos = vfs_virt_append_str(buf, cap, pos, " fdb_hits=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->fdb_hits);
        pos = vfs_virt_append_str(buf, cap, pos, " floods=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->flood_packets);
        pos = vfs_virt_append_str(buf, cap, pos, " rx=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->rx_packets);
        pos = vfs_virt_append_str(buf, cap, pos, "/");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->rx_bytes);
        pos = vfs_virt_append_str(buf, cap, pos, " tx=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->tx_packets);
        pos = vfs_virt_append_str(buf, cap, pos, "/");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->tx_bytes);
        pos = vfs_virt_append_str(buf, cap, pos, " drops=");
        pos = vfs_virt_append_u64(buf, cap, pos, bi->rx_drops);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';

        uint32_t fcnt = bi->fdb_count <= MICROS_NET_BRIDGE_FDB_CAPACITY
            ? bi->fdb_count : MICROS_NET_BRIDGE_FDB_CAPACITY;

        for (uint32_t f = 0U; f < fcnt; ++f) {
            const struct micros_net_bridge_fdb_info *fi = &bi->fdb[f];
            size_t fstart = pos;

            pos = vfs_virt_append_str(buf, cap, pos, "fdb bridge=");
            pos = vfs_virt_append_str(buf, cap, pos, bi->name);
            pos = vfs_virt_append_str(buf, cap, pos, " mac=");
            pos = append_mac(buf, cap, pos, fi->mac);
            pos = vfs_virt_append_str(buf, cap, pos, " port=");
            if (fi->port_slot < MICROS_NET_VETH_EP_CAPACITY
                && vfs_veth_route_names[fi->port_slot][0] != '\0') {
                pos = vfs_virt_append_str(buf, cap, pos, vfs_veth_route_names[fi->port_slot]);
            } else {
                pos = vfs_virt_append_u64(buf, cap, pos, fi->port_slot);
            }
            pos = vfs_virt_append_str(buf, cap, pos, " age_ms=");
            pos = vfs_virt_append_u64(buf, cap, pos, fi->age_ms);
            if (pos >= cap) {
                pos = fstart;
                break;
            }
            buf[pos++] = '\n';
        }
    }
    return pos;
}

static size_t format_proc_net_route6(
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;

    pos = vfs_virt_append_str(buf, cap, pos, "Iface Dest Prefix Gateway Flags Use Metric MTU\n");
    if (io == NULL || io->query_net_routes6_ns == NULL) {
        return pos;
    }
    vfs_load_ns_iface_names(caller_ns, io);
    vfs_zero_bytes(&vfs_net_snap_scratch.routes6, sizeof(vfs_net_snap_scratch.routes6));
    if (!io->query_net_routes6_ns(io->context, caller_ns, &vfs_net_snap_scratch.routes6)) {
        return pos;
    }
    const struct micros_net_route6_snapshot *rs = &vfs_net_snap_scratch.routes6;
    uint32_t cnt = rs->count <= MICROS_NET_ROUTE6_CAPACITY
        ? rs->count : MICROS_NET_ROUTE6_CAPACITY;

    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct micros_net_route6_info *r = &rs->routes[i];
        size_t row_start = pos;
        uint16_t rflags = (uint16_t)(r->flags & (MICROS_NET_RTF_UP | MICROS_NET_RTF_GATEWAY | MICROS_NET_RTF_HOST));

        pos = vfs_virt_append_str(buf, cap, pos, fw_iface_str(r->iface));
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = append_ipv6(buf, cap, pos, r->dest);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, r->prefix_len);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = append_ipv6(buf, cap, pos, r->gateway);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = append_hex_u16_fixed4(buf, cap, pos, rflags);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, r->use_count);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, r->metric);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, r->iface == MICROS_NET_IFACE_LO ? 65536U : (uint64_t)r->mtu);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

size_t vfs_proc_net_format(
    uint16_t special,
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    bool has_net = false;

    if (special == MICROS_VFS_VIRT_PROC_NET_NETNS) {
        return format_proc_net_netns(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_NAT) {
        return format_proc_net_nat(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_BRIDGE) {
        return format_proc_net_bridge(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_ROUTE6) {
        return format_proc_net_route6(caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_WG) {
        return format_proc_net_wg(caller_ns == 0U ? io : NULL, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_FW || special == MICROS_VFS_VIRT_PROC_NET_CONNTRACK) {
        return format_proc_net_fw_and_ct(special, caller_ns, io, buf, cap);
    }
    if (special == MICROS_VFS_VIRT_PROC_NET_ROUTE
        && io != NULL
        && (io->query_net_routes_ns != NULL || (caller_ns == 0U && io->query_net_routes != NULL))) {
        vfs_load_ns_iface_names(caller_ns, io);
        vfs_zero_bytes(&vfs_net_snap_scratch.routes, sizeof(vfs_net_snap_scratch.routes));
        bool got_rt = (io->query_net_routes_ns != NULL)
            ? io->query_net_routes_ns(io->context, caller_ns, &vfs_net_snap_scratch.routes)
            : io->query_net_routes(io->context, &vfs_net_snap_scratch.routes);

        if (got_rt) {
            pos = vfs_virt_append_str(
                buf, cap, pos,
                "Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT\n"
            );
            const struct micros_net_route_snapshot *rs = &vfs_net_snap_scratch.routes;
            uint32_t cnt = rs->count <= MICROS_NET_ROUTE_CAPACITY
                ? rs->count : MICROS_NET_ROUTE_CAPACITY;

            for (uint32_t i = 0U; i < cnt; ++i) {
                const struct micros_net_route_info *r = &rs->routes[i];
                size_t row_start = pos;
                uint16_t rflags = (uint16_t)(r->flags & (MICROS_NET_RTF_UP | MICROS_NET_RTF_GATEWAY | MICROS_NET_RTF_HOST));

                pos = vfs_virt_append_str(buf, cap, pos, fw_iface_str(r->iface));
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, r->dest_be);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, r->gateway_be);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = append_hex_u16_fixed4(buf, cap, pos, rflags);
                pos = vfs_virt_append_str(buf, cap, pos, " 0 ");
                pos = vfs_virt_append_u64(buf, cap, pos, r->use_count);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = vfs_virt_append_u64(buf, cap, pos, r->metric);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, r->mask_be);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = vfs_virt_append_u64(buf, cap, pos, r->iface == MICROS_NET_IFACE_LO ? 65536U : (uint64_t)r->mtu);
                pos = vfs_virt_append_str(buf, cap, pos, " 0 0");
                if (pos >= cap) {
                    pos = row_start;
                    break;
                }
                buf[pos++] = '\n';
            }
            return pos;
        }
    }

    vfs_zero_bytes(&vfs_net_info_scratch, sizeof(vfs_net_info_scratch));
    if (io != NULL) {
        if (io->query_net_info_ns != NULL) {
            has_net = io->query_net_info_ns(io->context, caller_ns, &vfs_net_info_scratch);
        } else if (caller_ns == 0U && io->query_net_info != NULL) {
            has_net = io->query_net_info(io->context, &vfs_net_info_scratch);
        }
    }

    if (special == MICROS_VFS_VIRT_PROC_NET_DEV) {
        pos = vfs_virt_append_str(
            buf, cap, pos,
            "iface state mtu mac ipv4 netmask gw dns ipv6_global ipv6_ll rx_pkts rx_bytes rx_drops tx_pkts tx_bytes\n"
        );
        pos = vfs_virt_append_str(
            buf, cap, pos,
            "lo UP 65536 00:00:00:00:00:00 127.0.0.1 255.0.0.0 0.0.0.0 0.0.0.0 ::1/128 - "
        );
        pos = vfs_virt_append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_rx_packets : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_rx_bytes : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " 0 ");
        pos = vfs_virt_append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_tx_packets : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, has_net ? vfs_net_info_scratch.lo_tx_bytes : 0U);
        pos = vfs_virt_append_str(buf, cap, pos, "\n");

        if (has_net && caller_ns == 0U) {
            const struct micros_net_info_snapshot *ns = &vfs_net_info_scratch;
            size_t row_start = pos;

            pos = vfs_virt_append_str(buf, cap, pos, "eth0 ");
            pos = vfs_virt_append_str(
                buf, cap, pos,
                (ns->flags & MICROS_NET_SNAP_FLAG_LINK_UP) != 0U ? "UP " : "DOWN "
            );
            pos = vfs_virt_append_u64(buf, cap, pos, ns->mtu != 0U ? ns->mtu : MICROS_NET_MTU_DEFAULT);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = append_mac(buf, cap, pos, ns->mac);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->ipv4_be);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->netmask_be);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->gateway_v4_be);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = append_ipv4_be(buf, cap, pos, ns->dns_v4_be);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            if (!ipv6_is_all_zero(ns->ipv6_global)) {
                pos = append_ipv6(buf, cap, pos, ns->ipv6_global);
                pos = vfs_virt_append_str(buf, cap, pos, "/");
                pos = vfs_virt_append_u64(buf, cap, pos, ns->ipv6_prefix_len != 0U ? ns->ipv6_prefix_len : 64U);
            } else {
                pos = vfs_virt_append_str(buf, cap, pos, "-");
            }
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            if (!ipv6_is_all_zero(ns->ipv6_ll)) {
                pos = append_ipv6(buf, cap, pos, ns->ipv6_ll);
                pos = vfs_virt_append_str(buf, cap, pos, "/64");
            } else {
                pos = vfs_virt_append_str(buf, cap, pos, "-");
            }
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, ns->rx_packets);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, ns->rx_bytes);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, ns->rx_drops);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, ns->tx_packets);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, ns->tx_bytes);
            if (pos >= cap) {
                pos = row_start;
            } else {
                buf[pos++] = '\n';
            }
        }
        if (caller_ns == 0U && io != NULL && io->query_net_wg != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.wg, sizeof(vfs_net_snap_scratch.wg));
            if (io->query_net_wg(io->context, &vfs_net_snap_scratch.wg)) {
                const struct micros_net_wg_snapshot *wg = &vfs_net_snap_scratch.wg;
                size_t row_start = pos;

                pos = vfs_virt_append_str(buf, cap, pos, "wg0 ");
                pos = vfs_virt_append_str(
                    buf, cap, pos,
                    (wg->flags & MICROS_NET_WG_SNAP_LINK_UP) != 0U ? "UP " : "DOWN "
                );
                pos = vfs_virt_append_u64(buf, cap, pos, wg->mtu != 0U ? wg->mtu : MICROS_NET_WG_MTU_DEFAULT);
                pos = vfs_virt_append_str(buf, cap, pos, " 00:00:00:00:00:00 ");
                pos = append_ipv4_be(buf, cap, pos, wg->ipv4_be);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = append_ipv4_be(buf, cap, pos, wg->netmask_be);
                pos = vfs_virt_append_str(buf, cap, pos, " 0.0.0.0 0.0.0.0 ");
                if (!ipv6_is_all_zero(wg->ipv6)) {
                    pos = append_ipv6(buf, cap, pos, wg->ipv6);
                    pos = vfs_virt_append_str(buf, cap, pos, "/");
                    pos = vfs_virt_append_u64(
                        buf, cap, pos,
                        wg->ipv6_prefix_len != 0U ? wg->ipv6_prefix_len : 64U
                    );
                } else {
                    pos = vfs_virt_append_str(buf, cap, pos, "-");
                }
                pos = vfs_virt_append_str(buf, cap, pos, " - ");
                pos = vfs_virt_append_u64(buf, cap, pos, wg->rx_packets);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = vfs_virt_append_u64(buf, cap, pos, wg->rx_bytes);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = vfs_virt_append_u64(buf, cap, pos, wg->rx_drops);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = vfs_virt_append_u64(buf, cap, pos, wg->tx_packets);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = vfs_virt_append_u64(buf, cap, pos, wg->tx_bytes);
                if (pos >= cap) {
                    pos = row_start;
                } else {
                    buf[pos++] = '\n';
                }
            }
        }
        if (io != NULL && io->query_net_netns != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.netns, sizeof(vfs_net_snap_scratch.netns));
            if (io->query_net_netns(io->context, caller_ns, &vfs_net_snap_scratch.netns)) {
                const struct micros_net_netns_snapshot *nns = &vfs_net_snap_scratch.netns;
                uint32_t vc = nns->veth_count <= MICROS_NET_VETH_EP_CAPACITY
                    ? nns->veth_count : MICROS_NET_VETH_EP_CAPACITY;

                for (uint32_t i = 0U; i < vc; ++i) {
                    const struct micros_net_veth_info *vi = &nns->veths[i];

                    if (vi->net_ns != caller_ns) {
                        continue;
                    }
                    size_t row_start = pos;

                    pos = vfs_virt_append_str(buf, cap, pos, vi->name);
                    pos = vfs_virt_append_str(buf, cap, pos, vi->link_up != 0U ? " UP " : " DOWN ");
                    pos = vfs_virt_append_u64(buf, cap, pos, vi->mtu != 0U ? vi->mtu : MICROS_NET_MTU_DEFAULT);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = append_mac(buf, cap, pos, vi->mac);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, vi->ipv4_be);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, vi->netmask_be);
                    pos = vfs_virt_append_str(buf, cap, pos, " 0.0.0.0 0.0.0.0 ");
                    if (!ipv6_is_all_zero(vi->ipv6)) {
                        pos = append_ipv6(buf, cap, pos, vi->ipv6);
                        pos = vfs_virt_append_str(buf, cap, pos, "/");
                        pos = vfs_virt_append_u64(
                            buf, cap, pos,
                            vi->ipv6_prefix_len != 0U ? vi->ipv6_prefix_len : 64U
                        );
                    } else {
                        pos = vfs_virt_append_str(buf, cap, pos, "-");
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    if (!ipv6_is_all_zero(vi->ipv6_ll)) {
                        pos = append_ipv6(buf, cap, pos, vi->ipv6_ll);
                        pos = vfs_virt_append_str(buf, cap, pos, "/64");
                    } else {
                        pos = vfs_virt_append_str(buf, cap, pos, "-");
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, vi->rx_packets);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, vi->rx_bytes);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, vi->rx_drops);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, vi->tx_packets);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, vi->tx_bytes);
                    if (pos >= cap) {
                        pos = row_start;
                        break;
                    }
                    buf[pos++] = '\n';
                }
            }
        }
        if (io != NULL && io->query_net_bridge != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.bridge, sizeof(vfs_net_snap_scratch.bridge));
            if (io->query_net_bridge(io->context, caller_ns, &vfs_net_snap_scratch.bridge)) {
                const struct micros_net_bridge_snapshot *bs = &vfs_net_snap_scratch.bridge;
                uint32_t bc = bs->bridge_count <= MICROS_NET_BRIDGE_CAPACITY
                    ? bs->bridge_count : MICROS_NET_BRIDGE_CAPACITY;

                for (uint32_t i = 0U; i < bc; ++i) {
                    const struct micros_net_bridge_info *bi = &bs->bridges[i];

                    if (bi->net_ns != caller_ns) {
                        continue;
                    }
                    size_t row_start = pos;

                    pos = vfs_virt_append_str(buf, cap, pos, bi->name);
                    pos = vfs_virt_append_str(buf, cap, pos, bi->link_up != 0U ? " UP " : " DOWN ");
                    pos = vfs_virt_append_u64(buf, cap, pos, bi->mtu != 0U ? bi->mtu : MICROS_NET_MTU_DEFAULT);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = append_mac(buf, cap, pos, bi->mac);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, bi->ipv4_be);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = append_ipv4_be(buf, cap, pos, bi->netmask_be);
                    pos = vfs_virt_append_str(buf, cap, pos, " 0.0.0.0 0.0.0.0 ");
                    if (!ipv6_is_all_zero(bi->ipv6)) {
                        pos = append_ipv6(buf, cap, pos, bi->ipv6);
                        pos = vfs_virt_append_str(buf, cap, pos, "/");
                        pos = vfs_virt_append_u64(
                            buf, cap, pos,
                            bi->ipv6_prefix_len != 0U ? bi->ipv6_prefix_len : 64U
                        );
                    } else {
                        pos = vfs_virt_append_str(buf, cap, pos, "-");
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    if (!ipv6_is_all_zero(bi->ipv6_ll)) {
                        pos = append_ipv6(buf, cap, pos, bi->ipv6_ll);
                        pos = vfs_virt_append_str(buf, cap, pos, "/64");
                    } else {
                        pos = vfs_virt_append_str(buf, cap, pos, "-");
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, bi->rx_packets);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, bi->rx_bytes);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, bi->rx_drops);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, bi->tx_packets);
                    pos = vfs_virt_append_str(buf, cap, pos, " ");
                    pos = vfs_virt_append_u64(buf, cap, pos, bi->tx_bytes);
                    if (pos >= cap) {
                        pos = row_start;
                        break;
                    }
                    buf[pos++] = '\n';
                }
            }
        }
        return pos;
    }

    if (special == MICROS_VFS_VIRT_PROC_NET_ARP) {
        pos = vfs_virt_append_str(buf, cap, pos, "IP address HW type Flags HW address Mask Device\n");
        if (has_net) {
            const struct micros_net_info_snapshot *ns = &vfs_net_info_scratch;
            uint32_t count = ns->arp_count <= MICROS_NET_ARP_SNAP_CAPACITY
                ? ns->arp_count : MICROS_NET_ARP_SNAP_CAPACITY;

            for (uint32_t i = 0U; i < count; ++i) {
                const struct micros_net_arp_info *a = &ns->arp[i];
                size_t row_start = pos;

                if (a->ipv4_be == 0U) {
                    continue;
                }
                pos = append_ipv4_be(buf, cap, pos, a->ipv4_be);
                pos = vfs_virt_append_str(buf, cap, pos, " 0x1 0x");
                pos = append_hex_u16_min(buf, cap, pos, a->flags);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = append_mac(buf, cap, pos, a->mac);
                pos = vfs_virt_append_str(buf, cap, pos, " * eth0");
                if (pos >= cap) {
                    pos = row_start;
                    break;
                }
                buf[pos++] = '\n';
            }
        }
        return pos;
    }

    if (special == MICROS_VFS_VIRT_PROC_NET_ROUTE) {
        pos = vfs_virt_append_str(
            buf, cap, pos,
            "Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT\n"
        );
        if (has_net) {
            const struct micros_net_info_snapshot *ns = &vfs_net_info_scratch;
            uint32_t mtu = ns->mtu != 0U ? ns->mtu : MICROS_NET_MTU_DEFAULT;

            if (ns->gateway_v4_be != 0U) {
                size_t row_start = pos;

                pos = vfs_virt_append_str(buf, cap, pos, "eth0 0.0.0.0 ");
                pos = append_ipv4_be(buf, cap, pos, ns->gateway_v4_be);
                pos = vfs_virt_append_str(buf, cap, pos, " 0003 0 0 100 0.0.0.0 ");
                pos = vfs_virt_append_u64(buf, cap, pos, mtu);
                pos = vfs_virt_append_str(buf, cap, pos, " 0 0");
                if (pos >= cap) {
                    pos = row_start;
                } else {
                    buf[pos++] = '\n';
                }
            }
            if (ns->ipv4_be != 0U && ns->netmask_be != 0U) {
                size_t row_start = pos;
                uint32_t net_be = ns->ipv4_be & ns->netmask_be;

                pos = vfs_virt_append_str(buf, cap, pos, "eth0 ");
                pos = append_ipv4_be(buf, cap, pos, net_be);
                pos = vfs_virt_append_str(buf, cap, pos, " 0.0.0.0 0001 0 0 0 ");
                pos = append_ipv4_be(buf, cap, pos, ns->netmask_be);
                pos = vfs_virt_append_str(buf, cap, pos, " ");
                pos = vfs_virt_append_u64(buf, cap, pos, mtu);
                pos = vfs_virt_append_str(buf, cap, pos, " 0 0");
                if (pos >= cap) {
                    pos = row_start;
                } else {
                    buf[pos++] = '\n';
                }
            }
        }
        {
            size_t row_start = pos;

            pos = vfs_virt_append_str(buf, cap, pos, "lo 127.0.0.0 0.0.0.0 0001 0 0 0 255.0.0.0 65536 0 0");
            if (pos >= cap) {
                pos = row_start;
            } else {
                buf[pos++] = '\n';
            }
        }
        return pos;
    }

    bool want_tcp = (special == MICROS_VFS_VIRT_PROC_NET_TCP);

    pos = vfs_virt_append_str(buf, cap, pos, "proto local remote state rxq txq\n");
    if (!has_net) {
        return pos;
    }
    uint32_t cnt = vfs_net_info_scratch.socket_count;

    if (cnt > MICROS_NET_SOCKET_CAPACITY) {
        cnt = MICROS_NET_SOCKET_CAPACITY;
    }
    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct micros_net_socket_info *si = &vfs_net_info_scratch.sockets[i];
        bool is_tcp = (si->sock_type == MICROS_VFS_SOCK_STREAM);
        bool is_udp = (si->sock_type == MICROS_VFS_SOCK_DGRAM);

        if ((want_tcp && !is_tcp) || (!want_tcp && !is_udp)) {
            continue;
        }
        size_t row_start = pos;

        if (want_tcp) {
            pos = vfs_virt_append_str(buf, cap, pos, si->domain == MICROS_VFS_AF_INET6 ? "tcp6 " : "tcp ");
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, si->domain == MICROS_VFS_AF_INET6 ? "udp6 " : "udp ");
        }
        pos = append_sock_endpoint(buf, cap, pos, si->domain, si->local_ip, si->local_port);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = append_sock_endpoint(buf, cap, pos, si->domain, si->peer_ip, si->peer_port);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        if (want_tcp) {
            pos = vfs_virt_append_str(buf, cap, pos, tcp_state_label(si->tcp_state));
        } else {
            pos = vfs_virt_append_str(
                buf, cap, pos,
                (si->flags & MICROS_NET_SOCK_INFO_CONNECTED) != 0U ? "ESTABLISHED" : "UNCONN"
            );
        }
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, si->rx_queue);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, si->tx_queue);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}


enum micros_vfs_core_error vfs_proc_net_handle_ctl_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    char cmd_buf[256];

    if (state->processes[process_slot].euid != 0U) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(cmd_buf)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_READ, &result) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)cmd_buf, (size_t)request->count
    );

    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_net_ctl_parse(cmd_buf, (size_t)request->count, &vfs_net_snap_scratch.cfg)) {
        for (volatile size_t zi = 0U; zi < sizeof(cmd_buf); ++zi) {
            ((volatile uint8_t *)cmd_buf)[zi] = 0U;
        }
        for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
            ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    for (volatile size_t zi = 0U; zi < sizeof(cmd_buf); ++zi) {
        ((volatile uint8_t *)cmd_buf)[zi] = 0U;
    }
    vfs_net_snap_scratch.cfg.caller_net_ns = state->container[process_slot].net_ns;
    if (
        vfs_net_snap_scratch.cfg.cmd == MICROS_NET_CFG_INJECT_FAULT
        && (vfs_process_is_chrooted(state, process_slot)
            || state->container[process_slot].net_ns != 0U
            || state->container[process_slot].pid_ns != 0U
            || state->container[process_slot].mnt_ns != 0U)
    ) {
        for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
            ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io->net_config == NULL) {
        for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
            ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    enum micros_vfs_result nr = io->net_config(io->context, &vfs_net_snap_scratch.cfg, NULL);

    for (volatile size_t zi = 0U; zi < sizeof(vfs_net_snap_scratch.cfg); ++zi) {
        ((volatile uint8_t *)&vfs_net_snap_scratch.cfg)[zi] = 0U;
    }
    vfs_prepare_result(request, nr, action);
    if (nr == MICROS_VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return MICROS_VFS_CORE_OK;
}

