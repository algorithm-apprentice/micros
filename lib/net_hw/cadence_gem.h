#ifndef MICROS_LIB_NET_HW_CADENCE_GEM_H
#define MICROS_LIB_NET_HW_CADENCE_GEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/net.h"

enum {
    CADENCE_GEM_PAGE_SIZE = 4096,
    CADENCE_GEM_RX_RING_SIZE = 16,
    CADENCE_GEM_TX_RING_SIZE = 8,
    CADENCE_GEM_BUF_SIZE = 2048,
    CADENCE_GEM_DMA_PAGE_COUNT = 9, /* 8 RX buf pages + 1 TX buf / desc page */

    /* Cadence GEM / MACB Register Offsets */
    GEM_REG_NWCTRL = 0x000,
    GEM_REG_NWCFG = 0x004,
    GEM_REG_NWSTATUS = 0x008,
    GEM_REG_DMACFG = 0x010,
    GEM_REG_TXSTATUS = 0x014,
    GEM_REG_RXQBASE = 0x018,
    GEM_REG_TXQBASE = 0x01c,
    GEM_REG_RXSTATUS = 0x020,
    GEM_REG_ISR = 0x024,
    GEM_REG_IER = 0x028,
    GEM_REG_IDR = 0x02c,
    GEM_REG_IMR = 0x030,
    GEM_REG_HASH_BOT = 0x080,
    GEM_REG_HASH_TOP = 0x084,
    GEM_REG_SAB1 = 0x088,
    GEM_REG_SAT1 = 0x08c,
    GEM_REG_DCFG6 = 0x294,
    GEM_REG_TXQBASE_HI = 0x4c8,
    GEM_REG_RXQBASE_HI = 0x4d4,

    /* NWCTRL bits */
    GEM_NWCTRL_RXEN = 1U << 2,
    GEM_NWCTRL_TXEN = 1U << 3,
    GEM_NWCTRL_CLRSTAT = 1U << 5,
    GEM_NWCTRL_STARTTX = 1U << 9,

    /* NWCFG bits */
    GEM_NWCFG_SPEED = 1U << 0,
    GEM_NWCFG_FD = 1U << 1,
    GEM_NWCFG_MULTI_HASH_EN = 1U << 6,
    GEM_NWCFG_MAXFS = 1U << 8,
    GEM_NWCFG_GIGE = 1U << 10,
    GEM_NWCFG_FCS_REMOVE = 1U << 17,
    GEM_NWCFG_CLK_DIV32 = 2U << 18,

    /* DMACFG bits */
    GEM_DMACFG_BLENGTH_16 = 16U,
    GEM_DMACFG_RX_PBUF_FULL = 3U << 8,
    GEM_DMACFG_TX_PBUF_FULL = 1U << 10,
    GEM_DMACFG_RX_BUF_2048 = (CADENCE_GEM_BUF_SIZE / 64U) << 16,
    GEM_DMACFG_ADDR64 = 1U << 30,

    /* DCFG6 bits */
    GEM_DCFG6_DAW64 = 1U << 23,

    /* TXSTATUS bits (Cadence GEM / FU540 offset 0x014) */
    GEM_TXSTATUS_AMBA_ERR = 1U << 4,
    GEM_TXSTATUS_TXCMPLT = 1U << 5,
    GEM_TXSTATUS_UNDERRUN = 1U << 6,
    GEM_TXSTATUS_HRESP = 1U << 8,
    GEM_TXSTATUS_CLEAR_ALL = 0x1ffU,

    /* RXSTATUS bits */
    GEM_RXSTATUS_BUFNOTAVAIL = 1U << 0,
    GEM_RXSTATUS_FRMRX = 1U << 1,
    GEM_RXSTATUS_RXOVR = 1U << 2,
    GEM_RXSTATUS_CLEAR_ALL = 0x0fU,

    /* Interrupt bits */
    GEM_INT_RXCMPLT = 1U << 1,
    GEM_INT_RXUSED = 1U << 2,
    GEM_INT_RXOVR = 1U << 10,

    /* RX descriptor word0 / word1 bits */
    GEM_RXDESC_OWN = 1U << 0,
    GEM_RXDESC_WRAP = 1U << 1,
    GEM_RXDESC_LEN_MASK = 0x1fffU,
    GEM_RXDESC_SOF = 1U << 14,
    GEM_RXDESC_EOF = 1U << 15,

    /* TX descriptor word1 bits */
    GEM_TXDESC_LEN_MASK = 0x3fffU,
    GEM_TXDESC_LAST = 1U << 15,
    GEM_TXDESC_WRAP = 1U << 30,
};

#define GEM_TXDESC_USED UINT32_C(0x80000000)

/*
 * 9 independent 4 KiB DMA pages (matching struct virtio_net_dma so servers/net/
 * overlays both in a union with zero extra resident pages):
 *   pages 0..7: rx_buf[16][2048] (2 buffers per page, none crosses a 4 KiB page)
 *   page 8:     tx_buf[2048] + 16-entry rx_desc + 8-entry tx_desc (up to 16 B each)
 */
struct cadence_gem_dma {
    _Alignas(16) uint8_t rx_buf[CADENCE_GEM_RX_RING_SIZE][CADENCE_GEM_BUF_SIZE];
    _Alignas(16) uint8_t tx_buf[CADENCE_GEM_BUF_SIZE];
    _Alignas(16) uint32_t rx_desc[CADENCE_GEM_RX_RING_SIZE * 4];
    _Alignas(16) uint32_t tx_desc[CADENCE_GEM_TX_RING_SIZE * 4];
    uint8_t page8_pad[
        CADENCE_GEM_PAGE_SIZE
        - CADENCE_GEM_BUF_SIZE
        - (CADENCE_GEM_RX_RING_SIZE * 4 * sizeof(uint32_t))
        - (CADENCE_GEM_TX_RING_SIZE * 4 * sizeof(uint32_t))
    ];
};

_Static_assert(
    sizeof(struct cadence_gem_dma) == CADENCE_GEM_DMA_PAGE_COUNT * CADENCE_GEM_PAGE_SIZE,
    "cadence_gem_dma must occupy exactly 9 DMA pages"
);
_Static_assert(
    offsetof(struct cadence_gem_dma, tx_buf) == 8U * CADENCE_GEM_PAGE_SIZE,
    "cadence_gem_dma tx_buf and descriptor rings must reside on page 8"
);

enum cadence_gem_rx_status {
    CADENCE_GEM_RX_OK = 0,
    CADENCE_GEM_RX_EMPTY = 1,
    CADENCE_GEM_RX_TOO_LARGE = 2,
    CADENCE_GEM_RX_ERROR = 3,
};

struct cadence_gem_ops {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    void (*fence)(void *context);
    uint64_t (*virt_to_phys)(void *context, const void *ptr);
};

struct cadence_gem_device {
    bool initialized;
    bool use_64bit_dma;
    uintptr_t mmio_base;
    uint32_t irq_source;
    uint32_t rx_index;
    uint32_t tx_index;
    struct cadence_gem_dma *dma;
    struct net_device_info info;
};

bool cadence_gem_init(
    struct cadence_gem_device *dev,
    struct cadence_gem_dma *dma,
    const struct cadence_gem_ops *ops,
    uintptr_t mmio_base,
    uint32_t irq_source,
    const uint8_t mac_opt[6],
    bool has_mac
);

bool cadence_gem_transmit(
    struct cadence_gem_device *dev,
    const struct cadence_gem_ops *ops,
    const uint8_t *frame,
    size_t len
);

enum cadence_gem_rx_status cadence_gem_receive(
    struct cadence_gem_device *dev,
    const struct cadence_gem_ops *ops,
    uint8_t *dst,
    size_t dst_cap,
    size_t *len_out
);

void cadence_gem_ack_irq(
    struct cadence_gem_device *dev,
    const struct cadence_gem_ops *ops
);

#endif
