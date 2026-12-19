#include "servers/net/net_internal.h"

enum {
    FW_CT_TCP_NEW_MS = 30000,
    FW_CT_TCP_ESTAB_MS = 300000,
    FW_CT_TCP_CLOSING_MS = 5000,
    FW_CT_UDP_NEW_MS = 30000,
    FW_CT_UDP_ESTAB_MS = 60000,
    FW_CT_ICMP_MS = 15000,
};

struct fw_pkt_meta {
    uint8_t family;
    uint8_t proto;
    uint8_t iface;
    uint8_t tcp_flags;
    uint8_t icmp_type;
    uint8_t icmp_code;
    bool has_ports;
    bool is_echo_req;
    bool is_echo_rep;
    bool is_bcast_or_mcast;
    bool src_invalid;
    uint16_t sport;
    uint16_t dport;
    uint32_t tcp_seq;
    uint32_t tcp_ack;
    uint32_t tcp_data_len;
    size_t ip_len;
    size_t ihl;
    uint8_t src_ip[16];
    uint8_t dst_ip[16];
};

static uint64_t fw_now_ms(const struct micros_net_io *io)
{
    return (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
}

static uint64_t fw_ct_ttl_ms(uint8_t proto, uint8_t ct_state)
{
    if (proto == MICROS_VFS_IPPROTO_TCP) {
        if (ct_state == MICROS_NET_CT_ESTABLISHED) {
            return FW_CT_TCP_ESTAB_MS;
        }
        if (ct_state == MICROS_NET_CT_CLOSING) {
            return FW_CT_TCP_CLOSING_MS;
        }
        return FW_CT_TCP_NEW_MS;
    }
    if (proto == MICROS_VFS_IPPROTO_UDP) {
        return ct_state == MICROS_NET_CT_ESTABLISHED ? FW_CT_UDP_ESTAB_MS : FW_CT_UDP_NEW_MS;
    }
    return FW_CT_ICMP_MS;
}

static bool fw_prefix_match(
    const uint8_t ip[16],
    const uint8_t net[16],
    uint8_t prefix_len
)
{
    if (prefix_len == 0U) {
        return true;
    }
    size_t full = (size_t)(prefix_len / 8U);
    uint8_t rem = (uint8_t)(prefix_len % 8U);

    for (size_t i = 0; i < full; ++i) {
        if (ip[i] != net[i]) {
            return false;
        }
    }
    if (rem != 0U) {
        uint8_t mask = (uint8_t)(0xffU << (8U - rem));

        if ((ip[full] & mask) != (net[full] & mask)) {
            return false;
        }
    }
    return true;
}

static void fw_mask_ip(uint8_t ip[16], uint8_t prefix_len, uint8_t family)
{
    size_t bytes = family == MICROS_NET_FW_AF_IPV6 ? 16U : 4U;

    for (size_t i = bytes; i < 16U; ++i) {
        ip[i] = 0U;
    }
    if (prefix_len >= bytes * 8U) {
        return;
    }
    size_t full = (size_t)(prefix_len / 8U);
    uint8_t rem = (uint8_t)(prefix_len % 8U);

    if (rem != 0U) {
        uint8_t mask = (uint8_t)(0xffU << (8U - rem));

        ip[full] &= mask;
        ++full;
    }
    for (size_t i = full; i < bytes; ++i) {
        ip[i] = 0U;
    }
}

static bool fw_extract_l4(
    struct fw_pkt_meta *m,
    const uint8_t *l4,
    size_t l4_len
)
{
    if (m->proto == MICROS_VFS_IPPROTO_TCP) {
        if (l4_len < 20U) {
            return false;
        }
        size_t doff = (size_t)(l4[12] >> 4) * 4U;

        if (doff < 20U || doff > l4_len) {
            return false;
        }
        m->has_ports = true;
        m->sport = net_rd16(&l4[0]);
        m->dport = net_rd16(&l4[2]);
        m->tcp_seq = net_rd32(&l4[4]);
        m->tcp_ack = net_rd32(&l4[8]);
        m->tcp_flags = l4[13];
        m->tcp_data_len = (uint32_t)(l4_len - doff);
        return true;
    }
    if (m->proto == MICROS_VFS_IPPROTO_UDP) {
        if (l4_len < 8U) {
            return false;
        }
        m->has_ports = true;
        m->sport = net_rd16(&l4[0]);
        m->dport = net_rd16(&l4[2]);
        return true;
    }
    if (m->proto == MICROS_VFS_IPPROTO_ICMP) {
        if (l4_len < 8U) {
            return false;
        }
        m->icmp_type = l4[0];
        m->icmp_code = l4[1];
        uint16_t id = net_rd16(&l4[4]);

        if (m->icmp_type == NET_ICMP_ECHO_REQUEST && m->icmp_code == 0U) {
            m->is_echo_req = true;
            m->sport = id;
            m->dport = 0U;
        } else if (m->icmp_type == NET_ICMP_ECHO_REPLY && m->icmp_code == 0U) {
            m->is_echo_rep = true;
            m->sport = 0U;
            m->dport = id;
        }
        return true;
    }
    if (m->proto == MICROS_VFS_IPPROTO_ICMPV6) {
        if (l4_len < 4U) {
            return false;
        }
        m->icmp_type = l4[0];
        m->icmp_code = l4[1];
        if (l4_len >= 8U) {
            uint16_t id = net_rd16(&l4[4]);

            if (m->icmp_type == NET_ICMPV6_ECHO_REQUEST && m->icmp_code == 0U) {
                m->is_echo_req = true;
                m->sport = id;
                m->dport = 0U;
            } else if (m->icmp_type == NET_ICMPV6_ECHO_REPLY && m->icmp_code == 0U) {
                m->is_echo_rep = true;
                m->sport = 0U;
                m->dport = id;
            }
        }
        return true;
    }
    return true;
}

static bool fw_ct_lookup_and_update(
    struct micros_net_fw_state *fw,
    uint8_t dir,
    const struct fw_pkt_meta *m,
    uint64_t now_ms
)
{
    size_t alen = m->family == MICROS_NET_FW_AF_IPV6 ? 16U : 4U;

    for (size_t i = 0; i < MICROS_NET_CONNTRACK_CAPACITY; ++i) {
        struct micros_net_ct_entry *ct = &fw->conntrack[i];

        if (!ct->in_use) {
            continue;
        }
        if (now_ms >= ct->expire_ms) {
            ct->in_use = false;
            continue;
        }
        if (ct->family != m->family || ct->proto != m->proto || ct->iface != m->iface) {
            continue;
        }
        bool fwd = ct->orig_dir == dir
            && net_eq(ct->orig_ip, m->src_ip, alen)
            && net_eq(ct->reply_ip, m->dst_ip, alen)
            && ct->orig_port == m->sport
            && ct->reply_port == m->dport;
        bool rev = !fwd
            && ct->orig_dir != dir
            && net_eq(ct->orig_ip, m->dst_ip, alen)
            && net_eq(ct->reply_ip, m->src_ip, alen)
            && ct->reply_port == m->sport
            && ct->orig_port == m->dport;

        if (!fwd && !rev) {
            continue;
        }
        /* For ICMP/ICMPv6 Echo, only allow Echo Request forward or Echo Reply reverse. */
        if (
            (m->proto == MICROS_VFS_IPPROTO_ICMP || m->proto == MICROS_VFS_IPPROTO_ICMPV6)
            && ((fwd && !m->is_echo_req) || (rev && !m->is_echo_rep))
        ) {
            continue;
        }
        if (rev && ct->ct_state == MICROS_NET_CT_NEW) {
            ct->ct_state = MICROS_NET_CT_ESTABLISHED;
        }
        if (
            m->proto == MICROS_VFS_IPPROTO_TCP
            && (m->tcp_flags & (NET_TCP_FIN | NET_TCP_RST)) != 0U
        ) {
            ct->ct_state = MICROS_NET_CT_CLOSING;
        }
        ct->expire_ms = now_ms + fw_ct_ttl_ms(ct->proto, ct->ct_state);
        ++ct->packets;
        ct->bytes += (uint64_t)m->ip_len;
        return true;
    }
    return false;
}

static void fw_ct_create(
    struct micros_net_fw_state *fw,
    uint8_t dir,
    const struct fw_pkt_meta *m,
    uint64_t now_ms
)
{
    if (m->is_bcast_or_mcast || m->src_invalid) {
        return;
    }
    bool trackable = false;

    if (m->proto == MICROS_VFS_IPPROTO_TCP) {
        /* Only create new TCP state on initial SYN (not SYN-ACK or stray ACK/FIN). */
        trackable = m->has_ports
            && (m->tcp_flags & NET_TCP_SYN) != 0U
            && (m->tcp_flags & (NET_TCP_ACK | NET_TCP_RST | NET_TCP_FIN)) == 0U;
    } else if (m->proto == MICROS_VFS_IPPROTO_UDP) {
        trackable = m->has_ports && m->sport != 0U && m->dport != 0U;
    } else if (m->proto == MICROS_VFS_IPPROTO_ICMP || m->proto == MICROS_VFS_IPPROTO_ICMPV6) {
        trackable = m->is_echo_req;
    }
    if (!trackable) {
        return;
    }

    size_t alen = m->family == MICROS_NET_FW_AF_IPV6 ? 16U : 4U;
    size_t slot = MICROS_NET_CONNTRACK_CAPACITY;
    size_t evict_closing = MICROS_NET_CONNTRACK_CAPACITY;
    size_t evict_new = MICROS_NET_CONNTRACK_CAPACITY;
    size_t evict_any = 0U;

    for (size_t i = 0; i < MICROS_NET_CONNTRACK_CAPACITY; ++i) {
        struct micros_net_ct_entry *ct = &fw->conntrack[i];

        if (!ct->in_use || now_ms >= ct->expire_ms) {
            ct->in_use = false;
            if (slot == MICROS_NET_CONNTRACK_CAPACITY) {
                slot = i;
            }
            continue;
        }
        if (
            ct->family == m->family
            && ct->proto == m->proto
            && ct->iface == m->iface
            && ct->orig_dir == dir
            && ct->orig_port == m->sport
            && ct->reply_port == m->dport
            && net_eq(ct->orig_ip, m->src_ip, alen)
            && net_eq(ct->reply_ip, m->dst_ip, alen)
        ) {
            ct->expire_ms = now_ms + fw_ct_ttl_ms(ct->proto, ct->ct_state);
            ++ct->packets;
            ct->bytes += (uint64_t)m->ip_len;
            return;
        }
        if (ct->ct_state == MICROS_NET_CT_CLOSING) {
            if (evict_closing == MICROS_NET_CONNTRACK_CAPACITY
                || ct->expire_ms < fw->conntrack[evict_closing].expire_ms) {
                evict_closing = i;
            }
        } else if (ct->ct_state == MICROS_NET_CT_NEW) {
            if (evict_new == MICROS_NET_CONNTRACK_CAPACITY
                || ct->expire_ms < fw->conntrack[evict_new].expire_ms) {
                evict_new = i;
            }
        }
        if (ct->expire_ms < fw->conntrack[evict_any].expire_ms) {
            evict_any = i;
        }
    }
    if (slot == MICROS_NET_CONNTRACK_CAPACITY) {
        if (evict_closing != MICROS_NET_CONNTRACK_CAPACITY) {
            slot = evict_closing;
        } else if (evict_new != MICROS_NET_CONNTRACK_CAPACITY) {
            slot = evict_new;
        } else {
            slot = evict_any;
        }
    }

    struct micros_net_ct_entry *dst = &fw->conntrack[slot];

    net_zero(dst, sizeof(*dst));
    dst->in_use = true;
    if (++fw->next_ct_id == 0U) {
        fw->next_ct_id = 1U;
    }
    dst->id = fw->next_ct_id;
    dst->family = m->family;
    dst->proto = m->proto;
    dst->ct_state = MICROS_NET_CT_NEW;
    dst->iface = m->iface;
    dst->orig_dir = dir;
    dst->orig_port = m->sport;
    dst->reply_port = m->dport;
    net_copy(dst->orig_ip, m->src_ip, 16U);
    net_copy(dst->reply_ip, m->dst_ip, 16U);
    dst->expire_ms = now_ms + fw_ct_ttl_ms(m->proto, MICROS_NET_CT_NEW);
    dst->packets = 1U;
    dst->bytes = (uint64_t)m->ip_len;
}

static bool fw_rule_matches(
    const struct micros_net_fw_rule *r,
    uint8_t dir,
    const struct fw_pkt_meta *m
)
{
    if (r->dir != dir) {
        return false;
    }
    if (r->family != MICROS_NET_FW_AF_ANY && r->family != m->family) {
        return false;
    }
    if (r->proto != 0U && r->proto != m->proto) {
        return false;
    }
    if (r->iface != MICROS_NET_IFACE_ANY && r->iface != m->iface) {
        return false;
    }
    if (r->src_prefix != 0U && !fw_prefix_match(m->src_ip, r->src_ip, r->src_prefix)) {
        return false;
    }
    if (r->dst_prefix != 0U && !fw_prefix_match(m->dst_ip, r->dst_ip, r->dst_prefix)) {
        return false;
    }
    if (r->sport_min != 0U || r->sport_max != 0U) {
        if (!m->has_ports || m->sport < r->sport_min || m->sport > r->sport_max) {
            return false;
        }
    }
    if (r->dport_min != 0U || r->dport_max != 0U) {
        if (!m->has_ports || m->dport < r->dport_min || m->dport > r->dport_max) {
            return false;
        }
    }
    if ((r->flags & MICROS_NET_FW_RULE_TCP_SYN) != 0U) {
        if (
            m->proto != MICROS_VFS_IPPROTO_TCP
            || !m->has_ports
            || (m->tcp_flags & NET_TCP_SYN) == 0U
            || (m->tcp_flags & (NET_TCP_ACK | NET_TCP_RST | NET_TCP_FIN)) != 0U
        ) {
            return false;
        }
    }
    return true;
}

static void fw_send_reject(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const struct fw_pkt_meta *m,
    const uint8_t *ip_pkt
)
{
    struct micros_net_fw_state *fw = &state->fw[ns];

    if (io == NULL || m->is_bcast_or_mcast || m->src_invalid || state->fw_sending_reject) {
        return;
    }
    if (m->family == MICROS_NET_FW_AF_IPV4) {
        if (!net_ipv4_is_local(state, ns, net_ipv4_from_bytes(m->dst_ip))) {
            return;
        }
    } else if (m->family == MICROS_NET_FW_AF_IPV6) {
        if (!net_ipv6_is_local(state, ns, m->dst_ip)) {
            return;
        }
    } else {
        return;
    }
    if (m->proto == MICROS_VFS_IPPROTO_TCP) {
        if (!m->has_ports || (m->tcp_flags & NET_TCP_RST) != 0U) {
            return;
        }
        uint8_t rst[20];
        uint32_t seq = 0U;
        uint32_t ack = 0U;
        uint8_t flags = NET_TCP_RST;

        if ((m->tcp_flags & NET_TCP_ACK) != 0U) {
            seq = m->tcp_ack;
        } else {
            uint32_t step = m->tcp_data_len;

            if ((m->tcp_flags & NET_TCP_SYN) != 0U) {
                ++step;
            }
            if ((m->tcp_flags & NET_TCP_FIN) != 0U) {
                ++step;
            }
            ack = m->tcp_seq + step;
            flags = NET_TCP_RST | NET_TCP_ACK;
        }
        net_zero(rst, sizeof(rst));
        net_wr16(&rst[0], m->dport);
        net_wr16(&rst[2], m->sport);
        net_wr32(&rst[4], seq);
        net_wr32(&rst[8], ack);
        rst[12] = 0x50U;
        rst[13] = flags;

        state->fw_sending_reject = true;
        if (m->family == MICROS_NET_FW_AF_IPV4) {
            uint32_t s_be = net_ipv4_from_bytes(m->dst_ip);
            uint32_t d_be = net_ipv4_from_bytes(m->src_ip);
            uint16_t ck = net_ipv4_l4_checksum(s_be, d_be, MICROS_VFS_IPPROTO_TCP, rst, sizeof(rst));

            net_wr16(&rst[16], ck);
            if (net_ipv4_tx(state, io, ns, s_be, d_be, MICROS_VFS_IPPROTO_TCP, 64U, rst, sizeof(rst))) {
                ++fw->reject_sent;
            }
        } else {
            uint16_t ck = net_ipv6_l4_checksum(
                m->dst_ip, m->src_ip, MICROS_VFS_IPPROTO_TCP, rst, sizeof(rst)
            );

            net_wr16(&rst[16], ck);
            if (net_ipv6_tx(state, io, ns, m->dst_ip, m->src_ip, MICROS_VFS_IPPROTO_TCP, 64U, rst, sizeof(rst))) {
                ++fw->reject_sent;
            }
        }
        state->fw_sending_reject = false;
        return;
    }

    if (m->family == MICROS_NET_FW_AF_IPV4) {
        /* Never send ICMP errors in response to ICMP error messages (RFC 1812). */
        if (m->proto == MICROS_VFS_IPPROTO_ICMP && !m->is_echo_req) {
            return;
        }
        size_t quote = m->ihl + 8U;

        if (quote > m->ip_len) {
            quote = m->ip_len;
        }
        if (quote > 56U) {
            quote = 56U;
        }
        uint8_t icmp[64];

        net_zero(icmp, 8U + quote);
        icmp[0] = NET_ICMP_DEST_UNREACH;
        icmp[1] = 13U; /* Communication Administratively Prohibited */
        net_copy(&icmp[8], ip_pkt, quote);
        uint16_t ck = net_ipv4_checksum(icmp, 8U + quote);

        net_wr16(&icmp[2], ck);
        uint32_t s_be = net_ipv4_from_bytes(m->dst_ip);
        uint32_t d_be = net_ipv4_from_bytes(m->src_ip);

        state->fw_sending_reject = true;
        if (net_ipv4_tx(state, io, ns, s_be, d_be, MICROS_VFS_IPPROTO_ICMP, 64U, icmp, 8U + quote)) {
            ++fw->reject_sent;
        }
        state->fw_sending_reject = false;
        return;
    }

    if (m->family == MICROS_NET_FW_AF_IPV6) {
        if (m->proto == MICROS_VFS_IPPROTO_ICMPV6 && !m->is_echo_req) {
            return;
        }
        size_t quote = 48U;

        if (quote > m->ip_len) {
            quote = m->ip_len;
        }
        uint8_t icmp6[56];

        net_zero(icmp6, 8U + quote);
        icmp6[0] = NET_ICMPV6_DEST_UNREACH;
        icmp6[1] = 1U; /* Communication Administratively Prohibited */
        net_copy(&icmp6[8], ip_pkt, quote);
        uint16_t ck = net_ipv6_l4_checksum(
            m->dst_ip, m->src_ip, MICROS_VFS_IPPROTO_ICMPV6, icmp6, 8U + quote
        );

        net_wr16(&icmp6[2], ck);
        state->fw_sending_reject = true;
        if (net_ipv6_tx(state, io, ns, m->dst_ip, m->src_ip, MICROS_VFS_IPPROTO_ICMPV6, 64U, icmp6, 8U + quote)) {
            ++fw->reject_sent;
        }
        state->fw_sending_reject = false;
    }
}

static bool fw_eval_common(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t dir,
    const struct fw_pkt_meta *m,
    const uint8_t *ip_pkt
)
{
    struct micros_net_fw_state *fw = &state->fw[ns];
    uint64_t now_ms = fw_now_ms(io);

    /* Fast path: existing conntrack flow passes in either direction. */
    if (fw_ct_lookup_and_update(fw, dir, m, now_ms)) {
        return true;
    }

    /* Ordered first-match rule evaluation. */
    for (uint16_t i = 0; i < fw->rule_count; ++i) {
        struct micros_net_fw_rule *r = &fw->rules[i];

        if (!fw_rule_matches(r, dir, m)) {
            continue;
        }
        ++r->packets;
        r->bytes += (uint64_t)m->ip_len;
        if (r->action == MICROS_NET_FW_ACT_ALLOW) {
            if ((r->flags & MICROS_NET_FW_RULE_NOSTATE) == 0U) {
                fw_ct_create(fw, dir, m, now_ms);
            }
            return true;
        }
        if (dir == MICROS_NET_FW_DIR_IN) {
            ++state->stats_rx_drops;
            if (r->action == MICROS_NET_FW_ACT_REJECT) {
                fw_send_reject(state, io, ns, m, ip_pkt);
            }
        }
        return false;
    }

    /* Default chain policy. */
    uint8_t policy = dir == MICROS_NET_FW_DIR_IN ? fw->in_policy : fw->out_policy;

    if (dir == MICROS_NET_FW_DIR_IN) {
        ++fw->default_in_packets;
        fw->default_in_bytes += (uint64_t)m->ip_len;
    } else {
        ++fw->default_out_packets;
        fw->default_out_bytes += (uint64_t)m->ip_len;
    }
    if (policy == MICROS_NET_FW_ACT_ALLOW) {
        fw_ct_create(fw, dir, m, now_ms);
        return true;
    }
    if (dir == MICROS_NET_FW_DIR_IN) {
        ++state->stats_rx_drops;
        if (policy == MICROS_NET_FW_ACT_REJECT) {
            fw_send_reject(state, io, ns, m, ip_pkt);
        }
    }
    return false;
}

void net_fw_reset_ns(struct micros_net_state *state, uint8_t ns)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX) {
        return;
    }
    struct micros_net_fw_state *fw = &state->fw[ns];

    net_zero(fw, sizeof(*fw));
    fw->enabled = false;
    fw->skip_lo = true;
    fw->in_policy = MICROS_NET_FW_ACT_ALLOW;
    fw->out_policy = MICROS_NET_FW_ACT_ALLOW;
    fw->next_rule_id = 0U;
    fw->next_ct_id = 0U;
}

void net_fw_remove_iface(struct micros_net_state *state, uint8_t ns, uint8_t iface)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX || iface == MICROS_NET_IFACE_ANY) {
        return;
    }
    struct micros_net_fw_state *fw = &state->fw[ns];
    uint16_t write_idx = 0U;

    for (uint16_t i = 0U; i < fw->rule_count && i < MICROS_NET_FW_RULE_CAPACITY; ++i) {
        if (fw->rules[i].iface == iface) {
            continue;
        }
        if (write_idx != i) {
            net_copy(&fw->rules[write_idx], &fw->rules[i], sizeof(fw->rules[0]));
        }
        ++write_idx;
    }
    for (uint16_t i = write_idx; i < fw->rule_count && i < MICROS_NET_FW_RULE_CAPACITY; ++i) {
        net_zero(&fw->rules[i], sizeof(fw->rules[i]));
    }
    fw->rule_count = write_idx;

    for (size_t i = 0U; i < MICROS_NET_CONNTRACK_CAPACITY; ++i) {
        if (fw->conntrack[i].in_use && fw->conntrack[i].iface == iface) {
            net_zero(&fw->conntrack[i], sizeof(fw->conntrack[i]));
        }
    }
}

void net_fw_init(struct micros_net_state *state)
{
    if (state == NULL) {
        return;
    }
    for (uint8_t ns = 0U; ns < MICROS_NET_NS_MAX; ++ns) {
        net_fw_reset_ns(state, ns);
    }
    state->fw_sending_reject = false;
}

void net_fw_tick(struct micros_net_state *state, uint64_t now_ms)
{
    if (state == NULL) {
        return;
    }
    for (uint8_t ns = 0U; ns < MICROS_NET_NS_MAX; ++ns) {
        if (!state->netns[ns].in_use) {
            continue;
        }
        struct micros_net_fw_state *fw = &state->fw[ns];

        for (size_t i = 0; i < MICROS_NET_CONNTRACK_CAPACITY; ++i) {
            if (fw->conntrack[i].in_use && now_ms >= fw->conntrack[i].expire_ms) {
                fw->conntrack[i].in_use = false;
            }
        }
    }
}

static bool fw_ipv4_is_directed_bcast(
    const struct micros_net_state *state,
    uint32_t ip_be
)
{
    if (state->cfg.ipv4_be == 0U || state->cfg.netmask_be == 0U) {
        return false;
    }
    uint8_t mb[4];

    net_ipv4_to_bytes(state->cfg.netmask_be, mb);
    uint32_t mask_h = ((uint32_t)mb[0] << 24)
        | ((uint32_t)mb[1] << 16)
        | ((uint32_t)mb[2] << 8)
        | (uint32_t)mb[3];

    /* /31 (RFC 3021) and /32 point-to-point/host masks have no directed broadcast address. */
    if ((~mask_h) < 3U) {
        return false;
    }
    return (ip_be | state->cfg.netmask_be) == UINT32_C(0xffffffff)
        && (ip_be & state->cfg.netmask_be) == (state->cfg.ipv4_be & state->cfg.netmask_be);
}

bool net_fw_check_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t dir,
    uint8_t iface,
    const uint8_t *ip_pkt,
    size_t ip_len
)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use
        || !state->fw[ns].enabled || state->fw_sending_reject) {
        return true;
    }
    if (state->fw[ns].skip_lo && iface == MICROS_NET_IFACE_LO) {
        return true;
    }
    if (ip_pkt == NULL || ip_len < 20U) {
        return false;
    }
    size_t ihl = (size_t)(ip_pkt[0] & 0x0fU) * 4U;

    if (ihl < 20U || ihl > ip_len) {
        return false;
    }
    struct fw_pkt_meta m;

    net_zero(&m, sizeof(m));
    m.family = MICROS_NET_FW_AF_IPV4;
    m.proto = ip_pkt[9];
    m.iface = iface;
    m.ip_len = ip_len;
    m.ihl = ihl;
    net_copy(m.src_ip, &ip_pkt[12], 4U);
    net_copy(m.dst_ip, &ip_pkt[16], 4U);
    uint32_t src_be = net_ipv4_from_bytes(&ip_pkt[12]);
    uint32_t dst_be = net_ipv4_from_bytes(&ip_pkt[16]);

    m.is_bcast_or_mcast = (dst_be == UINT32_C(0xffffffff))
        || ((ip_pkt[16] & 0xf0U) == 0xe0U)
        || (ns == 0U && fw_ipv4_is_directed_bcast(state, dst_be));
    m.src_invalid = (src_be == 0U)
        || (src_be == UINT32_C(0xffffffff))
        || ((ip_pkt[12] & 0xf0U) == 0xe0U)
        || (ns == 0U && fw_ipv4_is_directed_bcast(state, src_be));

    if (!fw_extract_l4(&m, ip_pkt + ihl, ip_len - ihl)) {
        if (dir == MICROS_NET_FW_DIR_IN) {
            ++state->stats_rx_drops;
        }
        return false;
    }
    /* Exempt active DHCPv4 negotiation responses on host eth0 INPUT. */
    if (
        ns == 0U
        && dir == MICROS_NET_FW_DIR_IN
        && m.proto == MICROS_VFS_IPPROTO_UDP
        && m.sport == 67U
        && m.dport == 68U
        && (state->dhcp.phase == MICROS_DHCP_SELECTING
            || state->dhcp.phase == MICROS_DHCP_REQUESTING)
    ) {
        return true;
    }
    return fw_eval_common(state, io, ns, dir, &m, ip_pkt);
}

bool net_fw_check_v6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t dir,
    uint8_t iface,
    const uint8_t *ip_pkt,
    size_t ip_len
)
{
    if (state == NULL || ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use
        || !state->fw[ns].enabled || state->fw_sending_reject) {
        return true;
    }
    if (state->fw[ns].skip_lo && iface == MICROS_NET_IFACE_LO) {
        return true;
    }
    if (ip_pkt == NULL || ip_len < 40U) {
        return false;
    }
    struct fw_pkt_meta m;

    net_zero(&m, sizeof(m));
    m.family = MICROS_NET_FW_AF_IPV6;
    m.proto = ip_pkt[6];
    m.iface = iface;
    m.ip_len = ip_len;
    m.ihl = 40U;
    net_copy(m.src_ip, &ip_pkt[8], 16U);
    net_copy(m.dst_ip, &ip_pkt[24], 16U);
    m.is_bcast_or_mcast = net_ipv6_is_multicast(m.dst_ip);
    m.src_invalid = net_ipv6_is_zero(m.src_ip) || net_ipv6_is_multicast(m.src_ip);

    if (!fw_extract_l4(&m, ip_pkt + 40U, ip_len - 40U)) {
        if (dir == MICROS_NET_FW_DIR_IN) {
            ++state->stats_rx_drops;
        }
        return false;
    }
    /* Exempt IPv6 Neighbor Discovery (RS/RA/NS/NA) so L2 address resolution keeps working. */
    if (
        m.proto == MICROS_VFS_IPPROTO_ICMPV6
        && (m.icmp_type == NET_ICMPV6_ROUTER_SOL
            || m.icmp_type == NET_ICMPV6_ROUTER_ADV
            || m.icmp_type == NET_ICMPV6_NEIGHBOR_SOL
            || m.icmp_type == NET_ICMPV6_NEIGHBOR_ADV)
    ) {
        return true;
    }
    return fw_eval_common(state, io, ns, dir, &m, ip_pkt);
}

static bool fw_valid_action(uint8_t a)
{
    return a == MICROS_NET_FW_ACT_ALLOW
        || a == MICROS_NET_FW_ACT_DROP
        || a == MICROS_NET_FW_ACT_REJECT;
}

static bool fw_valid_proto(uint8_t p)
{
    return p == 0U
        || p == MICROS_VFS_IPPROTO_ICMP
        || p == MICROS_VFS_IPPROTO_TCP
        || p == MICROS_VFS_IPPROTO_UDP
        || p == MICROS_VFS_IPPROTO_ICMPV6;
}

enum micros_vfs_result net_cfg_fw_dispatch(
    struct micros_net_state *state,
    const struct micros_net_config_req *req,
    uint32_t *val_out
)
{
    uint8_t ns = req->caller_net_ns;

    if (ns >= MICROS_NET_NS_MAX || !state->netns[ns].in_use) {
        return MICROS_VFS_RESULT_PERM;
    }
    struct micros_net_fw_state *fw = &state->fw[ns];

    switch (req->cmd) {
    case MICROS_NET_CFG_FW_SET_STATE: {
        uint32_t allowed = MICROS_NET_FW_SET_ENABLED
            | MICROS_NET_FW_SET_IN_POLICY
            | MICROS_NET_FW_SET_OUT_POLICY
            | MICROS_NET_FW_SET_SKIP_LO;

        if (req->flags == 0U || (req->flags & ~allowed) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_FW_SET_ENABLED) != 0U && req->u8_a > 1U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_FW_SET_IN_POLICY) != 0U && !fw_valid_action(req->u8_b)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_FW_SET_OUT_POLICY) != 0U && !fw_valid_action(req->u8_c)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_FW_SET_SKIP_LO) != 0U && req->u8_d > 1U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_FW_SET_ENABLED) != 0U) {
            fw->enabled = req->u8_a != 0U;
        }
        if ((req->flags & MICROS_NET_FW_SET_IN_POLICY) != 0U) {
            fw->in_policy = req->u8_b;
        }
        if ((req->flags & MICROS_NET_FW_SET_OUT_POLICY) != 0U) {
            fw->out_policy = req->u8_c;
        }
        if ((req->flags & MICROS_NET_FW_SET_SKIP_LO) != 0U) {
            fw->skip_lo = req->u8_d != 0U;
        }
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_FW_RULE_ADD: {
        uint8_t dir = req->u8_a;
        uint8_t action = req->u8_b;
        uint8_t family = req->u8_c;
        uint8_t proto = req->u8_d;
        uint8_t iface = req->u8_e;
        uint8_t src_pfx = req->u8_f;
        uint8_t dst_pfx = req->u8_g;
        uint8_t rflags = (uint8_t)req->flags;
        uint16_t sp_min = req->u16_a;
        uint16_t sp_max = req->u16_b;
        uint16_t dp_min = req->u16_c;
        uint16_t dp_max = req->u16_d;

        if (fw->rule_count >= MICROS_NET_FW_RULE_CAPACITY) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        if (dir != MICROS_NET_FW_DIR_IN && dir != MICROS_NET_FW_DIR_OUT) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (!fw_valid_action(action)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (
            family != MICROS_NET_FW_AF_ANY
            && family != MICROS_NET_FW_AF_IPV4
            && family != MICROS_NET_FW_AF_IPV6
        ) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (!fw_valid_proto(proto)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (req->ifname[0] != '\0') {
            iface = net_resolve_iface_name(state, ns, req->ifname, MICROS_NET_IFACE_ANY);
            if (iface == MICROS_NET_IFACE_ANY) {
                return MICROS_VFS_RESULT_NOT_FOUND;
            }
        } else {
            bool iface_ok = (iface == MICROS_NET_IFACE_ANY || iface == MICROS_NET_IFACE_LO);

            if (ns == 0U && (iface == MICROS_NET_IFACE_ETH0 || iface == MICROS_NET_IFACE_WG0)) {
                iface_ok = true;
            }
            if (MICROS_NET_IFACE_IS_VETH(iface)) {
                uint8_t vs = MICROS_NET_IFACE_VETH_SLOT(iface);

                iface_ok = state->veth[vs].in_use && state->veth[vs].net_ns == ns;
            }
            if (MICROS_NET_IFACE_IS_BRIDGE(iface)) {
                uint8_t bs = MICROS_NET_IFACE_BRIDGE_SLOT(iface);

                iface_ok = state->bridges[bs].in_use && state->bridges[bs].net_ns == ns;
            }
            if (!iface_ok) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & ~(uint32_t)(MICROS_NET_FW_RULE_NOSTATE | MICROS_NET_FW_RULE_TCP_SYN)) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        /* Address prefix checks */
        if (src_pfx != 0U || dst_pfx != 0U) {
            if (family == MICROS_NET_FW_AF_ANY) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
            uint8_t max_pfx = family == MICROS_NET_FW_AF_IPV6 ? 128U : 32U;

            if (src_pfx > max_pfx || dst_pfx > max_pfx) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((sp_min != 0U || sp_max != 0U) && (sp_min == 0U || sp_min > sp_max)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((dp_min != 0U || dp_max != 0U) && (dp_min == 0U || dp_min > dp_max)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (
            (sp_min != 0U || dp_min != 0U)
            && proto != 0U
            && proto != MICROS_VFS_IPPROTO_TCP
            && proto != MICROS_VFS_IPPROTO_UDP
        ) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((rflags & MICROS_NET_FW_RULE_TCP_SYN) != 0U && proto != 0U && proto != MICROS_VFS_IPPROTO_TCP) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (proto == MICROS_VFS_IPPROTO_ICMP && family == MICROS_NET_FW_AF_IPV6) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (proto == MICROS_VFS_IPPROTO_ICMPV6 && family == MICROS_NET_FW_AF_IPV4) {
            return MICROS_VFS_RESULT_MALFORMED;
        }

        size_t insert_idx = fw->rule_count;

        if (req->id_or_pos != 0U) {
            if (req->id_or_pos > (uint32_t)fw->rule_count + 1U) {
                return MICROS_VFS_RESULT_RANGE;
            }
            insert_idx = (size_t)(req->id_or_pos - 1U);
            for (size_t k = fw->rule_count; k > insert_idx; --k) {
                net_copy(&fw->rules[k], &fw->rules[k - 1U], sizeof(fw->rules[0]));
            }
        }
        struct micros_net_fw_rule r;

        net_zero(&r, sizeof(r));
        if (++fw->next_rule_id == 0U) {
            fw->next_rule_id = 1U;
        }
        r.id = fw->next_rule_id;
        r.dir = dir;
        r.action = action;
        r.family = family;
        r.proto = proto;
        r.iface = iface;
        r.src_prefix = src_pfx;
        r.dst_prefix = dst_pfx;
        r.flags = rflags;
        r.sport_min = sp_min;
        r.sport_max = sp_max;
        r.dport_min = dp_min;
        r.dport_max = dp_max;
        if (src_pfx != 0U) {
            net_copy(r.src_ip, req->ip_a, 16U);
            fw_mask_ip(r.src_ip, src_pfx, family);
        }
        if (dst_pfx != 0U) {
            net_copy(r.dst_ip, req->ip_b, 16U);
            fw_mask_ip(r.dst_ip, dst_pfx, family);
        }
        net_copy(&fw->rules[insert_idx], &r, sizeof(fw->rules[0]));
        ++fw->rule_count;
        if (val_out != NULL) {
            *val_out = r.id;
        }
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_NET_CFG_FW_RULE_DEL: {
        if (req->id_or_pos == 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        for (uint16_t i = 0; i < fw->rule_count; ++i) {
            if (fw->rules[i].id == req->id_or_pos) {
                for (uint16_t k = i; k + 1U < fw->rule_count; ++k) {
                    net_copy(&fw->rules[k], &fw->rules[k + 1U], sizeof(fw->rules[0]));
                }
                --fw->rule_count;
                net_zero(&fw->rules[fw->rule_count], sizeof(fw->rules[0]));
                return MICROS_VFS_RESULT_OK;
            }
        }
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    case MICROS_NET_CFG_FW_FLUSH:
        fw->rule_count = 0U;
        net_zero(fw->rules, sizeof(fw->rules));
        return MICROS_VFS_RESULT_OK;
    case MICROS_NET_CFG_FW_ZERO:
        fw->default_in_packets = 0U;
        fw->default_in_bytes = 0U;
        fw->default_out_packets = 0U;
        fw->default_out_bytes = 0U;
        fw->reject_sent = 0U;
        for (uint16_t i = 0; i < fw->rule_count; ++i) {
            fw->rules[i].packets = 0U;
            fw->rules[i].bytes = 0U;
        }
        return MICROS_VFS_RESULT_OK;
    case MICROS_NET_CFG_CT_FLUSH:
        net_zero(fw->conntrack, sizeof(fw->conntrack));
        return MICROS_VFS_RESULT_OK;
    default:
        return MICROS_VFS_RESULT_BAD_TYPE;
    }
}

void micros_net_fill_fw_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_fw_snapshot *out
)
{
    if (state == NULL || out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (caller_ns >= MICROS_NET_NS_MAX || !state->netns[caller_ns].in_use) {
        return;
    }
    const struct micros_net_fw_state *fw = &state->fw[caller_ns];

    out->enabled = fw->enabled ? 1U : 0U;
    out->in_policy = fw->in_policy;
    out->out_policy = fw->out_policy;
    out->skip_lo = fw->skip_lo ? 1U : 0U;
    out->rule_count = fw->rule_count;
    out->default_in_packets = fw->default_in_packets;
    out->default_in_bytes = fw->default_in_bytes;
    out->default_out_packets = fw->default_out_packets;
    out->default_out_bytes = fw->default_out_bytes;
    out->reject_sent = fw->reject_sent;

    uint16_t active_ct = 0U;

    for (size_t i = 0; i < MICROS_NET_CONNTRACK_CAPACITY; ++i) {
        if (fw->conntrack[i].in_use && now_ms < fw->conntrack[i].expire_ms) {
            ++active_ct;
        }
    }
    out->conntrack_count = active_ct;

    for (uint16_t i = 0; i < fw->rule_count && i < MICROS_NET_FW_RULE_CAPACITY; ++i) {
        const struct micros_net_fw_rule *s = &fw->rules[i];
        struct micros_net_fw_rule_info *d = &out->rules[i];

        d->id = s->id;
        d->dir = s->dir;
        d->action = s->action;
        d->family = s->family;
        d->proto = s->proto;
        d->iface = s->iface;
        d->src_prefix = s->src_prefix;
        d->dst_prefix = s->dst_prefix;
        d->flags = s->flags;
        d->sport_min = s->sport_min;
        d->sport_max = s->sport_max;
        d->dport_min = s->dport_min;
        d->dport_max = s->dport_max;
        d->reserved = 0U;
        net_copy(d->src_ip, s->src_ip, 16U);
        net_copy(d->dst_ip, s->dst_ip, 16U);
        d->packets = s->packets;
        d->bytes = s->bytes;
    }
}

void micros_net_fill_fw_snapshot(
    const struct micros_net_state *state,
    uint64_t now_ms,
    struct micros_net_fw_snapshot *out
)
{
    micros_net_fill_fw_snapshot_ns(state, 0U, now_ms, out);
}

void micros_net_fill_conntrack_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_conntrack_snapshot *out
)
{
    if (state == NULL || out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (caller_ns >= MICROS_NET_NS_MAX || !state->netns[caller_ns].in_use) {
        return;
    }
    const struct micros_net_fw_state *fw = &state->fw[caller_ns];

    for (size_t i = 0; i < MICROS_NET_CONNTRACK_CAPACITY && out->count < MICROS_NET_CONNTRACK_CAPACITY; ++i) {
        const struct micros_net_ct_entry *s = &fw->conntrack[i];

        if (!s->in_use || now_ms >= s->expire_ms) {
            continue;
        }
        struct micros_net_conntrack_info *d = &out->entries[out->count++];

        d->id = s->id;
        d->family = s->family;
        d->proto = s->proto;
        d->ct_state = s->ct_state;
        d->iface = s->iface;
        d->orig_port = s->orig_port;
        d->reply_port = s->reply_port;
        uint64_t rem = s->expire_ms - now_ms;

        d->ttl_ms = rem > UINT32_MAX ? UINT32_MAX : (uint32_t)rem;
        net_copy(d->orig_ip, s->orig_ip, 16U);
        net_copy(d->reply_ip, s->reply_ip, 16U);
        d->packets = s->packets;
        d->bytes = s->bytes;
    }
}

void micros_net_fill_conntrack_snapshot(
    const struct micros_net_state *state,
    uint64_t now_ms,
    struct micros_net_conntrack_snapshot *out
)
{
    micros_net_fill_conntrack_snapshot_ns(state, 0U, now_ms, out);
}
