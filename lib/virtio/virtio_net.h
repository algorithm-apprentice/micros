#ifndef MICROS_LIB_VIRTIO_VIRTIO_NET_H
#define MICROS_LIB_VIRTIO_VIRTIO_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fdt.h"
#include "micros/net.h"
#include "micros/virtio_mmio.h"

enum {
    MICROS_VIRTIO_NET_RX_QUEUE_INDEX = 0,
    MICROS_VIRTIO_NET_TX_QUEUE_INDEX = 1,
    MICROS_VIRTIO_NET_RX_QUEUE_SIZE = 16,
    MICROS_VIRTIO_NET_TX_QUEUE_SIZE = 8,
    MICROS_VIRTIO_NET_BUF_SIZE = 2048,
    MICROS_VIRTIO_NET_HDR_SIZE = 12,
    MICROS_VIRTIO_NET_POLL_LIMIT = 10000000,
    MICROS_VIRTIO_NET_RESET_POLL_LIMIT = 100000,
    MICROS_VIRTIO_NET_CONFIG_RETRIES = 16,
};

#define MICROS_VIRTIO_NET_F_MAC UINT32_C(1u << 5)
#define MICROS_VIRTIO_NET_F_STATUS UINT32_C(1u << 16)
#define MICROS_VIRTIO_NET_S_LINK_UP UINT16_C(0x0001)

struct micros_virtio_net_hdr {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
    uint16_t num_buffers;
};

_Static_assert(
    sizeof(struct micros_virtio_net_hdr) == MICROS_VIRTIO_NET_HDR_SIZE,
    "virtio_net_hdr v1 must be 12 bytes"
);

struct micros_virtio_net_rx_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[MICROS_VIRTIO_NET_RX_QUEUE_SIZE];
    uint16_t used_event;
};

struct micros_virtio_net_rx_used {
    uint16_t flags;
    uint16_t idx;
    struct micros_virtq_used_elem ring[MICROS_VIRTIO_NET_RX_QUEUE_SIZE];
    uint16_t avail_event;
};

struct micros_virtio_net_tx_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[MICROS_VIRTIO_NET_TX_QUEUE_SIZE];
    uint16_t used_event;
};

struct micros_virtio_net_tx_used {
    uint16_t flags;
    uint16_t idx;
    struct micros_virtq_used_elem ring[MICROS_VIRTIO_NET_TX_QUEUE_SIZE];
    uint16_t avail_event;
};

/*
 * Nine independent 4 KiB DMA pages so user-space pinned pages never need
 * physical contiguity across page boundaries (ADR-0265). Callers must place
 * the struct at a 4 KiB-aligned virtual address:
 *   pages 0..7: rx_buf[16][2048] (2 buffers per 4 KiB page, none crosses a page)
 *   page 8:     tx_buf[2048] + rx/tx desc/avail/used rings
 */
struct micros_virtio_net_ctrl_layout {
    _Alignas(16) uint8_t tx_buf[MICROS_VIRTIO_NET_BUF_SIZE];
    _Alignas(16) struct micros_virtq_desc rx_desc[MICROS_VIRTIO_NET_RX_QUEUE_SIZE];
    _Alignas(2) struct micros_virtio_net_rx_avail rx_avail;
    _Alignas(4) struct micros_virtio_net_rx_used rx_used;
    _Alignas(16) struct micros_virtq_desc tx_desc[MICROS_VIRTIO_NET_TX_QUEUE_SIZE];
    _Alignas(2) struct micros_virtio_net_tx_avail tx_avail;
    _Alignas(4) struct micros_virtio_net_tx_used tx_used;
};

struct micros_virtio_net_dma {
    _Alignas(16) uint8_t rx_buf[MICROS_VIRTIO_NET_RX_QUEUE_SIZE][MICROS_VIRTIO_NET_BUF_SIZE];
    _Alignas(16) uint8_t tx_buf[MICROS_VIRTIO_NET_BUF_SIZE];
    _Alignas(16) struct micros_virtq_desc rx_desc[MICROS_VIRTIO_NET_RX_QUEUE_SIZE];
    _Alignas(2) struct micros_virtio_net_rx_avail rx_avail;
    _Alignas(4) struct micros_virtio_net_rx_used rx_used;
    _Alignas(16) struct micros_virtq_desc tx_desc[MICROS_VIRTIO_NET_TX_QUEUE_SIZE];
    _Alignas(2) struct micros_virtio_net_tx_avail tx_avail;
    _Alignas(4) struct micros_virtio_net_tx_used tx_used;
    uint8_t page8_pad[4096U - sizeof(struct micros_virtio_net_ctrl_layout)];
};

_Static_assert(
    sizeof(struct micros_virtio_net_dma) == 9U * 4096U,
    "micros_virtio_net_dma must occupy exactly 9 DMA pages"
);
_Static_assert(
    offsetof(struct micros_virtio_net_dma, tx_buf) == 8U * 4096U,
    "micros_virtio_net_dma tx_buf and queues must reside on page 8"
);

enum micros_virtio_net_rx_status {
    MICROS_VIRTIO_NET_RX_OK = 0,
    MICROS_VIRTIO_NET_RX_EMPTY = 1,
    MICROS_VIRTIO_NET_RX_TOO_LARGE = 2,
    MICROS_VIRTIO_NET_RX_ERROR = 3,
};

struct micros_virtio_net_device {
    bool initialized;
    bool has_status;
    uint32_t slot_index;
    uintptr_t mmio_base;
    struct micros_net_device_info info;
    uint16_t rx_avail_idx;
    uint16_t rx_last_used_idx;
    uint16_t tx_avail_idx;
    uint16_t tx_last_used_idx;
    struct micros_virtio_net_dma *dma;
};

void micros_virtio_net_reset(struct micros_virtio_net_device *device);

bool micros_virtio_net_init_mapped(
    struct micros_virtio_net_device *device,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t slot_index,
    uint32_t irq_source
);

bool micros_virtio_net_probe_and_init(
    struct micros_virtio_net_device *device,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mmio_base,
    size_t slot_stride,
    size_t slot_count
);

bool micros_virtio_net_probe_and_init_slots(
    struct micros_virtio_net_device *device,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count
);

bool micros_virtio_net_transmit(
    struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops,
    const uint8_t *frame,
    size_t length
);

enum micros_virtio_net_rx_status micros_virtio_net_receive(
    struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint8_t *frame_out,
    size_t capacity,
    size_t *length_out
);

uint32_t micros_virtio_net_read_link_flags(
    const struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops
);

#endif
