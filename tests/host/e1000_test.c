#include "lib/net_hw/e1000.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "e1000_test FAIL at %s:%d: %s\n",                  \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct mock_e1000 {
    uint32_t ctrl;
    uint32_t eerd;
    uint32_t icr;
    uint32_t ims;
    uint32_t rctl;
    uint32_t tctl;
    uint32_t ral0;
    uint32_t rah0;
    uint32_t rdh;
    uint32_t rdt;
    uint32_t tdh;
    uint32_t tdt;
    uint16_t eeprom[3];
    bool stick_rst;
    bool hang_tx;
    struct e1000_dma *dma;
    uint8_t last_tx[256];
    size_t last_tx_len;
    uint32_t tx_count;
};

static uint64_t mock_v2p(void *ctx, const void *va_ptr)
{
    struct mock_e1000 *m = (struct mock_e1000 *)ctx;
    uintptr_t base = (uintptr_t)m->dma;
    uintptr_t va = (uintptr_t)va_ptr;

    if (va < base || va >= base + sizeof(*m->dma)) {
        return 0U;
    }
    return UINT64_C(0x89000000) + (uint64_t)(va - base);
}

static void mock_fence(void *ctx)
{
    (void)ctx;
}

static uint32_t mock_rd32(void *ctx, uintptr_t base, uint32_t off)
{
    struct mock_e1000 *m = (struct mock_e1000 *)ctx;
    (void)base;
    if (off == E1000_REG_CTRL) return m->ctrl;
    if (off == E1000_REG_EERD) return m->eerd;
    if (off == E1000_REG_ICR) {
        uint32_t v = m->icr;
        m->icr = 0U;
        return v;
    }
    if (off == E1000_REG_IMS) return m->ims;
    if (off == E1000_REG_RCTL) return m->rctl;
    if (off == E1000_REG_TCTL) return m->tctl;
    if (off == E1000_REG_RAL0) return m->ral0;
    if (off == E1000_REG_RAH0) return m->rah0;
    if (off == E1000_REG_RDT) return m->rdt;
    if (off == E1000_REG_TDT) return m->tdt;
    return 0U;
}

static void mock_wr32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct mock_e1000 *m = (struct mock_e1000 *)ctx;
    (void)base;
    if (off == E1000_REG_CTRL) {
        m->ctrl = m->stick_rst ? val : (val & ~E1000_CTRL_RST);
    } else if (off == E1000_REG_EERD) {
        uint8_t idx = (uint8_t)((val >> 8) & 0xffU);
        uint16_t word = idx < 3U ? m->eeprom[idx] : 0U;
        m->eerd = ((uint32_t)word << 16) | E1000_EERD_DONE;
    } else if (off == E1000_REG_IMS) {
        m->ims |= val;
    } else if (off == E1000_REG_IMC) {
        m->ims &= ~val;
    } else if (off == E1000_REG_RCTL) {
        m->rctl = val;
    } else if (off == E1000_REG_TCTL) {
        m->tctl = val;
    } else if (off == E1000_REG_RAL0) {
        m->ral0 = val;
    } else if (off == E1000_REG_RAH0) {
        m->rah0 = val;
    } else if (off == E1000_REG_RDT) {
        m->rdt = val;
    } else if (off == E1000_REG_TDT) {
        if (!m->hang_tx) {
            while (m->tdh != val) {
                struct e1000_tx_desc *d = &m->dma->tx_ring[m->tdh];
                uint64_t off_pa = d->addr - UINT64_C(0x89000000);
                const uint8_t *src = (const uint8_t *)m->dma + (size_t)off_pa;

                if (d->length <= sizeof(m->last_tx)) {
                    memcpy(m->last_tx, src, d->length);
                    m->last_tx_len = d->length;
                }
                d->status |= E1000_TXD_STAT_DD;
                ++m->tx_count;
                m->tdh = (m->tdh + 1U) % E1000_TX_RING_SIZE;
            }
        }
        m->tdt = val;
    }
}

static bool test_e1000_init_tx_rx_wrap_and_fail_closed(void)
{
    static struct e1000_dma dma;
    static struct mock_e1000 mock;
    struct e1000_device dev;
    struct e1000_ops ops = {
        .context = &mock,
        .read32 = mock_rd32,
        .write32 = mock_wr32,
        .fence = mock_fence,
        .virt_to_phys = mock_v2p,
    };
    const uint8_t frame[60] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x52, 0x54, 0x00, 0xaa, 0xbb, 0xcc,
        0x08, 0x06, 0x00, 0x01
    };
    uint8_t rx_buf[128];
    size_t rx_len = 0U;

    memset(&mock, 0, sizeof(mock));
    mock.dma = &dma;
    /* MAC 52:54:00:aa:bb:cc in EEPROM words 0..2 */
    mock.eeprom[0] = 0x5452U;
    mock.eeprom[1] = 0xaa00U;
    mock.eeprom[2] = 0xccbbU;

    /* Reject undersized BAR0 and stuck CTRL.RST */
    CHECK(!e1000_init(&dev, &dma, &ops, 0x42000000U, 0x1000U, 34U));
    mock.stick_rst = true;
    CHECK(!e1000_init(&dev, &dma, &ops, 0x42000000U, 0x20000U, 34U));
    mock.stick_rst = false;

    CHECK(e1000_init(&dev, &dma, &ops, 0x42000000U, 0x20000U, 34U));
    CHECK(dev.info.mac[0] == 0x52U && dev.info.mac[3] == 0xaaU && dev.info.mac[5] == 0xccU);
    CHECK(dev.info.version == NET_DEVICE_INFO_VERSION);
    CHECK(dev.info.irq_source == 34U && (dev.info.flags & NET_INFO_FLAG_LINK_UP) != 0U);
    CHECK((mock.rctl & (E1000_RCTL_EN | E1000_RCTL_MPE | E1000_RCTL_BAM)) != 0U);
    CHECK((mock.rctl & E1000_RCTL_SBP) == 0U); /* Bad packets must NOT be stored */
    CHECK((mock.tctl & E1000_TCTL_EN) != 0U);
    CHECK((mock.ims & E1000_IMS_RXT0) != 0U);

    /* TX wraparound across > E1000_TX_RING_SIZE frames */
    for (uint32_t i = 0U; i < E1000_TX_RING_SIZE + 3U; ++i) {
        CHECK(e1000_transmit(&dev, &ops, frame, sizeof(frame)));
    }
    CHECK(mock.tx_count == E1000_TX_RING_SIZE + 3U && mock.last_tx_len == sizeof(frame));
    CHECK(memcmp(mock.last_tx, frame, sizeof(frame)) == 0);
    CHECK(!e1000_transmit(&dev, &ops, frame, 0U));
    CHECK(!e1000_transmit(&dev, &ops, frame, E1000_BUF_SIZE + 1U));

    /* RX empty */
    CHECK(e1000_receive(&dev, &ops, rx_buf, sizeof(rx_buf), &rx_len) == E1000_RX_EMPTY);

    /* Bad frame (CRC error), runt (< 14 B), and multi-descriptor (!EOP + EOP) all return DROPPED without stalling! */
    dma.rx_ring[0].length = 60U;
    dma.rx_ring[0].errors = 0x01U;
    dma.rx_ring[0].status = E1000_RXD_STAT_DD | E1000_RXD_STAT_EOP;
    dma.rx_ring[1].length = 10U; /* runt < NET_ETH_FRAME_MIN */
    dma.rx_ring[1].status = E1000_RXD_STAT_DD | E1000_RXD_STAT_EOP;
    dma.rx_ring[2].length = 60U; /* fragment 0 (!EOP) */
    dma.rx_ring[2].status = E1000_RXD_STAT_DD;
    dma.rx_ring[3].length = 60U; /* fragment 1 (EOP) - must ALSO be dropped! */
    dma.rx_ring[3].status = E1000_RXD_STAT_DD | E1000_RXD_STAT_EOP;
    memcpy(dma.rx_bufs[4], frame, sizeof(frame));
    dma.rx_ring[4].length = (uint16_t)sizeof(frame);
    dma.rx_ring[4].status = E1000_RXD_STAT_DD | E1000_RXD_STAT_EOP;

    CHECK(e1000_receive(&dev, &ops, rx_buf, sizeof(rx_buf), &rx_len) == E1000_RX_DROPPED);
    CHECK(e1000_receive(&dev, &ops, rx_buf, sizeof(rx_buf), &rx_len) == E1000_RX_DROPPED);
    CHECK(e1000_receive(&dev, &ops, rx_buf, sizeof(rx_buf), &rx_len) == E1000_RX_DROPPED);
    CHECK(e1000_receive(&dev, &ops, rx_buf, sizeof(rx_buf), &rx_len) == E1000_RX_DROPPED);
    CHECK(e1000_receive(&dev, &ops, rx_buf, sizeof(rx_buf), &rx_len) == E1000_RX_OK);
    CHECK(rx_len == sizeof(frame) && memcmp(rx_buf, frame, sizeof(frame)) == 0);
    CHECK(mock.rdt == 4U && dev.rx_cur == 5U);

    /* Full RX ring wraparound (advance 16 more slots past index 15 -> index 5) */
    for (uint32_t k = 0U; k < E1000_RX_RING_SIZE; ++k) {
        uint32_t slot = (5U + k) % E1000_RX_RING_SIZE;
        memcpy(dma.rx_bufs[slot], frame, sizeof(frame));
        dma.rx_ring[slot].length = (uint16_t)sizeof(frame);
        dma.rx_ring[slot].status = E1000_RXD_STAT_DD | E1000_RXD_STAT_EOP;
        CHECK(e1000_receive(&dev, &ops, rx_buf, sizeof(rx_buf), &rx_len) == E1000_RX_OK);
    }
    CHECK(dev.rx_cur == 5U);

    /* Oversized RX frame returns TOO_LARGE and recycles descriptor */
    dma.rx_ring[5].length = 200U;
    dma.rx_ring[5].status = E1000_RXD_STAT_DD | E1000_RXD_STAT_EOP;
    CHECK(e1000_receive(&dev, &ops, rx_buf, 64U, &rx_len) == E1000_RX_TOO_LARGE);
    CHECK(dev.rx_cur == 6U && dma.rx_ring[5].status == 0U);

    /* IRQ ack clears ICR */
    mock.icr = E1000_IMS_RXT0;
    e1000_ack_irq(&dev, &ops);
    CHECK(mock.icr == 0U);

    /* TX timeout fails closed and masks interrupts */
    mock.hang_tx = true;
    CHECK(!e1000_transmit(&dev, &ops, frame, sizeof(frame)));
    CHECK(!dev.initialized && mock.ims == 0U);
    return true;
}

int main(void)
{
    if (!test_e1000_init_tx_rx_wrap_and_fail_closed()) {
        return 1;
    }
    printf("e1000_test: PASS\n");
    return 0;
}
