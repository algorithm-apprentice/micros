#include "servers/net/net_internal.h"

#define DHCP_MAGIC_COOKIE UINT32_C(0x63825363)
#define DHCP_MSG_DISCOVER 1U
#define DHCP_MSG_OFFER 2U
#define DHCP_MSG_REQUEST 3U
#define DHCP_MSG_ACK 5U
#define DHCP_MSG_NAK 6U

static void dhcp_send_message(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t msg_type,
    uint32_t req_ip_be,
    uint32_t server_ip_be
)
{
    uint8_t *udp = state->l4_tx_buf;
    uint8_t *p = udp + 8;
    size_t off = 0U;

    net_zero(p, 300U);
    p[0] = 1U;  /* BOOTREQUEST */
    p[1] = 1U;  /* Ethernet */
    p[2] = 6U;  /* HLEN */
    p[3] = 0U;  /* HOPS */
    net_wr32(&p[4], state->dhcp.xid);
    net_wr16(&p[10], UINT16_C(0x8000)); /* Broadcast flag */
    net_copy(&p[28], state->cfg.mac, 6U);
    net_wr32(&p[236], DHCP_MAGIC_COOKIE);
    off = 240U;

    /* Option 53: DHCP Message Type */
    p[off++] = 53U;
    p[off++] = 1U;
    p[off++] = msg_type;

    if (msg_type == DHCP_MSG_REQUEST) {
        if (req_ip_be != 0U) {
            p[off++] = 50U;
            p[off++] = 4U;
            net_ipv4_to_bytes(req_ip_be, &p[off]);
            off += 4U;
        }
        if (server_ip_be != 0U) {
            p[off++] = 54U;
            p[off++] = 4U;
            net_ipv4_to_bytes(server_ip_be, &p[off]);
            off += 4U;
        }
    }
    /* Option 55: Parameter Request List (subnet mask, router, DNS) */
    p[off++] = 55U;
    p[off++] = 3U;
    p[off++] = 1U;
    p[off++] = 3U;
    p[off++] = 6U;
    p[off++] = 255U; /* End */

    size_t dhcp_len = off < 300U ? 300U : off;
    size_t ulen = 8U + dhcp_len;

    net_wr16(&udp[0], 68U);
    net_wr16(&udp[2], 67U);
    net_wr16(&udp[4], (uint16_t)ulen);
    net_wr16(&udp[6], 0U);
    uint16_t ck = net_ipv4_l4_checksum(0U, UINT32_C(0xffffffff), MICROS_VFS_IPPROTO_UDP, udp, ulen);
    net_wr16(&udp[6], ck == 0U ? UINT16_C(0xffff) : ck);

    /* Bypass src_be auto-fill by building raw IPv4 header with src 0.0.0.0 -> 255.255.255.255 */
    uint8_t *ip = state->ip_tx_buf;
    size_t total_len = 20U + ulen;

    ip[0] = 0x45U;
    ip[1] = 0U;
    net_wr16(&ip[2], (uint16_t)total_len);
    net_wr16(&ip[4], ++state->ipv4_id_seq);
    net_wr16(&ip[6], UINT16_C(0x4000));
    ip[8] = 64U;
    ip[9] = MICROS_VFS_IPPROTO_UDP;
    ip[10] = 0U;
    ip[11] = 0U;
    net_zero(&ip[12], 4U);
    net_ipv4_to_bytes(UINT32_C(0xffffffff), &ip[16]);
    uint16_t ipck = net_ipv4_checksum(ip, 20U);
    net_wr16(&ip[10], ipck);
    net_copy(&ip[20], udp, ulen);
    (void)net_arp_send_or_queue(state, io, UINT32_C(0xffffffff), ip, total_len);
}

void micros_net_dhcp_start(
    struct micros_net_state *state,
    const struct micros_net_io *io
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;

    if (state == NULL) {
        return;
    }
    net_zero(&state->dhcp, sizeof(state->dhcp));
    state->dhcp.phase = MICROS_DHCP_SELECTING;
    state->dhcp.xid = UINT32_C(0x4d494300) ^ ((uint32_t)state->cfg.mac[4] << 8)
        ^ (uint32_t)state->cfg.mac[5];
    state->dhcp.next_retry_ms = now_ms + 500U;
    dhcp_send_message(state, io, DHCP_MSG_DISCOVER, 0U, 0U);
}

void net_dhcp_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t *payload,
    size_t len
)
{
    if (len < 244U || payload[0] != 2U) { /* BOOTREPLY */
        return;
    }
    if (net_rd32(&payload[4]) != state->dhcp.xid) {
        return;
    }
    if (!net_eq(&payload[28], state->cfg.mac, 6U)) {
        return;
    }
    if (net_rd32(&payload[236]) != DHCP_MAGIC_COOKIE) {
        return;
    }
    uint32_t yiaddr = net_ipv4_from_bytes(&payload[16]);
    uint8_t msg_type = 0U;
    uint32_t mask_be = net_ipv4_make(255U, 255U, 255U, 0U);
    uint32_t gw_be = 0U;
    uint32_t dns_be = 0U;
    uint32_t server_be = net_ipv4_from_bytes(&payload[20]);
    uint32_t lease = 3600U;
    size_t off = 240U;

    while (off < len) {
        uint8_t opt = payload[off++];

        if (opt == 0U) {
            continue;
        }
        if (opt == 255U) {
            break;
        }
        if (off >= len) {
            break;
        }
        uint8_t olen = payload[off++];

        if (olen > len - off) {
            break;
        }
        if (opt == 53U && olen == 1U) {
            msg_type = payload[off];
        } else if (opt == 1U && olen == 4U) {
            mask_be = net_ipv4_from_bytes(&payload[off]);
        } else if (opt == 3U && olen >= 4U) {
            gw_be = net_ipv4_from_bytes(&payload[off]);
        } else if (opt == 6U && olen >= 4U) {
            dns_be = net_ipv4_from_bytes(&payload[off]);
        } else if (opt == 51U && olen == 4U) {
            lease = net_rd32(&payload[off]);
        } else if (opt == 54U && olen == 4U) {
            server_be = net_ipv4_from_bytes(&payload[off]);
        }
        off += olen;
    }

    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;

    if (state->dhcp.phase == MICROS_DHCP_SELECTING && msg_type == DHCP_MSG_OFFER && yiaddr != 0U) {
        state->dhcp.phase = MICROS_DHCP_REQUESTING;
        state->dhcp.offered_ip_be = yiaddr;
        state->dhcp.server_ip_be = server_be;
        state->dhcp.mask_be = mask_be;
        state->dhcp.gw_be = gw_be;
        state->dhcp.dns_be = dns_be;
        state->dhcp.lease_sec = lease;
        state->dhcp.retries = 0U;
        state->dhcp.next_retry_ms = now_ms + 500U;
        dhcp_send_message(state, io, DHCP_MSG_REQUEST, yiaddr, server_be);
    } else if (state->dhcp.phase == MICROS_DHCP_REQUESTING && msg_type == DHCP_MSG_ACK && yiaddr != 0U) {
        state->dhcp.phase = MICROS_DHCP_BOUND;
        state->dhcp.offered_ip_be = yiaddr;
        state->dhcp.mask_be = mask_be;
        state->dhcp.gw_be = gw_be != 0U ? gw_be : state->dhcp.gw_be;
        state->dhcp.dns_be = dns_be != 0U ? dns_be : state->dhcp.dns_be;
        state->dhcp.lease_sec = lease;
        state->dhcp.next_retry_ms = 0U;
        micros_net_set_ipv4(
            state,
            yiaddr,
            state->dhcp.mask_be,
            state->dhcp.gw_be != 0U ? state->dhcp.gw_be : state->cfg.gateway_v4_be,
            state->dhcp.dns_be != 0U ? state->dhcp.dns_be : state->cfg.dns_v4_be
        );
    } else if (msg_type == DHCP_MSG_NAK) {
        state->dhcp.phase = MICROS_DHCP_IDLE;
        state->dhcp.next_retry_ms = 0U;
    }
}

void net_dhcp_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
)
{
    uint64_t now_ms = (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;

    if (
        (state->dhcp.phase != MICROS_DHCP_SELECTING && state->dhcp.phase != MICROS_DHCP_REQUESTING)
        || state->dhcp.next_retry_ms == 0U
        || now_ms < state->dhcp.next_retry_ms
    ) {
        return;
    }
    if (state->dhcp.retries >= 4U) {
        /* Keep configured static fallback address cleanly. */
        state->dhcp.phase = MICROS_DHCP_IDLE;
        state->dhcp.next_retry_ms = 0U;
        return;
    }
    ++state->dhcp.retries;
    state->dhcp.next_retry_ms = now_ms + (UINT64_C(500) << state->dhcp.retries);
    if (state->dhcp.phase == MICROS_DHCP_SELECTING) {
        dhcp_send_message(state, io, DHCP_MSG_DISCOVER, 0U, 0U);
    } else {
        dhcp_send_message(
            state, io, DHCP_MSG_REQUEST, state->dhcp.offered_ip_be, state->dhcp.server_ip_be
        );
    }
}
