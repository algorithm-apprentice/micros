#ifndef MICROS_SERVERS_NET_NET_CORE_H
#define MICROS_SERVERS_NET_NET_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/net.h"
#include "micros/vfs.h"
#include "servers/net/net_wg_crypto.h"

enum {
    MICROS_NET_ARP_CAPACITY = 16,
    MICROS_NET_NDP_CAPACITY = 16,
    MICROS_NET_PENDING_TX_CAPACITY = 8,
    MICROS_NET_LOOP_QUEUE_CAPACITY = 8,
    MICROS_NET_TCP_BUF_SIZE = 4096,
    MICROS_NET_DGRAM_QUEUE_MAX = 8,
    MICROS_NET_ACCEPT_BACKLOG_MAX = 8,
    MICROS_NET_EPHEMERAL_MIN = 49152,
    MICROS_NET_EPHEMERAL_MAX = 65535,
    MICROS_NET_TCP_MSS_V4 = 1460,
    MICROS_NET_TCP_MSS_V6 = 1440,
    MICROS_NET_TCP_RTO_INITIAL_MS = 200,
    MICROS_NET_TCP_RTO_MAX_MS = 8000,
    MICROS_NET_TCP_MAX_RETRIES = 6,
    MICROS_NET_TCP_TIMEWAIT_MS = 2000,
    MICROS_NET_ARP_TTL_MS = 60000,
    MICROS_NET_PENDING_TTL_MS = 3000,
};

struct micros_net_io {
    void *context;
    bool (*tx_frame)(void *context, const uint8_t *frame, size_t len);
    uint64_t (*now_ms)(void *context);
};

struct micros_net_addr {
    uint16_t family;   /* MICROS_VFS_AF_INET or MICROS_VFS_AF_INET6 or MICROS_VFS_AF_UNSPEC */
    uint16_t port;     /* host byte order */
    uint32_t flowinfo; /* IPv6 flowinfo */
    uint32_t scope_id; /* IPv6 scope_id */
    uint8_t ip[16];    /* IPv4 stored in ip[0..3] network byte order; IPv6 in ip[0..15] */
};

struct micros_net_dgram_meta {
    uint16_t len;
    uint16_t src_family;
    uint16_t src_port;
    uint16_t reserved;
    uint8_t src_ip[16];
};

struct micros_net_socket {
    bool in_use;
    bool owner_closed; /* TCP orphan waiting for FIN/TIME_WAIT */
    uint32_t generation;
    uint16_t domain;
    uint16_t sock_type;
    uint8_t protocol;
    bool bound;
    bool connected;
    bool listening;
    bool reuseaddr;
    bool v6only;
    bool nodelay;
    bool broadcast;
    bool hdrincl;
    bool shut_rd;
    bool shut_wr;
    bool rx_eof;
    bool peer_reset;
    bool is_root;
    uint8_t net_ns;
    uint8_t ttl;
    int32_t so_error;
    uint32_t sndbuf;
    uint32_t rcvbuf;

    struct micros_net_addr local;
    struct micros_net_addr peer;

    /* Accept queue for listening TCP sockets */
    uint8_t backlog;
    uint8_t accept_head;
    uint8_t accept_count;
    uint32_t accept_queue[MICROS_NET_ACCEPT_BACKLOG_MAX];
    int16_t parent_slot; /* >= 0 if spawned by listener and not yet accepted */
    bool accepted_ready;

    /* TCP FSM */
    enum micros_net_tcp_state tcp_state;
    uint32_t iss;
    uint32_t irs;
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t rcv_nxt;
    uint32_t snd_wnd;
    uint32_t fin_seq;
    bool fin_queued;
    bool syn_acked;
    uint32_t rto_ms;
    uint8_t retrans_count;
    uint64_t retrans_deadline_ms;
    uint64_t timewait_deadline_ms;

    /* Receive ring buffer (stream bytes OR concatenated datagrams) */
    uint16_t rx_head;
    uint16_t rx_len;
    uint8_t rx_buf[MICROS_NET_TCP_BUF_SIZE];

    /* Datagram / raw packet metadata ring */
    uint8_t dg_head;
    uint8_t dg_count;
    struct micros_net_dgram_meta dg_meta[MICROS_NET_DGRAM_QUEUE_MAX];

    /* TCP send buffer (holds unacked + queued bytes starting at snd_una) */
    uint16_t tx_head;
    uint16_t tx_len;
    uint8_t tx_buf[MICROS_NET_TCP_BUF_SIZE];
};

struct micros_net_arp_entry {
    bool valid;
    bool permanent;
    uint32_t ipv4_be;
    uint8_t mac[6];
    uint64_t expire_ms;
};

struct micros_net_ndp_entry {
    bool valid;
    uint8_t ipv6[16];
    uint8_t mac[6];
    uint64_t expire_ms;
};

struct micros_net_pending_tx {
    bool in_use;
    bool is_ipv6;
    uint32_t next_hop_v4_be;
    uint8_t next_hop_v6[16];
    uint16_t ethertype;
    uint16_t payload_len;
    uint64_t expire_ms;
    uint8_t payload[MICROS_NET_MTU_DEFAULT];
};

enum micros_net_dhcp_phase {
    MICROS_DHCP_IDLE = 0,
    MICROS_DHCP_SELECTING = 1,
    MICROS_DHCP_REQUESTING = 2,
    MICROS_DHCP_BOUND = 3,
};

struct micros_net_dhcp_state {
    enum micros_net_dhcp_phase phase;
    uint32_t xid;
    uint32_t offered_ip_be;
    uint32_t server_ip_be;
    uint32_t mask_be;
    uint32_t gw_be;
    uint32_t dns_be;
    uint32_t lease_sec;
    uint64_t next_retry_ms;
    uint8_t retries;
};

struct micros_net_route_entry {
    bool in_use;
    bool is_system;
    uint8_t iface;
    uint8_t prefix_len;
    uint8_t flags;
    uint16_t metric;
    uint32_t dest_be;
    uint32_t mask_be;
    uint32_t gateway_be;
    uint32_t use_count;
};

struct micros_net_route6_entry {
    bool in_use;
    bool is_system;
    uint8_t iface;
    uint8_t prefix_len;
    uint8_t flags;
    uint16_t metric;
    uint8_t dest[16];
    uint8_t gateway[16];
    uint32_t use_count;
};

struct micros_net_fw_rule {
    uint32_t id;
    uint8_t dir;
    uint8_t action;
    uint8_t family;
    uint8_t proto;
    uint8_t iface;
    uint8_t src_prefix;
    uint8_t dst_prefix;
    uint8_t flags;
    uint16_t sport_min;
    uint16_t sport_max;
    uint16_t dport_min;
    uint16_t dport_max;
    uint8_t src_ip[16];
    uint8_t dst_ip[16];
    uint64_t packets;
    uint64_t bytes;
};

struct micros_net_ct_entry {
    bool in_use;
    uint8_t family;
    uint8_t proto;
    uint8_t ct_state;
    uint8_t iface;
    uint8_t orig_dir;
    uint16_t orig_port;
    uint16_t reply_port;
    uint32_t id;
    uint8_t orig_ip[16];
    uint8_t reply_ip[16];
    uint64_t expire_ms;
    uint64_t packets;
    uint64_t bytes;
};

struct micros_net_fw_state {
    bool enabled;
    bool skip_lo;
    uint8_t in_policy;
    uint8_t out_policy;
    uint16_t rule_count;
    uint32_t next_rule_id;
    uint32_t next_ct_id;
    uint64_t default_in_packets;
    uint64_t default_in_bytes;
    uint64_t default_out_packets;
    uint64_t default_out_bytes;
    uint64_t reject_sent;
    struct micros_net_fw_rule rules[MICROS_NET_FW_RULE_CAPACITY];
    struct micros_net_ct_entry conntrack[MICROS_NET_CONNTRACK_CAPACITY];
};

struct micros_net_config {
    uint8_t mac[6];
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint32_t gateway_v4_be;
    uint32_t dns_v4_be;
    uint8_t ipv6_ll[16];     /* fe80::EUI-64 */
    uint8_t ipv6_global[16]; /* fd00::15 (or SLAAC prefix) */
    uint8_t ipv6_prefix_len;
    uint8_t gateway_v6[16];
    bool link_up;
};

struct micros_net_wg_allowed_ip {
    uint8_t family; /* 4 or 6 */
    uint8_t prefix_len;
    uint8_t ip[16];
};

struct micros_net_wg_session {
    bool valid;
    bool is_initiator;
    uint32_t local_index;
    uint32_t remote_index;
    uint8_t send_key[32];
    uint8_t recv_key[32];
    uint64_t send_counter;
    uint64_t recv_max;
    uint64_t replay_bitmap[33]; /* RFC 6479 2048-bit window + 64-bit redundant word */
    uint64_t created_ms;
};

struct micros_net_wg_handshake {
    bool in_progress;
    uint32_t local_index;
    uint8_t ephemeral_priv[32];
    uint8_t chaining_key[32];
    uint8_t hash[32];
    uint64_t last_sent_ms;
    uint8_t retries;
};

struct micros_net_wg_peer {
    bool in_use;
    bool has_psk;
    bool has_ss;
    bool has_tai64n;
    uint8_t public_key[32];
    uint8_t psk[32];
    uint8_t precomputed_ss[32];
    uint8_t last_tai64n[12];
    uint8_t endpoint_family; /* 0, 4, or 6 */
    uint16_t endpoint_port;
    uint8_t endpoint_ip[16];
    uint8_t allowed_count;
    struct micros_net_wg_allowed_ip allowed[MICROS_NET_WG_ALLOWED_IPS_MAX];
    uint16_t keepalive_sec;
    struct micros_net_wg_handshake hs;
    struct micros_net_wg_session cur;
    struct micros_net_wg_session next;
    struct micros_net_wg_session prev;
    uint64_t latest_handshake_ms;
    uint64_t last_tx_ms;
    uint64_t last_rx_ms;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint64_t rx_packets;
    uint64_t tx_packets;
    uint16_t staged_len;
    bool staged_is_v6;
    uint8_t staged_pkt[MICROS_NET_WG_MTU_MAX];
};

struct micros_net_wg_state {
    bool link_up;
    bool has_privkey;
    bool encapsulating;
    bool delivering;
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint8_t ipv6[16];
    uint8_t ipv6_prefix_len;
    uint16_t listen_port;
    uint32_t next_index;
    uint32_t tai_bump;
    uint8_t private_key[32];
    uint8_t public_key[32];
    struct net_wg_rng rng;
    struct micros_net_wg_peer peers[MICROS_NET_WG_PEER_CAPACITY];
    uint8_t tx_buf[MICROS_NET_MTU_DEFAULT];
    uint8_t rx_buf[MICROS_NET_MTU_DEFAULT];
    uint64_t stats_rx_packets;
    uint64_t stats_rx_bytes;
    uint64_t stats_tx_packets;
    uint64_t stats_tx_bytes;
    uint64_t stats_rx_drops;
    uint64_t stats_handshakes_ok;
    uint64_t stats_replay_drops;
    uint64_t stats_ckr_drops;
};

struct micros_net_ns_state {
    bool in_use;
    bool ip_forward;
    bool ipv6_forward;
    uint64_t lo_rx_packets;
    uint64_t lo_rx_bytes;
    uint64_t lo_tx_packets;
    uint64_t lo_tx_bytes;
    uint64_t fwd_packets;
    uint64_t fwd_bytes;
    uint64_t fwd_drops;
    uint64_t v6_fwd_packets;
    uint64_t v6_fwd_bytes;
    uint64_t v6_fwd_drops;
};

struct micros_net_veth_ep {
    bool in_use;
    bool link_up;
    uint8_t net_ns;
    uint8_t peer_slot;
    uint8_t master_bridge;
    uint8_t ipv4_prefix_len;
    uint8_t ipv6_prefix_len;
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint8_t mac[6];
    uint8_t ipv6[16];
    uint8_t ipv6_ll[16];
    char name[16];
    uint64_t rx_packets;
    uint64_t rx_bytes;
    uint64_t rx_drops;
    uint64_t tx_packets;
    uint64_t tx_bytes;
};

struct micros_net_bridge_fdb_entry {
    bool in_use;
    uint8_t port_slot;
    uint8_t mac[6];
    uint64_t last_seen_ms;
};

struct micros_net_bridge {
    bool in_use;
    bool link_up;
    uint8_t net_ns;
    uint8_t ipv4_prefix_len;
    uint8_t ipv6_prefix_len;
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint8_t mac[6];
    uint8_t ipv6[16];
    uint8_t ipv6_ll[16];
    char name[16];
    uint64_t rx_packets;
    uint64_t rx_bytes;
    uint64_t rx_drops;
    uint64_t tx_packets;
    uint64_t tx_bytes;
    uint64_t fdb_hits;
    uint64_t flood_packets;
    struct micros_net_bridge_fdb_entry fdb[MICROS_NET_BRIDGE_FDB_CAPACITY];
};

struct micros_net_dnat_rule {
    bool in_use;
    uint8_t proto;
    uint16_t ext_port;
    uint32_t id;
    uint32_t dst_ip_be;
    uint16_t dst_port;
    uint64_t packets;
    uint64_t bytes;
};

struct micros_net_nat_entry {
    bool in_use;
    bool is_dnat;
    bool closing;
    uint8_t proto;
    uint8_t inner_ns;
    uint16_t orig_sport;
    uint16_t orig_dport;
    uint16_t nat_port;
    uint32_t id;
    uint32_t orig_src_be;
    uint32_t orig_dst_be;
    uint32_t nat_ip_be;
    uint64_t expire_ms;
    uint64_t packets;
    uint64_t bytes;
};

struct micros_net_nat_state {
    bool ip_forward;
    bool masquerade;
    uint16_t next_nat_port;
    uint32_t next_dnat_id;
    uint32_t next_nat_id;
    uint64_t fwd_packets;
    uint64_t fwd_bytes;
    uint64_t fwd_drops;
    uint64_t snat_packets;
    uint64_t dnat_packets;
    uint64_t nat_drops;
    struct micros_net_dnat_rule dnat_rules[MICROS_NET_DNAT_RULE_CAPACITY];
    struct micros_net_nat_entry entries[MICROS_NET_NAT_ENTRY_CAPACITY];
    uint8_t fwd_buf[MICROS_NET_MTU_DEFAULT];
};

struct micros_net_state {
    bool initialized;
    bool readiness_dirty;
    bool fw_sending_reject;
    struct micros_net_config cfg;
    uint16_t next_ephemeral_port;
    uint16_t ipv4_id_seq;
    uint32_t tcp_isn_seq;
    uint32_t next_generation;
    struct micros_net_ns_state netns[MICROS_NET_NS_MAX];
    struct micros_net_veth_ep veth[MICROS_NET_VETH_EP_CAPACITY];
    struct micros_net_bridge bridges[MICROS_NET_BRIDGE_CAPACITY];
    struct micros_net_nat_state nat;
    struct micros_net_arp_entry arp[MICROS_NET_ARP_CAPACITY];
    struct micros_net_ndp_entry ndp[MICROS_NET_NDP_CAPACITY];
    struct micros_net_pending_tx pending_tx[MICROS_NET_PENDING_TX_CAPACITY];
    struct micros_net_route_entry ns_routes[MICROS_NET_NS_MAX][MICROS_NET_ROUTE_CAPACITY];
    struct micros_net_route6_entry ns_routes_v6[MICROS_NET_NS_MAX][MICROS_NET_ROUTE6_CAPACITY];
    struct micros_net_fw_state fw[MICROS_NET_NS_MAX];
    struct micros_net_wg_state wg;
    struct micros_net_dhcp_state dhcp;
    struct micros_net_socket sockets[MICROS_NET_SOCKET_CAPACITY];
    uint8_t tx_frame_buf[MICROS_NET_ETH_FRAME_MAX];
    uint8_t ip_tx_buf[MICROS_NET_MTU_DEFAULT];
    uint8_t l4_tx_buf[MICROS_NET_MTU_DEFAULT];
    uint8_t tcp_chunk_buf[MICROS_NET_TCP_MSS_V4];
    uint8_t loop_rx_cur[MICROS_NET_MTU_DEFAULT];
    uint8_t loop_queue[MICROS_NET_LOOP_QUEUE_CAPACITY][MICROS_NET_MTU_DEFAULT];
    uint16_t loop_len[MICROS_NET_LOOP_QUEUE_CAPACITY];
    bool loop_is_v6[MICROS_NET_LOOP_QUEUE_CAPACITY];
    uint8_t loop_dst_ns[MICROS_NET_LOOP_QUEUE_CAPACITY];
    uint8_t loop_rx_iface[MICROS_NET_LOOP_QUEUE_CAPACITY];
    uint8_t loop_head;
    uint8_t loop_count;
    bool loop_draining;
    uint8_t bridge_tx_depth;
    uint64_t stats_rx_frames;
    uint64_t stats_rx_bytes;
    uint64_t stats_tx_frames;
    uint64_t stats_tx_bytes;
    uint64_t stats_rx_drops;
    uint64_t stats_lo_rx_packets;
    uint64_t stats_lo_rx_bytes;
    uint64_t stats_lo_tx_packets;
    uint64_t stats_lo_tx_bytes;
};

void micros_net_init(
    struct micros_net_state *state,
    const uint8_t mac[6]
);

void micros_net_set_ipv4(
    struct micros_net_state *state,
    uint32_t ip_be,
    uint32_t netmask_be,
    uint32_t gateway_be,
    uint32_t dns_be
);

void micros_net_set_ipv6(
    struct micros_net_state *state,
    const uint8_t global_addr[16],
    uint8_t prefix_len,
    const uint8_t gateway[16]
);

void micros_net_dhcp_start(
    struct micros_net_state *state,
    const struct micros_net_io *io
);

void micros_net_rx_frame(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t *frame,
    size_t len
);

void micros_net_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
);

/* Returns ms until next TCP/ARP/DHCP timer deadline, or 0 if no timer armed. */
uint64_t micros_net_next_timeout_ms(
    const struct micros_net_state *state,
    uint64_t now_ms
);

bool micros_net_consume_readiness_dirty(struct micros_net_state *state);

/* Socket operations (return MICROS_VFS_RESULT_* codes) */
enum micros_vfs_result micros_net_socket_create_ns(
    struct micros_net_state *state,
    uint8_t net_ns,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol,
    bool is_root,
    uint32_t *handle_out
);

enum micros_vfs_result micros_net_socket_create(
    struct micros_net_state *state,
    uint16_t domain,
    uint16_t sock_type,
    uint8_t protocol,
    bool is_root,
    uint32_t *handle_out
);

enum micros_vfs_result micros_net_socket_close(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle
);

enum micros_vfs_result micros_net_socket_bind(
    struct micros_net_state *state,
    uint32_t handle,
    const struct micros_net_addr *addr
);

enum micros_vfs_result micros_net_socket_listen(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t backlog
);

enum micros_vfs_result micros_net_socket_accept(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t *new_handle_out,
    struct micros_net_addr *peer_out
);

enum micros_vfs_result micros_net_socket_connect(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    const struct micros_net_addr *addr,
    bool nonblock
);

enum micros_vfs_result micros_net_socket_send(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    const uint8_t *data,
    size_t len,
    uint32_t flags,
    const struct micros_net_addr *dest_or_null,
    size_t *sent_out
);

enum micros_vfs_result micros_net_socket_recv(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    uint8_t *data_out,
    size_t cap,
    uint32_t flags,
    size_t *got_out,
    struct micros_net_addr *src_out,
    uint32_t *out_flags
);

enum micros_vfs_result micros_net_socket_shutdown(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint32_t handle,
    uint32_t how
);

enum micros_vfs_result micros_net_socket_getsockname(
    const struct micros_net_state *state,
    uint32_t handle,
    struct micros_net_addr *out
);

enum micros_vfs_result micros_net_socket_getpeername(
    const struct micros_net_state *state,
    uint32_t handle,
    struct micros_net_addr *out
);

enum micros_vfs_result micros_net_socket_getsockopt(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t level,
    uint32_t optname,
    uint32_t opt_val_out[8],
    uint32_t *opt_len_out
);

enum micros_vfs_result micros_net_socket_setsockopt(
    struct micros_net_state *state,
    uint32_t handle,
    uint32_t level,
    uint32_t optname,
    const uint32_t opt_val[8],
    uint32_t opt_len
);

uint16_t micros_net_socket_poll_mask(
    const struct micros_net_state *state,
    uint32_t handle
);

void micros_net_fill_poll_snapshot(
    const struct micros_net_state *state,
    struct micros_net_poll_snapshot *out
);

void micros_net_fill_info_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_info_snapshot *out
);

void micros_net_fill_info_snapshot(
    const struct micros_net_state *state,
    struct micros_net_info_snapshot *out
);

void micros_net_fill_route_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_route_snapshot *out
);

void micros_net_fill_route_snapshot(
    const struct micros_net_state *state,
    struct micros_net_route_snapshot *out
);

void micros_net_fill_netns_snapshot(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_netns_snapshot *out
);

void micros_net_fill_nat_snapshot(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_nat_snapshot *out
);

void micros_net_fill_route6_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    struct micros_net_route6_snapshot *out
);

void micros_net_fill_bridge_snapshot(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_bridge_snapshot *out
);

void micros_net_fill_fw_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_fw_snapshot *out
);

void micros_net_fill_fw_snapshot(
    const struct micros_net_state *state,
    uint64_t now_ms,
    struct micros_net_fw_snapshot *out
);

void micros_net_fill_conntrack_snapshot_ns(
    const struct micros_net_state *state,
    uint8_t caller_ns,
    uint64_t now_ms,
    struct micros_net_conntrack_snapshot *out
);

void micros_net_fill_conntrack_snapshot(
    const struct micros_net_state *state,
    uint64_t now_ms,
    struct micros_net_conntrack_snapshot *out
);

void micros_net_fill_wg_snapshot(
    const struct micros_net_state *state,
    struct micros_net_wg_snapshot *out
);

enum micros_vfs_result micros_net_config(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req,
    uint32_t *val_out
);

#endif
