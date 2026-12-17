#ifndef MICROS_NET_H
#define MICROS_NET_H

#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_NET_PROTOCOL_VERSION = 1,
    MICROS_NET_DEVICE_INFO_VERSION = 1,
    MICROS_NET_ETH_HEADER_SIZE = 14,
    MICROS_NET_ETH_FRAME_MIN = 14,
    MICROS_NET_ETH_FRAME_MAX = 1514,
    MICROS_NET_MTU_MIN = 576,
    MICROS_NET_MTU_DEFAULT = 1500,
    MICROS_NET_MTU_MAX = 1500,
    MICROS_NET_SERVICE_ID = 7,
    MICROS_NET_PROCESS_SLOT = 6,
    MICROS_NET_RESIDENT_PAGE_LIMIT = 160,
    MICROS_NET_SOCKET_CAPACITY = 32,
    MICROS_NET_POLL_CAPACITY = 32,
    MICROS_NET_ROUTE_CAPACITY = 32,
    MICROS_NET_ROUTE6_CAPACITY = 16,
    MICROS_NET_FW_RULE_CAPACITY = 48,
    MICROS_NET_CONNTRACK_CAPACITY = 48,
    MICROS_NET_WG_PEER_CAPACITY = 4,
    MICROS_NET_WG_ALLOWED_IPS_MAX = 4,
    MICROS_NET_WG_MTU_DEFAULT = 1420,
    MICROS_NET_WG_MTU_MAX = 1420,
    MICROS_NET_NS_MAX = 4,
    MICROS_NET_VETH_PAIR_CAPACITY = 4,
    MICROS_NET_VETH_EP_CAPACITY = 8,
    MICROS_NET_BRIDGE_CAPACITY = 2,
    MICROS_NET_BRIDGE_FDB_CAPACITY = 32,
    MICROS_NET_BRIDGE_NONE = 255,
    MICROS_NET_IFNAME_MAX = 15,
    MICROS_NET_DNAT_RULE_CAPACITY = 16,
    MICROS_NET_NAT_ENTRY_CAPACITY = 48,
};

/* Kernel NET_CONTROL syscall (operation 26) commands */
enum micros_net_control_command {
    MICROS_NET_CONTROL_IDENTIFY = 1,
    MICROS_NET_CONTROL_TX = 2,
    MICROS_NET_CONTROL_RX = 3,
    MICROS_NET_CONTROL_IRQ_INFO = 4,
    MICROS_NET_CONTROL_LINK_STATUS = 5,
    MICROS_NET_CONTROL_CLOCK_MS = 6,
};

#define MICROS_NET_INFO_FLAG_LINK_UP UINT32_C(0x00000001)
#define MICROS_NET_INFO_FLAG_HAS_MAC UINT32_C(0x00000002)

struct micros_net_device_info {
    uint32_t version;
    uint32_t flags;
    uint32_t mtu;
    uint32_t irq_source;
    uint8_t mac[6];
    uint8_t reserved0[2];
    uint64_t reserved1;
};

_Static_assert(
    sizeof(struct micros_net_device_info) == 32,
    "micros_net_device_info must be exactly 32 bytes"
);

/* User-space VFS <-> NET IPC protocol (0x000c0001..0x000c0010) */
#define MICROS_NET_MESSAGE_SOCKET UINT32_C(0x000c0001)
#define MICROS_NET_MESSAGE_CLOSE UINT32_C(0x000c0002)
#define MICROS_NET_MESSAGE_POLL_MASKS UINT32_C(0x000c0003)
#define MICROS_NET_MESSAGE_INFO UINT32_C(0x000c0004)
#define MICROS_NET_MESSAGE_CONFIG UINT32_C(0x000c0005)
#define MICROS_NET_MESSAGE_RESULT UINT32_C(0x000c0006)

/* Notification bit sent from NET -> VFS when socket readiness changes */
#define MICROS_VFS_NET_EVENT_READY UINT64_C(0x00000001)

/* Socket subcommands carried in MICROS_NET_MESSAGE_SOCKET payload[4..7] */
enum micros_net_socket_cmd {
    MICROS_NET_SOCK_CREATE = 1,
    MICROS_NET_SOCK_BIND = 2,
    MICROS_NET_SOCK_LISTEN = 3,
    MICROS_NET_SOCK_ACCEPT = 4,
    MICROS_NET_SOCK_CONNECT = 5,
    MICROS_NET_SOCK_SEND = 6,
    MICROS_NET_SOCK_RECV = 7,
    MICROS_NET_SOCK_SHUTDOWN = 8,
    MICROS_NET_SOCK_GETSOCKNAME = 9,
    MICROS_NET_SOCK_GETPEERNAME = 10,
    MICROS_NET_SOCK_GETSOCKOPT = 11,
    MICROS_NET_SOCK_SETSOCKOPT = 12,
};

/* Readiness bitmask returned per socket in POLL_MASKS */
#define MICROS_NET_POLL_IN UINT16_C(0x0001)
#define MICROS_NET_POLL_OUT UINT16_C(0x0002)
#define MICROS_NET_POLL_ERR UINT16_C(0x0004)
#define MICROS_NET_POLL_HUP UINT16_C(0x0008)
#define MICROS_NET_POLL_RDHUP UINT16_C(0x0010)

struct micros_net_poll_snapshot {
    uint32_t version;
    uint32_t count;
    uint32_t handles[MICROS_NET_POLL_CAPACITY];
    uint16_t events[MICROS_NET_POLL_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_poll_snapshot) <= 256,
    "micros_net_poll_snapshot must stay compact"
);

enum micros_net_tcp_state {
    MICROS_TCP_CLOSED = 0,
    MICROS_TCP_LISTEN = 1,
    MICROS_TCP_SYN_SENT = 2,
    MICROS_TCP_SYN_RCVD = 3,
    MICROS_TCP_ESTABLISHED = 4,
    MICROS_TCP_FIN_WAIT_1 = 5,
    MICROS_TCP_FIN_WAIT_2 = 6,
    MICROS_TCP_CLOSE_WAIT = 7,
    MICROS_TCP_CLOSING = 8,
    MICROS_TCP_LAST_ACK = 9,
    MICROS_TCP_TIME_WAIT = 10,
};

#define MICROS_NET_SNAP_FLAG_LINK_UP UINT32_C(0x00000001)
#define MICROS_NET_SNAP_FLAG_DHCP_BOUND UINT32_C(0x00000002)

#define MICROS_NET_SOCK_INFO_BOUND UINT32_C(0x00000001)
#define MICROS_NET_SOCK_INFO_LISTENING UINT32_C(0x00000002)
#define MICROS_NET_SOCK_INFO_CONNECTED UINT32_C(0x00000004)
#define MICROS_NET_SOCK_INFO_ORPHAN UINT32_C(0x00000008)

enum {
    MICROS_NET_ARP_SNAP_CAPACITY = 32,
};

#define MICROS_NET_ARP_FLAG_COMPLETE UINT16_C(0x0002)
#define MICROS_NET_ARP_FLAG_PERM UINT16_C(0x0004)

struct micros_net_arp_info {
    uint32_t ipv4_be;
    uint8_t mac[6];
    uint16_t flags;
    uint32_t reserved;
};

_Static_assert(
    sizeof(struct micros_net_arp_info) == 16,
    "micros_net_arp_info must be exactly 16 bytes"
);

struct micros_net_socket_info {
    uint8_t domain;
    uint8_t sock_type;
    uint8_t protocol;
    uint8_t tcp_state;
    uint16_t local_port;
    uint16_t peer_port;
    uint8_t local_ip[16];
    uint8_t peer_ip[16];
    uint16_t rx_queue;
    uint16_t tx_queue;
    uint32_t flags;
};

_Static_assert(
    sizeof(struct micros_net_socket_info) == 48,
    "micros_net_socket_info must be 48 bytes"
);

struct micros_net_info_snapshot {
    uint32_t version;
    uint32_t flags;
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint32_t gateway_v4_be;
    uint32_t dns_v4_be;
    uint8_t mac[6];
    uint8_t ipv6_prefix_len;
    uint8_t socket_count;
    uint8_t arp_count;
    uint8_t reserved0[3];
    uint8_t ipv6_ll[16];
    uint8_t ipv6_global[16];
    uint8_t gateway_v6[16];
    uint64_t rx_packets;
    uint64_t rx_bytes;
    uint64_t rx_drops;
    uint64_t tx_packets;
    uint64_t tx_bytes;
    uint64_t lo_rx_packets;
    uint64_t lo_rx_bytes;
    uint64_t lo_tx_packets;
    uint64_t lo_tx_bytes;
    struct micros_net_socket_info sockets[MICROS_NET_SOCKET_CAPACITY];
    struct micros_net_arp_info arp[MICROS_NET_ARP_SNAP_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_info_snapshot) == 2208,
    "micros_net_info_snapshot must stay compact and 8-byte aligned"
);

/* Subkinds carried in MICROS_NET_MESSAGE_INFO payload[12..15] */
enum micros_net_info_subkind {
    MICROS_NET_INFO_SUBKIND_MAIN = 0,
    MICROS_NET_INFO_SUBKIND_ROUTES = 1,
    MICROS_NET_INFO_SUBKIND_FW = 2,
    MICROS_NET_INFO_SUBKIND_CONNTRACK = 3,
    MICROS_NET_INFO_SUBKIND_WG = 4,
    MICROS_NET_INFO_SUBKIND_NETNS = 5,
    MICROS_NET_INFO_SUBKIND_NAT = 6,
    MICROS_NET_INFO_SUBKIND_BRIDGE = 7,
    MICROS_NET_INFO_SUBKIND_ROUTES6 = 8,
};

/* Logical interface IDs */
enum micros_net_iface_id {
    MICROS_NET_IFACE_ANY = 0,
    MICROS_NET_IFACE_ETH0 = 1,
    MICROS_NET_IFACE_LO = 2,
    MICROS_NET_IFACE_WG0 = 3,
    MICROS_NET_IFACE_VETH_BASE = 16,
    MICROS_NET_IFACE_BRIDGE_BASE = 24,
};

#define MICROS_NET_IFACE_IS_VETH(id) \
    ((id) >= MICROS_NET_IFACE_VETH_BASE \
     && (id) < (MICROS_NET_IFACE_VETH_BASE + MICROS_NET_VETH_EP_CAPACITY))
#define MICROS_NET_IFACE_VETH_SLOT(id) \
    ((uint8_t)((id) - MICROS_NET_IFACE_VETH_BASE))
#define MICROS_NET_IFACE_IS_BRIDGE(id) \
    ((id) >= MICROS_NET_IFACE_BRIDGE_BASE \
     && (id) < (MICROS_NET_IFACE_BRIDGE_BASE + MICROS_NET_BRIDGE_CAPACITY))
#define MICROS_NET_IFACE_BRIDGE_SLOT(id) \
    ((uint8_t)((id) - MICROS_NET_IFACE_BRIDGE_BASE))

/* IPv4 route flags (match /proc/net/route conventions) */
#define MICROS_NET_RTF_UP UINT8_C(0x01)
#define MICROS_NET_RTF_GATEWAY UINT8_C(0x02)
#define MICROS_NET_RTF_HOST UINT8_C(0x04)
#define MICROS_NET_RTF_SYSTEM UINT8_C(0x08)

struct micros_net_route_info {
    uint32_t dest_be;
    uint32_t mask_be;
    uint32_t gateway_be;
    uint32_t use_count;
    uint16_t metric;
    uint16_t mtu;
    uint8_t flags;
    uint8_t iface;
    uint8_t prefix_len;
    uint8_t reserved;
};

_Static_assert(
    sizeof(struct micros_net_route_info) == 24,
    "micros_net_route_info must be 24 bytes"
);

struct micros_net_route_snapshot {
    uint32_t version;
    uint32_t count;
    uint32_t reserved[2];
    struct micros_net_route_info routes[MICROS_NET_ROUTE_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_route_snapshot) == 784,
    "micros_net_route_snapshot must be 784 bytes"
);

/* Stateful firewall enums and rule/conntrack snapshots */
enum micros_net_fw_dir {
    MICROS_NET_FW_DIR_IN = 1,
    MICROS_NET_FW_DIR_OUT = 2,
};

enum micros_net_fw_action {
    MICROS_NET_FW_ACT_ALLOW = 1,
    MICROS_NET_FW_ACT_DROP = 2,
    MICROS_NET_FW_ACT_REJECT = 3,
};

enum micros_net_fw_family {
    MICROS_NET_FW_AF_ANY = 0,
    MICROS_NET_FW_AF_IPV4 = 4,
    MICROS_NET_FW_AF_IPV6 = 6,
};

enum micros_net_ct_state {
    MICROS_NET_CT_FREE = 0,
    MICROS_NET_CT_NEW = 1,
    MICROS_NET_CT_ESTABLISHED = 2,
    MICROS_NET_CT_CLOSING = 3,
};

#define MICROS_NET_FW_RULE_NOSTATE UINT8_C(0x01)
#define MICROS_NET_FW_RULE_TCP_SYN UINT8_C(0x02)

struct micros_net_fw_rule_info {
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
    uint32_t reserved;
    uint8_t src_ip[16];
    uint8_t dst_ip[16];
    uint64_t packets;
    uint64_t bytes;
};

_Static_assert(
    sizeof(struct micros_net_fw_rule_info) == 72,
    "micros_net_fw_rule_info must be 72 bytes"
);

struct micros_net_fw_snapshot {
    uint32_t version;
    uint8_t enabled;
    uint8_t in_policy;
    uint8_t out_policy;
    uint8_t skip_lo;
    uint16_t rule_count;
    uint16_t conntrack_count;
    uint32_t reserved0;
    uint64_t default_in_packets;
    uint64_t default_in_bytes;
    uint64_t default_out_packets;
    uint64_t default_out_bytes;
    uint64_t reject_sent;
    uint64_t reserved1;
    struct micros_net_fw_rule_info rules[MICROS_NET_FW_RULE_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_fw_snapshot) == 3520,
    "micros_net_fw_snapshot must be 3520 bytes"
);

struct micros_net_conntrack_info {
    uint32_t id;
    uint8_t family;
    uint8_t proto;
    uint8_t ct_state;
    uint8_t iface;
    uint16_t orig_port;
    uint16_t reply_port;
    uint32_t ttl_ms;
    uint8_t orig_ip[16];
    uint8_t reply_ip[16];
    uint64_t packets;
    uint64_t bytes;
};

_Static_assert(
    sizeof(struct micros_net_conntrack_info) == 64,
    "micros_net_conntrack_info must be 64 bytes"
);

struct micros_net_conntrack_snapshot {
    uint32_t version;
    uint32_t count;
    uint64_t reserved;
    struct micros_net_conntrack_info entries[MICROS_NET_CONNTRACK_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_conntrack_snapshot) == 3088,
    "micros_net_conntrack_snapshot must be 3088 bytes"
);

/* WireGuard (wg0) public snapshot (private keys and PSKs are write-only and never exported) */
#define MICROS_NET_WG_SNAP_LINK_UP     UINT32_C(0x00000001)
#define MICROS_NET_WG_SNAP_HAS_PRIVKEY UINT32_C(0x00000002)

struct micros_net_wg_allowed_ip_info {
    uint8_t family;
    uint8_t prefix_len;
    uint8_t reserved[2];
    uint8_t ip[16];
};

_Static_assert(
    sizeof(struct micros_net_wg_allowed_ip_info) == 20,
    "micros_net_wg_allowed_ip_info must be 20 bytes"
);

struct micros_net_wg_peer_info {
    uint8_t public_key[32];
    uint8_t endpoint_ip[16];
    uint16_t endpoint_port;
    uint8_t endpoint_family;
    uint8_t has_psk;
    uint8_t has_session;
    uint8_t allowed_count;
    uint16_t keepalive_sec;
    uint64_t latest_handshake_ms;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint64_t rx_packets;
    uint64_t tx_packets;
    struct micros_net_wg_allowed_ip_info allowed[MICROS_NET_WG_ALLOWED_IPS_MAX];
};

_Static_assert(
    sizeof(struct micros_net_wg_peer_info) == 176,
    "micros_net_wg_peer_info must be 176 bytes"
);

struct micros_net_wg_snapshot {
    uint32_t version;
    uint32_t flags;
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint16_t listen_port;
    uint8_t ipv6_prefix_len;
    uint8_t peer_count;
    uint8_t public_key[32];
    uint8_t ipv6[16];
    uint64_t rx_packets;
    uint64_t rx_bytes;
    uint64_t tx_packets;
    uint64_t tx_bytes;
    uint64_t rx_drops;
    uint64_t handshakes_ok;
    uint64_t replay_drops;
    uint64_t ckr_drops;
    struct micros_net_wg_peer_info peers[MICROS_NET_WG_PEER_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_wg_snapshot) == 840,
    "micros_net_wg_snapshot must be 840 bytes"
);

/* MICROS_NET_MESSAGE_CONFIG commands */
enum micros_net_config_cmd {
    MICROS_NET_CFG_IFACE_SET = 1,
    MICROS_NET_CFG_ROUTE_ADD = 2,
    MICROS_NET_CFG_ROUTE_DEL = 3,
    MICROS_NET_CFG_ARP_SET = 4,
    MICROS_NET_CFG_ARP_DEL = 5,
    MICROS_NET_CFG_ARP_FLUSH = 6,
    MICROS_NET_CFG_FW_SET_STATE = 7,
    MICROS_NET_CFG_FW_RULE_ADD = 8,
    MICROS_NET_CFG_FW_RULE_DEL = 9,
    MICROS_NET_CFG_FW_FLUSH = 10,
    MICROS_NET_CFG_FW_ZERO = 11,
    MICROS_NET_CFG_CT_FLUSH = 12,
    MICROS_NET_CFG_WG_SET_IFACE = 13,
    MICROS_NET_CFG_WG_SET_PEER = 14,
    MICROS_NET_CFG_WG_SET_PEER_PSK = 15,
    MICROS_NET_CFG_WG_ADD_ALLOWED_IP = 16,
    MICROS_NET_CFG_WG_DEL_PEER = 17,
    MICROS_NET_CFG_WG_FLUSH = 18,
    MICROS_NET_CFG_NETNS_CREATE = 19,
    MICROS_NET_CFG_NETNS_DESTROY = 20,
    MICROS_NET_CFG_VETH_ADD = 21,
    MICROS_NET_CFG_VETH_DEL = 22,
    MICROS_NET_CFG_VETH_SET = 23,
    MICROS_NET_CFG_NAT_SET = 24,
    MICROS_NET_CFG_NAT_DNAT_ADD = 25,
    MICROS_NET_CFG_NAT_DNAT_DEL = 26,
    MICROS_NET_CFG_NAT_FLUSH = 27,
    MICROS_NET_CFG_INJECT_FAULT = 28,
    MICROS_NET_CFG_BRIDGE_ADD = 29,
    MICROS_NET_CFG_BRIDGE_DEL = 30,
    MICROS_NET_CFG_BRIDGE_SET = 31,
    MICROS_NET_CFG_ROUTE6_ADD = 32,
    MICROS_NET_CFG_ROUTE6_DEL = 33,
};

/* Flags for MICROS_NET_CFG_VETH_SET and MICROS_NET_CFG_BRIDGE_SET */
#define MICROS_NET_VETH_SET_LINK_UP    UINT32_C(0x00000001)
#define MICROS_NET_VETH_SET_IPV4       UINT32_C(0x00000002)
#define MICROS_NET_VETH_SET_IPV6       UINT32_C(0x00000004)
#define MICROS_NET_VETH_SET_MTU        UINT32_C(0x00000008)
#define MICROS_NET_VETH_SET_NETNS      UINT32_C(0x00000010)
#define MICROS_NET_VETH_DEL_IPV4       UINT32_C(0x00000020)
#define MICROS_NET_VETH_DEL_IPV6       UINT32_C(0x00000040)
#define MICROS_NET_VETH_SET_MASTER     UINT32_C(0x00000080)
#define MICROS_NET_VETH_DEL_MASTER     UINT32_C(0x00000100)

/* Flags for MICROS_NET_CFG_NAT_SET */
#define MICROS_NET_NAT_SET_FORWARD  UINT32_C(0x00000001)
#define MICROS_NET_NAT_SET_MASQ     UINT32_C(0x00000002)
#define MICROS_NET_NAT_SET_FORWARD6 UINT32_C(0x00000004)

/* Flags for MICROS_NET_CFG_NAT_FLUSH */
#define MICROS_NET_NAT_FLUSH_RULES   UINT32_C(0x00000001)
#define MICROS_NET_NAT_FLUSH_ENTRIES UINT32_C(0x00000002)

/* Network namespaces & veth snapshot (MICROS_NET_INFO_SUBKIND_NETNS) */
struct micros_net_ns_info {
    uint8_t id;
    uint8_t in_use;
    uint8_t iface_count;
    uint8_t socket_count;
    uint8_t route_count;
    uint8_t reserved[3];
    uint64_t lo_rx_packets;
    uint64_t lo_tx_packets;
};

_Static_assert(
    sizeof(struct micros_net_ns_info) == 24,
    "micros_net_ns_info must be 24 bytes"
);

struct micros_net_veth_info {
    uint8_t slot;
    uint8_t peer_slot;
    uint8_t net_ns;
    uint8_t peer_net_ns;
    uint8_t link_up;
    uint8_t peer_link_up;
    uint8_t ipv4_prefix_len;
    uint8_t ipv6_prefix_len;
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint8_t mac[6];
    uint8_t master_bridge;
    uint8_t reserved;
    uint8_t ipv6[16];
    uint8_t ipv6_ll[16];
    char name[16];
    char peer_name[16];
    uint64_t rx_packets;
    uint64_t rx_bytes;
    uint64_t rx_drops;
    uint64_t tx_packets;
    uint64_t tx_bytes;
};

_Static_assert(
    sizeof(struct micros_net_veth_info) == 136,
    "micros_net_veth_info must be 136 bytes"
);

struct micros_net_netns_snapshot {
    uint32_t version;
    uint8_t caller_net_ns;
    uint8_t ns_count;
    uint8_t veth_count;
    uint8_t reserved0;
    struct micros_net_ns_info namespaces[MICROS_NET_NS_MAX];
    struct micros_net_veth_info veths[MICROS_NET_VETH_EP_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_netns_snapshot) == 1192,
    "micros_net_netns_snapshot must be 1192 bytes"
);

/* Stateful NAT snapshot (MICROS_NET_INFO_SUBKIND_NAT) */
struct micros_net_dnat_rule_info {
    uint32_t id;
    uint8_t proto;
    uint8_t reserved0;
    uint16_t ext_port;
    uint32_t dst_ip_be;
    uint16_t dst_port;
    uint16_t reserved1;
    uint64_t packets;
    uint64_t bytes;
};

_Static_assert(
    sizeof(struct micros_net_dnat_rule_info) == 32,
    "micros_net_dnat_rule_info must be 32 bytes"
);

struct micros_net_nat_entry_info {
    uint32_t id;
    uint8_t is_dnat;
    uint8_t proto;
    uint8_t inner_ns;
    uint8_t closing;
    uint32_t orig_src_be;
    uint32_t orig_dst_be;
    uint32_t nat_ip_be;
    uint16_t orig_sport;
    uint16_t orig_dport;
    uint16_t nat_port;
    uint16_t reserved0;
    uint32_t ttl_ms;
    uint32_t reserved1;
    uint64_t packets;
    uint64_t bytes;
};

_Static_assert(
    sizeof(struct micros_net_nat_entry_info) == 56,
    "micros_net_nat_entry_info must be 56 bytes"
);

struct micros_net_nat_snapshot {
    uint32_t version;
    uint8_t ip_forward;
    uint8_t masquerade;
    uint8_t dnat_rule_count;
    uint8_t entry_count;
    uint8_t ipv6_forward;
    uint8_t reserved0[7];
    uint64_t fwd_packets;
    uint64_t fwd_bytes;
    uint64_t fwd_drops;
    uint64_t v6_fwd_packets;
    uint64_t v6_fwd_bytes;
    uint64_t v6_fwd_drops;
    uint64_t snat_packets;
    uint64_t dnat_packets;
    uint64_t nat_drops;
    struct micros_net_dnat_rule_info dnat_rules[MICROS_NET_DNAT_RULE_CAPACITY];
    struct micros_net_nat_entry_info entries[MICROS_NET_NAT_ENTRY_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_nat_snapshot) == 3288,
    "micros_net_nat_snapshot must be 3288 bytes"
);

/* L2 virtual bridge snapshot (MICROS_NET_INFO_SUBKIND_BRIDGE, ADR-0255) */
struct micros_net_bridge_fdb_info {
    uint8_t mac[6];
    uint8_t port_slot;
    uint8_t reserved;
    uint32_t age_ms;
    uint32_t reserved1;
};

_Static_assert(
    sizeof(struct micros_net_bridge_fdb_info) == 16,
    "micros_net_bridge_fdb_info must be 16 bytes"
);

struct micros_net_bridge_info {
    uint8_t slot;
    uint8_t net_ns;
    uint8_t link_up;
    uint8_t ipv4_prefix_len;
    uint8_t ipv6_prefix_len;
    uint8_t port_count;
    uint8_t fdb_count;
    uint8_t reserved0;
    uint32_t mtu;
    uint32_t ipv4_be;
    uint32_t netmask_be;
    uint32_t port_mask;
    uint8_t mac[6];
    uint8_t reserved1[2];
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
    struct micros_net_bridge_fdb_info fdb[MICROS_NET_BRIDGE_FDB_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_bridge_info) == 648,
    "micros_net_bridge_info must be 648 bytes"
);

struct micros_net_bridge_snapshot {
    uint32_t version;
    uint8_t caller_net_ns;
    uint8_t bridge_count;
    uint8_t reserved0[2];
    struct micros_net_bridge_info bridges[MICROS_NET_BRIDGE_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_bridge_snapshot) == 1304,
    "micros_net_bridge_snapshot must be 1304 bytes"
);

/* Per-namespace IPv6 route snapshot (MICROS_NET_INFO_SUBKIND_ROUTES6, ADR-0255) */
struct micros_net_route6_info {
    uint8_t dest[16];
    uint8_t gateway[16];
    uint32_t use_count;
    uint16_t metric;
    uint16_t mtu;
    uint8_t flags;
    uint8_t iface;
    uint8_t prefix_len;
    uint8_t reserved[5];
};

_Static_assert(
    sizeof(struct micros_net_route6_info) == 48,
    "micros_net_route6_info must be 48 bytes"
);

struct micros_net_route6_snapshot {
    uint32_t version;
    uint32_t count;
    uint32_t reserved[2];
    struct micros_net_route6_info routes[MICROS_NET_ROUTE6_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_net_route6_snapshot) == 784,
    "micros_net_route6_snapshot must be 784 bytes"
);

/* Flags for MICROS_NET_CFG_WG_SET_IFACE */
#define MICROS_NET_WG_IFACE_SET_PRIVKEY UINT32_C(0x00000001)
#define MICROS_NET_WG_IFACE_SET_PORT    UINT32_C(0x00000002)
#define MICROS_NET_WG_IFACE_SET_ENTROPY UINT32_C(0x00000004)
#define MICROS_NET_WG_IFACE_SET_IPV6    UINT32_C(0x00000008)

/* Flags for MICROS_NET_CFG_WG_SET_PEER */
#define MICROS_NET_WG_PEER_SET_ENDPOINT    UINT32_C(0x00000001)
#define MICROS_NET_WG_PEER_SET_KEEPALIVE   UINT32_C(0x00000002)
#define MICROS_NET_WG_PEER_REPLACE_ALLOWED UINT32_C(0x00000004)
#define MICROS_NET_WG_PEER_INITIATE        UINT32_C(0x00000008)

/* Flags for MICROS_NET_CFG_IFACE_SET */
#define MICROS_NET_IFACE_SET_LINK_UP UINT32_C(0x00000001)
#define MICROS_NET_IFACE_SET_IPV4 UINT32_C(0x00000002)
#define MICROS_NET_IFACE_SET_NETMASK UINT32_C(0x00000004)
#define MICROS_NET_IFACE_SET_MTU UINT32_C(0x00000008)
#define MICROS_NET_IFACE_SET_DNS UINT32_C(0x00000010)

/* Flags for MICROS_NET_CFG_ROUTE_DEL */
#define MICROS_NET_ROUTE_DEL_MATCH_GW UINT32_C(0x00000001)

/* Flags for MICROS_NET_CFG_ARP_FLUSH */
#define MICROS_NET_ARP_FLUSH_ALL UINT32_C(0x00000001)

/* Flags for MICROS_NET_CFG_FW_SET_STATE */
#define MICROS_NET_FW_SET_ENABLED UINT32_C(0x00000001)
#define MICROS_NET_FW_SET_IN_POLICY UINT32_C(0x00000002)
#define MICROS_NET_FW_SET_OUT_POLICY UINT32_C(0x00000004)
#define MICROS_NET_FW_SET_SKIP_LO UINT32_C(0x00000008)

struct micros_net_config_req {
    uint32_t version;
    uint32_t cmd;
    uint32_t flags;
    uint32_t id_or_pos;
    uint32_t ipv4_a;
    uint32_t ipv4_b;
    uint32_t ipv4_c;
    uint32_t mtu;
    uint8_t u8_a;
    uint8_t u8_b;
    uint8_t u8_c;
    uint8_t u8_d;
    uint8_t u8_e;
    uint8_t u8_f;
    uint8_t u8_g;
    uint8_t u8_h;
    uint16_t u16_a;
    uint16_t u16_b;
    uint16_t u16_c;
    uint16_t u16_d;
    uint8_t ip_a[16];
    uint8_t ip_b[16];
    uint8_t key_a[32];
    uint8_t caller_net_ns;
    char ifname[MICROS_NET_IFNAME_MAX];
};

_Static_assert(
    sizeof(struct micros_net_config_req) == 128,
    "micros_net_config_req must be exactly 128 bytes"
);

#endif
