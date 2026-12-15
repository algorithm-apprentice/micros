#ifndef MICROS_SERVERS_NET_NET_INTERNAL_H
#define MICROS_SERVERS_NET_NET_INTERNAL_H

#include "servers/net/net_core.h"

#define NET_ETHERTYPE_IPV4 UINT16_C(0x0800)
#define NET_ETHERTYPE_ARP UINT16_C(0x0806)
#define NET_ETHERTYPE_IPV6 UINT16_C(0x86dd)

#define NET_ICMP_ECHO_REPLY UINT8_C(0)
#define NET_ICMP_DEST_UNREACH UINT8_C(3)
#define NET_ICMP_ECHO_REQUEST UINT8_C(8)
#define NET_ICMP_TIME_EXCEEDED UINT8_C(11)

#define NET_ICMPV6_DEST_UNREACH UINT8_C(1)
#define NET_ICMPV6_PKT_TOO_BIG UINT8_C(2)
#define NET_ICMPV6_TIME_EXCEEDED UINT8_C(3)
#define NET_ICMPV6_ECHO_REQUEST UINT8_C(128)
#define NET_ICMPV6_ECHO_REPLY UINT8_C(129)
#define NET_ICMPV6_ROUTER_SOL UINT8_C(133)
#define NET_ICMPV6_ROUTER_ADV UINT8_C(134)
#define NET_ICMPV6_NEIGHBOR_SOL UINT8_C(135)
#define NET_ICMPV6_NEIGHBOR_ADV UINT8_C(136)

#define NET_TCP_FIN UINT8_C(0x01)
#define NET_TCP_SYN UINT8_C(0x02)
#define NET_TCP_RST UINT8_C(0x04)
#define NET_TCP_PSH UINT8_C(0x08)
#define NET_TCP_ACK UINT8_C(0x10)

static inline uint16_t net_rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void net_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xffU);
}

static inline uint32_t net_rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24)
        | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8)
        | (uint32_t)p[3];
}

static inline void net_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xffU);
    p[2] = (uint8_t)((v >> 8) & 0xffU);
    p[3] = (uint8_t)(v & 0xffU);
}

static inline uint32_t net_rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static inline uint32_t net_ipv4_from_bytes(const uint8_t b[4])
{
    /* Network byte order stored in uint32_t as little-endian memory image (matches in_addr.s_addr) */
    return net_rd32_le(b);
}

static inline void net_ipv4_to_bytes(uint32_t ip_be, uint8_t out[4])
{
    out[0] = (uint8_t)(ip_be & 0xffU);
    out[1] = (uint8_t)((ip_be >> 8) & 0xffU);
    out[2] = (uint8_t)((ip_be >> 16) & 0xffU);
    out[3] = (uint8_t)((ip_be >> 24) & 0xffU);
}

static inline uint32_t net_ipv4_make(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    uint8_t bytes[4] = {a, b, c, d};

    return net_ipv4_from_bytes(bytes);
}

static inline bool net_seq_lt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static inline bool net_seq_le(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) <= 0;
}

static inline bool net_seq_gt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

void net_zero(void *dst, size_t len);
void net_copy(void *dst, const void *src, size_t len);
bool net_eq(const void *a, const void *b, size_t len);

/* Checksums */
uint32_t net_cksum_add(uint32_t sum, const uint8_t *data, size_t len);
uint16_t net_cksum_finish(uint32_t sum);
uint16_t net_ipv4_checksum(const uint8_t *hdr, size_t len);
uint16_t net_ipv4_l4_checksum(
    uint32_t src_be,
    uint32_t dst_be,
    uint8_t proto,
    const uint8_t *payload,
    size_t len
);
uint16_t net_ipv6_l4_checksum(
    const uint8_t src[16],
    const uint8_t dst[16],
    uint8_t next_hdr,
    const uint8_t *payload,
    size_t len
);

/* Address helpers */
bool net_ipv6_is_zero(const uint8_t ip[16]);
bool net_ipv6_is_loopback(const uint8_t ip[16]);
bool net_ipv6_is_v4mapped(const uint8_t ip[16]);
bool net_ipv6_is_linklocal(const uint8_t ip[16]);
bool net_ipv6_is_multicast(const uint8_t ip[16]);
bool net_ipv4_is_loopback(uint32_t ip_be);
bool net_ipv4_is_local(const struct micros_net_state *state, uint8_t ns, uint32_t ip_be);
uint32_t net_ipv4_select_src(const struct micros_net_state *state, uint8_t ns, uint32_t dst_be);
bool net_ipv6_is_local(const struct micros_net_state *state, uint8_t ns, const uint8_t ip[16]);
void net_make_v4mapped(uint32_t ip_be, uint8_t out[16]);
uint32_t net_extract_v4mapped(const uint8_t ip[16]);
void net_make_eui64_linklocal(const uint8_t mac[6], uint8_t out[16]);
void net_ipv6_select_src(
    const struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16],
    uint8_t src_out[16]
);

/* Socket lookup & ring helpers */
uint32_t net_make_handle(uint32_t generation, uint16_t slot);
struct micros_net_socket *net_lookup_socket(
    struct micros_net_state *state,
    uint32_t handle,
    uint16_t *slot_out
);
const struct micros_net_socket *net_lookup_socket_const(
    const struct micros_net_state *state,
    uint32_t handle
);
int16_t net_alloc_socket_slot(struct micros_net_state *state);
void net_release_socket_slot(struct micros_net_state *state, uint16_t slot);
uint16_t net_alloc_ephemeral_port(
    struct micros_net_state *state,
    uint8_t ns,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol
);
bool net_port_in_use(
    const struct micros_net_state *state,
    uint8_t ns,
    int16_t ignore_slot,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol,
    uint16_t port,
    const struct micros_net_addr *bind_addr,
    bool reuseaddr,
    bool v6only
);
size_t net_ring_write(
    uint8_t *buf,
    uint16_t *head,
    uint16_t *len,
    size_t cap,
    const uint8_t *src,
    size_t count
);
size_t net_ring_read(
    const uint8_t *buf,
    uint16_t *head,
    uint16_t *len,
    size_t cap,
    uint8_t *dst,
    size_t count,
    bool peek
);
void net_ring_peek_at(
    const uint8_t *buf,
    uint16_t head,
    size_t cap,
    size_t offset,
    uint8_t *dst,
    size_t count
);
void net_ring_drop(uint16_t *head, uint16_t *len, size_t cap, size_t count);
bool net_dgram_push(
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    const struct micros_net_addr *src
);

/* L2 / ARP / NDP */
bool net_eth_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t dst_mac[6],
    uint16_t ethertype,
    const uint8_t *payload,
    size_t payload_len
);
void net_arp_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t *pkt,
    size_t len
);
void net_arp_update(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t ip_be,
    const uint8_t mac[6]
);
bool net_arp_send_or_queue(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t next_hop_be,
    const uint8_t *ipv4_pkt,
    size_t len
);
void net_ndp_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t src_ip[16],
    const uint8_t dst_ip[16],
    const uint8_t *icmp,
    size_t len
);
void net_ndp_update(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t ip[16],
    const uint8_t mac[6]
);
bool net_ndp_send_or_queue(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t next_hop[16],
    const uint8_t *ipv6_pkt,
    size_t len
);
void net_l2_tick(
    struct micros_net_state *state,
    uint64_t now_ms
);

/* Virtual delivery queue (loopback & cross-netns veth) */
void net_vqueue_drain(
    struct micros_net_state *state,
    const struct micros_net_io *io
);
void net_vqueue_deliver(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t dst_ns,
    uint8_t rx_iface,
    bool is_v6,
    const uint8_t *pkt,
    size_t len
);

/* IPv4 & IPv6 */
void net_ipv4_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
);
bool net_ipv4_tx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint32_t dst_be,
    uint8_t proto,
    uint8_t ttl,
    const uint8_t *payload,
    size_t payload_len
);
bool net_ipv4_tx_raw_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t *raw_ip_pkt,
    size_t len
);

void net_ipv6_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
);
bool net_ipv6_tx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    uint8_t next_hdr,
    uint8_t hop_limit,
    const uint8_t *payload,
    size_t payload_len
);

/* L4: UDP, Raw, TCP, DHCP */
void net_udp_rx_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint32_t dst_be,
    const uint8_t *udp,
    size_t len
);
void net_udp_rx_v6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    const uint8_t *udp,
    size_t len
);
enum micros_vfs_result net_udp_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    const struct micros_net_addr *dest_or_null,
    size_t *sent_out
);

void net_raw_rx_v4(
    struct micros_net_state *state,
    uint8_t ns,
    uint32_t src_be,
    uint8_t proto,
    const uint8_t *ip_pkt,
    size_t ip_len
);
void net_raw_rx_v6(
    struct micros_net_state *state,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    uint8_t next_hdr,
    const uint8_t *payload,
    size_t payload_len
);
enum micros_vfs_result net_raw_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    const struct micros_net_addr *dest_or_null,
    size_t *sent_out
);

void net_tcp_rx_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint32_t src_be,
    uint32_t dst_be,
    const uint8_t *tcp,
    size_t len
);
void net_tcp_rx_v6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    const uint8_t src[16],
    const uint8_t dst[16],
    const uint8_t *tcp,
    size_t len
);
enum micros_vfs_result net_tcp_connect(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const struct micros_net_addr *dest,
    bool nonblock
);
enum micros_vfs_result net_tcp_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s,
    const uint8_t *data,
    size_t len,
    size_t *sent_out
);
void net_tcp_shutdown_wr(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s
);
void net_tcp_close(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint16_t slot
);
void net_tcp_on_recv_consumed(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_socket *s
);
void net_tcp_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
);

void net_dhcp_rx(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t *payload,
    size_t len
);
void net_dhcp_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
);

/* Dynamic L3 Routing, Interface & ARP control (net_route.c) */
void net_route_init(struct micros_net_state *state);
void net_route_sync_system_ns(struct micros_net_state *state, uint8_t ns);
void net_route_sync_system(struct micros_net_state *state);
void net_route_clear_ns(struct micros_net_state *state, uint8_t ns);
void net_route_remove_iface(struct micros_net_state *state, uint8_t ns, uint8_t iface);
uint8_t net_route_peek_iface_v4(
    const struct micros_net_state *state,
    uint8_t ns,
    uint32_t dst_be
);
bool net_route_lookup_v4(
    struct micros_net_state *state,
    uint8_t ns,
    uint32_t dst_be,
    uint32_t *next_hop_out,
    uint8_t *iface_out
);
uint8_t net_route6_peek_iface(
    const struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16]
);
uint32_t net_iface_mtu(
    const struct micros_net_state *state,
    uint8_t ns,
    uint8_t iface
);
bool net_route6_lookup(
    struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16],
    uint8_t next_hop_out[16],
    uint8_t *iface_out
);
enum micros_vfs_result net_cfg_iface_set(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
);
enum micros_vfs_result net_cfg_route_add(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
);
enum micros_vfs_result net_cfg_route_del(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
);
enum micros_vfs_result net_cfg_route6_add(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
);
enum micros_vfs_result net_cfg_route6_del(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
);
enum micros_vfs_result net_cfg_arp_set(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req
);
enum micros_vfs_result net_cfg_arp_del(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
);
enum micros_vfs_result net_cfg_arp_flush(
    struct micros_net_state *state,
    const struct micros_net_config_req *req
);

/* Stateful packet filter & connection tracking (net_fw.c) */
void net_fw_init(struct micros_net_state *state);
void net_fw_reset_ns(struct micros_net_state *state, uint8_t ns);
void net_fw_remove_iface(struct micros_net_state *state, uint8_t ns, uint8_t iface);
void net_fw_tick(struct micros_net_state *state, uint64_t now_ms);
bool net_fw_check_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t dir,
    uint8_t iface,
    const uint8_t *ip_pkt,
    size_t ip_len
);
bool net_fw_check_v6(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t dir,
    uint8_t iface,
    const uint8_t *ip_pkt,
    size_t ip_len
);
enum micros_vfs_result net_cfg_fw_dispatch(
    struct micros_net_state *state,
    const struct micros_net_config_req *req,
    uint32_t *val_out
);

/* WireGuard L3 VPN tunnel (wg0) */
void net_wg_init(struct micros_net_state *state);
bool net_wg_is_v6_routed(const struct micros_net_state *state, const uint8_t dst[16]);
bool net_wg_tx_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6
);
bool net_wg_rx_udp(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t src_family,
    const uint8_t src_ip[16],
    uint16_t src_port,
    const uint8_t *payload,
    size_t len
);
void net_wg_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
);
uint64_t net_wg_next_timeout_ms(const struct micros_net_state *state);
enum micros_vfs_result net_cfg_wg_dispatch(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req,
    uint32_t *val_out
);

/* Network namespaces, veth pairs, L3 forwarding & stateful NAT (net_ns_nat.c) */
void net_ns_nat_init(struct micros_net_state *state);
void net_ns_nat_tick(struct micros_net_state *state, uint64_t now_ms);
uint8_t net_resolve_iface_name(
    const struct micros_net_state *state,
    uint8_t ns,
    const char *name,
    uint8_t fallback_iface
);
bool net_veth_find_by_name(
    const struct micros_net_state *state,
    uint8_t ns,
    const char *name,
    uint8_t *slot_out
);
bool net_bridge_find_by_name(
    const struct micros_net_state *state,
    uint8_t ns,
    const char *name,
    uint8_t *slot_out
);
bool net_veth_tx_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ep_slot,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6
);
bool net_bridge_tx_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t br_slot,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6
);
bool net_veth_find_v6_egress(
    const struct micros_net_state *state,
    uint8_t ns,
    const uint8_t dst[16],
    uint8_t *ep_slot_out
);
bool net_nat_port_in_use(
    const struct micros_net_state *state,
    uint8_t proto,
    uint16_t port
);
bool net_nat_prerouting_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
);
bool net_nat_forward_v4(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
);
bool net_ipv6_forward(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t ns,
    uint8_t rx_iface,
    const uint8_t *pkt,
    size_t len
);
enum micros_vfs_result net_cfg_ns_nat_dispatch(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req,
    uint32_t *val_out
);

#endif
