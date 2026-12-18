#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lib/virtio/virtio_mmio_user.h"
#include "lib/virtio/virtio_net.h"

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            return 1;                                                          \
        }                                                                      \
    } while (0)

struct fake_virtio_net {
    uintptr_t net_base;
    uint32_t status;
    uint32_t dev_feat_sel;
    uint32_t drv_feat_lo;
    uint32_t drv_feat_hi;
    uint32_t queue_sel;
    uint32_t queue_ready[2];
    uint32_t queue_num[2];
    uint64_t desc_pa[2];
    uint64_t avail_pa[2];
    uint64_t used_pa[2];
    uint32_t isr;
    uint32_t config_gen;
    uint8_t mac[6];
    uint16_t link_status;
    uint8_t last_tx[MICROS_NET_ETH_FRAME_MAX];
    size_t last_tx_len;
    uint32_t tx_count;
    bool inject_bad_tx_id;
    bool fail_features;
};

static uint32_t fake_read32(void *ctx, uintptr_t base, uint32_t off)
{
    struct fake_virtio_net *dev = ctx;

    if (base != dev->net_base) {
        return 0U;
    }
    switch (off) {
    case MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE:
        return MICROS_VIRTIO_MMIO_MAGIC;
    case MICROS_VIRTIO_MMIO_REG_VERSION:
        return MICROS_VIRTIO_MMIO_VERSION_MODERN;
    case MICROS_VIRTIO_MMIO_REG_DEVICE_ID:
        return MICROS_VIRTIO_DEVICE_ID_NET;
    case MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES:
        if (dev->dev_feat_sel == 0U) {
            return MICROS_VIRTIO_NET_F_MAC | MICROS_VIRTIO_NET_F_STATUS;
        }
        return dev->fail_features ? 0U : MICROS_VIRTIO_F_VERSION_1_HI;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX:
        return 64U;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_READY:
        return dev->queue_sel < 2U ? dev->queue_ready[dev->queue_sel] : 0U;
    case MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS:
        return dev->isr;
    case MICROS_VIRTIO_MMIO_REG_STATUS:
        return dev->status;
    case MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION:
        return dev->config_gen;
    case MICROS_VIRTIO_MMIO_REG_CONFIG:
        return (uint32_t)dev->mac[0]
            | ((uint32_t)dev->mac[1] << 8)
            | ((uint32_t)dev->mac[2] << 16)
            | ((uint32_t)dev->mac[3] << 24);
    case MICROS_VIRTIO_MMIO_REG_CONFIG + 4U:
        return (uint32_t)dev->mac[4]
            | ((uint32_t)dev->mac[5] << 8)
            | ((uint32_t)dev->link_status << 16);
    default:
        return 0U;
    }
}

static void fake_write32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct fake_virtio_net *dev = ctx;

    if (base != dev->net_base) {
        return;
    }
    switch (off) {
    case MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL:
        dev->dev_feat_sel = val;
        break;
    case MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL:
        dev->dev_feat_sel = val;
        break;
    case MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES:
        if (dev->dev_feat_sel == 0U) {
            dev->drv_feat_lo = val;
        } else {
            dev->drv_feat_hi = val;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_SEL:
        dev->queue_sel = val;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NUM:
        if (dev->queue_sel < 2U) {
            dev->queue_num[dev->queue_sel] = val;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW:
        if (dev->queue_sel < 2U) {
            dev->desc_pa[dev->queue_sel] = (dev->desc_pa[dev->queue_sel] & ~UINT64_C(0xffffffff))
                | (uint64_t)val;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH:
        if (dev->queue_sel < 2U) {
            dev->desc_pa[dev->queue_sel] = (dev->desc_pa[dev->queue_sel] & UINT64_C(0xffffffff))
                | ((uint64_t)val << 32);
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW:
        if (dev->queue_sel < 2U) {
            dev->avail_pa[dev->queue_sel] =
                (dev->avail_pa[dev->queue_sel] & ~UINT64_C(0xffffffff)) | (uint64_t)val;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH:
        if (dev->queue_sel < 2U) {
            dev->avail_pa[dev->queue_sel] =
                (dev->avail_pa[dev->queue_sel] & UINT64_C(0xffffffff)) | ((uint64_t)val << 32);
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW:
        if (dev->queue_sel < 2U) {
            dev->used_pa[dev->queue_sel] = (dev->used_pa[dev->queue_sel] & ~UINT64_C(0xffffffff))
                | (uint64_t)val;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH:
        if (dev->queue_sel < 2U) {
            dev->used_pa[dev->queue_sel] = (dev->used_pa[dev->queue_sel] & UINT64_C(0xffffffff))
                | ((uint64_t)val << 32);
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_READY:
        if (dev->queue_sel < 2U) {
            dev->queue_ready[dev->queue_sel] = val;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_STATUS:
        dev->status = val;
        if (val == 0U) {
            dev->queue_ready[0] = 0U;
            dev->queue_ready[1] = 0U;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK:
        dev->isr &= ~val;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY:
        if (val == MICROS_VIRTIO_NET_TX_QUEUE_INDEX) {
            struct micros_virtq_desc *descs =
                (struct micros_virtq_desc *)(uintptr_t)dev->desc_pa[1];
            struct micros_virtio_net_tx_avail *avail =
                (struct micros_virtio_net_tx_avail *)(uintptr_t)dev->avail_pa[1];
            struct micros_virtio_net_tx_used *used =
                (struct micros_virtio_net_tx_used *)(uintptr_t)dev->used_pa[1];
            uint16_t slot = (uint16_t)(avail->idx - 1U) % MICROS_VIRTIO_NET_TX_QUEUE_SIZE;
            uint16_t did = avail->ring[slot];
            const uint8_t *buf = (const uint8_t *)(uintptr_t)descs[did].addr;
            uint32_t dlen = descs[did].len;

            if (dlen >= MICROS_VIRTIO_NET_HDR_SIZE) {
                dev->last_tx_len = (size_t)(dlen - MICROS_VIRTIO_NET_HDR_SIZE);
                memcpy(dev->last_tx, buf + MICROS_VIRTIO_NET_HDR_SIZE, dev->last_tx_len);
            }
            ++dev->tx_count;
            used->ring[used->idx % MICROS_VIRTIO_NET_TX_QUEUE_SIZE].id =
                dev->inject_bad_tx_id ? 7U : (uint32_t)did;
            used->ring[used->idx % MICROS_VIRTIO_NET_TX_QUEUE_SIZE].len = 0U;
            used->idx = (uint16_t)(used->idx + 1U);
            if ((avail->flags & 1U) == 0U) {
                dev->isr |= 1U;
            }
        }
        break;
    default:
        break;
    }
}

static void fake_fence(void *ctx)
{
    (void)ctx;
}

static uint64_t fake_v2p(void *ctx, const void *ptr)
{
    (void)ctx;
    return (uint64_t)(uintptr_t)ptr;
}

static void fake_push_rx(
    struct fake_virtio_net *dev,
    const uint8_t *frame,
    size_t len
)
{
    struct micros_virtq_desc *descs = (struct micros_virtq_desc *)(uintptr_t)dev->desc_pa[0];
    struct micros_virtio_net_rx_avail *avail =
        (struct micros_virtio_net_rx_avail *)(uintptr_t)dev->avail_pa[0];
    struct micros_virtio_net_rx_used *used =
        (struct micros_virtio_net_rx_used *)(uintptr_t)dev->used_pa[0];
    uint16_t did = avail->ring[used->idx % MICROS_VIRTIO_NET_RX_QUEUE_SIZE];
    uint8_t *buf = (uint8_t *)(uintptr_t)descs[did].addr;

    memset(buf, 0, MICROS_VIRTIO_NET_HDR_SIZE);
    memcpy(buf + MICROS_VIRTIO_NET_HDR_SIZE, frame, len);
    used->ring[used->idx % MICROS_VIRTIO_NET_RX_QUEUE_SIZE].id = did;
    used->ring[used->idx % MICROS_VIRTIO_NET_RX_QUEUE_SIZE].len =
        (uint32_t)(MICROS_VIRTIO_NET_HDR_SIZE + len);
    used->idx = (uint16_t)(used->idx + 1U);
    dev->isr |= 1U;
}

int main(void)
{
    static _Alignas(4096) struct micros_virtio_net_dma dma;
    struct micros_virtio_net_device net_dev;
    struct micros_virtio_dma_region dma_reg;
    struct fake_virtio_net dev;
    struct micros_virtio_mmio_ops ops;
    uint32_t link_flags = 0U;
    uint8_t frame_tx[60];
    uint8_t frame_rx[MICROS_NET_ETH_FRAME_MAX];
    size_t rx_len = 0U;

    /* Verify 9-page DMA region translates every RX/TX buffer without crossing page boundaries */
    memset(&dma_reg, 0, sizeof(dma_reg));
    dma_reg.va_base = (uintptr_t)&dma;
    dma_reg.page_count = 9U;
    for (size_t p = 0U; p < 9U; ++p) {
        dma_reg.pas[p] = UINT64_C(0x100400000) + (uint64_t)(p * 0x10000U);
    }
    for (size_t i = 0U; i < MICROS_VIRTIO_NET_RX_QUEUE_SIZE; ++i) {
        uint64_t expected = dma_reg.pas[i / 2U] + (uint64_t)((i % 2U) * 2048U);
        CHECK(micros_virtio_dma_region_translate(&dma_reg, &dma.rx_buf[i][0]) == expected);
    }
    CHECK(micros_virtio_dma_region_translate(&dma_reg, &dma.tx_buf[0]) == dma_reg.pas[8]);
    CHECK(
        micros_virtio_dma_region_translate(&dma_reg, &dma.tx_used)
            == dma_reg.pas[8] + (offsetof(struct micros_virtio_net_dma, tx_used) - 8U * 4096U)
    );

    memset(&dev, 0, sizeof(dev));
    dev.net_base = UINT64_C(0x10003000); /* slot 2 -> IRQ source 3 */
    dev.mac[0] = 0x52;
    dev.mac[1] = 0x54;
    dev.mac[2] = 0x00;
    dev.mac[3] = 0x12;
    dev.mac[4] = 0x34;
    dev.mac[5] = 0x56;
    dev.link_status = MICROS_VIRTIO_NET_S_LINK_UP;

    ops = (struct micros_virtio_mmio_ops){
        .context = &dev,
        .read32 = fake_read32,
        .write32 = fake_write32,
        .fence = fake_fence,
        .virt_to_phys = fake_v2p,
    };

    micros_virtio_net_reset(&net_dev);

    /* Feature negotiation failure fails closed. */
    dev.fail_features = true;
    CHECK(!micros_virtio_net_probe_and_init(
              &net_dev, &dma, &ops, UINT64_C(0x10001000), 0x1000U, 8U
          ));
    CHECK(!net_dev.initialized);
    dev.fail_features = false;

    /* Valid probe discovers slot 2, MAC, MTU, IRQ source 3, and pre-posts 16 RX buffers. */
    CHECK(micros_virtio_net_probe_and_init(
              &net_dev, &dma, &ops, UINT64_C(0x10001000), 0x1000U, 8U
          ));
    CHECK(net_dev.info.version == MICROS_NET_DEVICE_INFO_VERSION);
    CHECK((net_dev.info.flags & (MICROS_NET_INFO_FLAG_LINK_UP | MICROS_NET_INFO_FLAG_HAS_MAC))
        == (MICROS_NET_INFO_FLAG_LINK_UP | MICROS_NET_INFO_FLAG_HAS_MAC));
    CHECK(net_dev.info.mtu == MICROS_NET_MTU_DEFAULT);
    CHECK(net_dev.info.irq_source == 3U);
    CHECK(memcmp(net_dev.info.mac, dev.mac, 6U) == 0);
    CHECK(dma.rx_avail.idx == MICROS_VIRTIO_NET_RX_QUEUE_SIZE);
    CHECK((dma.tx_avail.flags & 1U) != 0U);

    link_flags = micros_virtio_net_read_link_flags(&net_dev, &ops);
    CHECK((link_flags & MICROS_NET_INFO_FLAG_LINK_UP) != 0U);

    /* TX validation and round-trip. */
    for (size_t i = 0; i < sizeof(frame_tx); ++i) {
        frame_tx[i] = (uint8_t)(0xa0U + i);
    }
    CHECK(!micros_virtio_net_transmit(&net_dev, &ops, frame_tx, 13U));
    CHECK(!micros_virtio_net_transmit(&net_dev, &ops, frame_tx, 1515U));
    CHECK(micros_virtio_net_transmit(&net_dev, &ops, frame_tx, sizeof(frame_tx)));
    CHECK(dev.tx_count == 1U && dev.last_tx_len == sizeof(frame_tx));
    CHECK(memcmp(dev.last_tx, frame_tx, sizeof(frame_tx)) == 0);
    CHECK(dev.isr == 0U);

    /* RX empty -> inject 20 frames (wraps 16-entry ring cleanly!) -> drain & verify! */
    CHECK(micros_virtio_net_receive(&net_dev, &ops, frame_rx, sizeof(frame_rx), &rx_len)
        == MICROS_VIRTIO_NET_RX_EMPTY);
    for (uint32_t round = 0; round < 20U; ++round) {
        uint8_t pkt[42];

        memset(pkt, (int)(round + 1U), sizeof(pkt));
        pkt[0] = 0xffU;
        pkt[12] = 0x08U;
        pkt[13] = 0x06U;
        fake_push_rx(&dev, pkt, sizeof(pkt));
        CHECK(micros_virtio_net_receive(&net_dev, &ops, frame_rx, sizeof(frame_rx), &rx_len)
            == MICROS_VIRTIO_NET_RX_OK);
        CHECK(rx_len == sizeof(pkt));
        CHECK(memcmp(frame_rx, pkt, sizeof(pkt)) == 0);
        CHECK(dev.isr == 0U);
        CHECK(net_dev.rx_avail_idx == (uint16_t)(MICROS_VIRTIO_NET_RX_QUEUE_SIZE + round + 1U));
    }

    /* Undersized caller buffer and runt wire frames report TOO_LARGE and keep draining cleanly. */
    {
        uint8_t pkt[64];
        uint8_t runt[8];

        memset(pkt, 0x55, sizeof(pkt));
        memset(runt, 0x22, sizeof(runt));
        fake_push_rx(&dev, pkt, sizeof(pkt));
        CHECK(micros_virtio_net_receive(&net_dev, &ops, frame_rx, 32U, &rx_len)
            == MICROS_VIRTIO_NET_RX_TOO_LARGE);
        CHECK(net_dev.initialized);
        fake_push_rx(&dev, runt, sizeof(runt));
        fake_push_rx(&dev, pkt, sizeof(pkt));
        CHECK(micros_virtio_net_receive(&net_dev, &ops, frame_rx, sizeof(frame_rx), &rx_len)
            == MICROS_VIRTIO_NET_RX_TOO_LARGE);
        CHECK(net_dev.initialized);
        CHECK(micros_virtio_net_receive(&net_dev, &ops, frame_rx, sizeof(frame_rx), &rx_len)
            == MICROS_VIRTIO_NET_RX_OK && rx_len == sizeof(pkt));
    }

    /* Malformed TX used descriptor ID fails closed and resets device. */
    dev.inject_bad_tx_id = true;
    CHECK(!micros_virtio_net_transmit(&net_dev, &ops, frame_tx, sizeof(frame_tx)));
    CHECK(!net_dev.initialized);
    CHECK(dev.status == 0U);

    /* Re-init via init_mapped succeeds cleanly */
    dev.inject_bad_tx_id = false;
    CHECK(micros_virtio_net_init_mapped(&net_dev, &dma, &ops, dev.net_base, 2U, 7U));
    CHECK(net_dev.info.irq_source == 7U);

    printf("net_control_test: ok\n");
    return 0;
}
