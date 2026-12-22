#ifndef NET_HW_E1000_H
#define NET_HW_E1000_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/net.h"

/*
 * Pure user-space Intel 82540EM (e1000) PCIe Gigabit Ethernet driver (ADR-0271).
 * Freestanding C17 with zero implicit memory libcalls.
 */
enum {
    E1000_PAGE_SIZE = 4096,
    E1000_RX_RING_SIZE = 16,
    E1000_TX_RING_SIZE = 8,
    E1000_BUF_SIZE = 2048,
    E1000_DMA_PAGE_COUNT = 9, /* 1 desc + TX bounce page + 8 RX buffer pages */

    E1000_MIN_BAR_SIZE = 0x6000U,
    E1000_VENDOR_INTEL = 0x8086U,

    /* Register offsets (BAR0 MMIO, 128 KiB) */
    E1000_REG_CTRL = 0x0000,
    E1000_REG_STATUS = 0x0008,
    E1000_REG_EERD = 0x0014,
    E1000_REG_ICR = 0x00c0,
    E1000_REG_IMS = 0x00d0,
    E1000_REG_IMC = 0x00d8,
    E1000_REG_RCTL = 0x0100,
    E1000_REG_TCTL = 0x0400,
    E1000_REG_TIPG = 0x0410,
    E1000_REG_RDBAL = 0x2800,
    E1000_REG_RDBAH = 0x2804,
    E1000_REG_RDLEN = 0x2808,
    E1000_REG_RDH = 0x2810,
    E1000_REG_RDT = 0x2818,
    E1000_REG_RDTR = 0x2820,
    E1000_REG_RADV = 0x282c,
    E1000_REG_TDBAL = 0x3800,
    E1000_REG_TDBAH = 0x3804,
    E1000_REG_TDLEN = 0x3808,
    E1000_REG_TDH = 0x3810,
    E1000_REG_TDT = 0x3818,
    E1000_REG_MTA = 0x5200,
    E1000_REG_RAL0 = 0x5400,
    E1000_REG_RAH0 = 0x5404,

    /* CTRL bits */
    E1000_CTRL_ASDE = 1U << 5,
    E1000_CTRL_SLU = 1U << 6,
    E1000_CTRL_RST = 1U << 26,

    /* EERD bits (82540EM) */
    E1000_EERD_START = 1U << 0,
    E1000_EERD_DONE = 1U << 4,

    /* Interrupt mask bits */
    E1000_IMS_LSC = 1U << 2,
    E1000_IMS_RXO = 1U << 6,
    E1000_IMS_RXT0 = 1U << 7,

    /* RCTL bits */
    E1000_RCTL_EN = 1U << 1,
    E1000_RCTL_SBP = 1U << 2,
    E1000_RCTL_UPE = 1U << 3,
    E1000_RCTL_MPE = 1U << 4,
    E1000_RCTL_BAM = 1U << 15,
    E1000_RCTL_BSIZE_2048 = 0U << 16,
    E1000_RCTL_SECRC = 1U << 26,

    /* TCTL bits */
    E1000_TCTL_EN = 1U << 1,
    E1000_TCTL_PSP = 1U << 3,

    /* Descriptor bits */
    E1000_RXD_STAT_DD = 1U << 0,
    E1000_RXD_STAT_EOP = 1U << 1,
    E1000_TXD_CMD_EOP = 1U << 0,
    E1000_TXD_CMD_IFCS = 1U << 1,
    E1000_TXD_CMD_RS = 1U << 3,
    E1000_TXD_STAT_DD = 1U << 0,
};

#define E1000_RAH_AV UINT32_C(0x80000000)

struct e1000_rx_desc {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t status;
    uint8_t errors;
    uint16_t special;
};

struct e1000_tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso;
    uint8_t cmd;
    uint8_t status;
    uint8_t css;
    uint16_t special;
};

struct e1000_dma {
    /* Page 0: RX descriptors (256 B), TX descriptors (128 B), pad, TX bounce (2048 B) */
    struct e1000_rx_desc rx_ring[E1000_RX_RING_SIZE];
    struct e1000_tx_desc tx_ring[E1000_TX_RING_SIZE];
    uint8_t pad0[2048 - sizeof(struct e1000_rx_desc) * E1000_RX_RING_SIZE
                 - sizeof(struct e1000_tx_desc) * E1000_TX_RING_SIZE];
    uint8_t tx_buf[E1000_BUF_SIZE];
    /* Pages 1..8: 16 RX frame buffers (2048 B each = 32 KiB) */
    uint8_t rx_bufs[E1000_RX_RING_SIZE][E1000_BUF_SIZE];
};

_Static_assert(sizeof(struct e1000_rx_desc) == 16U, "e1000 RX descriptor ABI");
_Static_assert(sizeof(struct e1000_tx_desc) == 16U, "e1000 TX descriptor ABI");
_Static_assert(
    sizeof(struct e1000_dma) == E1000_DMA_PAGE_COUNT * E1000_PAGE_SIZE,
    "e1000 DMA layout must match E1000_DMA_PAGE_COUNT pages"
);

struct e1000_ops {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    void (*fence)(void *context);
    uint64_t (*virt_to_phys)(void *context, const void *va);
};

enum e1000_rx_status {
    E1000_RX_EMPTY = 0,
    E1000_RX_OK = 1,
    E1000_RX_TOO_LARGE = 2,
    E1000_RX_ERROR = 3,
    E1000_RX_DROPPED = 4,
};

struct e1000_device {
    uintptr_t bar_base;
    uint32_t bar_size;
    uint32_t irq_source;
    uint32_t rx_cur;
    uint32_t tx_tail;
    bool rx_drop_until_eop;
    bool initialized;
    struct e1000_dma *dma;
    struct net_device_info info;
};

bool e1000_init(
    struct e1000_device *dev,
    struct e1000_dma *dma,
    const struct e1000_ops *ops,
    uintptr_t bar_base,
    uint32_t bar_size,
    uint32_t irq_source
);

bool e1000_transmit(
    struct e1000_device *dev,
    const struct e1000_ops *ops,
    const uint8_t *frame,
    size_t len
);

enum e1000_rx_status e1000_receive(
    struct e1000_device *dev,
    const struct e1000_ops *ops,
    uint8_t *buf,
    size_t cap,
    size_t *len_out
);

void e1000_ack_irq(struct e1000_device *dev, const struct e1000_ops *ops);

#endif
