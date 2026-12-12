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
    MICROS_NET_MTU_DEFAULT = 1500,
    MICROS_NET_SERVICE_ID = 7,
    MICROS_NET_PROCESS_SLOT = 6,
    MICROS_NET_RESIDENT_PAGE_LIMIT = 96,
    MICROS_NET_SOCKET_CAPACITY = 24,
    MICROS_NET_POLL_CAPACITY = 24,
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
    MICROS_NET_ARP_SNAP_CAPACITY = 16,
};

#define MICROS_NET_ARP_FLAG_COMPLETE UINT16_C(0x0002)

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
    sizeof(struct micros_net_info_snapshot) == 1568,
    "micros_net_info_snapshot must stay compact and 8-byte aligned"
);

#endif
