#include "lib/spi/sifive_spi.h"

enum {
    SIFIVE_SPI_POLL_LIMIT = 1000000U,
    SIFIVE_SPI_DRAIN_LIMIT = 64U,
    SIFIVE_SPI_FIFO_DEPTH = 8U,
};

static bool spi_ops_valid(const struct spi_mmio_ops *ops)
{
    return ops != NULL
        && ops->read32 != NULL
        && ops->write32 != NULL
        && ops->fence != NULL;
}

bool sifive_spi_init(
    struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    uintptr_t mmio_base,
    uint32_t cs_id,
    uint32_t sckdiv
)
{
    if (ctrl == NULL || !spi_ops_valid(ops) || mmio_base == 0U || cs_id >= 32U) {
        return false;
    }
    ctrl->initialized = false;
    ctrl->mmio_base = mmio_base;
    ctrl->cs_id = cs_id;

    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_IE, 0U);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_CSMODE, SIFIVE_SPI_CSMODE_OFF);
    ops->fence(ops->context);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_CSID, cs_id);
    /* Preserve sibling active-low chip-select defaults on multi-CS SiFive QSPI controllers. */
    ops->write32(
        ops->context, mmio_base, SIFIVE_SPI_REG_CSDEF,
        ops->read32(ops->context, mmio_base, SIFIVE_SPI_REG_CSDEF) | (UINT32_C(1) << cs_id)
    );
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_SCKMODE, 0U);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_SCKDIV, sckdiv & 0xfffU);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_DELAY0, 0x00010001U);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_DELAY1, 0x00010001U);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_FMT, SIFIVE_SPI_FMT_8BIT_FULLDUPLEX);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_TXMARK, 0U);
    ops->write32(ops->context, mmio_base, SIFIVE_SPI_REG_RXMARK, 0U);
    ops->fence(ops->context);

    /* Drain any residual bytes left in the RX FIFO before starting SD transactions. */
    for (uint32_t i = 0U; i < SIFIVE_SPI_DRAIN_LIMIT; ++i) {
        uint32_t rx = ops->read32(ops->context, mmio_base, SIFIVE_SPI_REG_RXDATA);

        if ((rx & SIFIVE_SPI_RXDATA_EMPTY) != 0U) {
            break;
        }
    }

    ctrl->initialized = true;
    return true;
}

void sifive_spi_set_div(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    uint32_t sckdiv
)
{
    if (ctrl == NULL || !ctrl->initialized || !spi_ops_valid(ops)) {
        return;
    }
    ops->fence(ops->context);
    ops->write32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_SCKDIV, sckdiv & 0xfffU);
    ops->fence(ops->context);
}

void sifive_spi_cs_assert(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops
)
{
    if (ctrl == NULL || !ctrl->initialized || !spi_ops_valid(ops)) {
        return;
    }
    ops->fence(ops->context);
    ops->write32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_CSMODE, SIFIVE_SPI_CSMODE_HOLD);
    ops->fence(ops->context);
}

void sifive_spi_cs_deassert(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops
)
{
    if (ctrl == NULL || !ctrl->initialized || !spi_ops_valid(ops)) {
        return;
    }
    ops->fence(ops->context);
    ops->write32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_CSMODE, SIFIVE_SPI_CSMODE_OFF);
    ops->fence(ops->context);
}

bool sifive_spi_xfer_byte(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    uint8_t tx_byte,
    uint8_t *rx_out
)
{
    bool tx_ready = false;

    if (ctrl == NULL || !ctrl->initialized || !spi_ops_valid(ops)) {
        return false;
    }
    for (uint32_t i = 0U; i < SIFIVE_SPI_POLL_LIMIT; ++i) {
        if ((ops->read32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_TXDATA)
             & SIFIVE_SPI_TXDATA_FULL) == 0U) {
            tx_ready = true;
            break;
        }
    }
    if (!tx_ready) {
        return false;
    }
    ops->write32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_TXDATA, (uint32_t)tx_byte);
    ops->fence(ops->context);

    for (uint32_t i = 0U; i < SIFIVE_SPI_POLL_LIMIT; ++i) {
        uint32_t rx = ops->read32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_RXDATA);

        if ((rx & SIFIVE_SPI_RXDATA_EMPTY) == 0U) {
            if (rx_out != NULL) {
                *rx_out = (uint8_t)(rx & 0xffU);
            }
            return true;
        }
    }
    return false;
}

bool sifive_spi_xfer_buf(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    const uint8_t *tx_buf,
    uint8_t *rx_buf,
    size_t len
)
{
    size_t off = 0U;

    if (ctrl == NULL || !ctrl->initialized || !spi_ops_valid(ops)) {
        return false;
    }
    while (off < len) {
        size_t chunk = len - off;
        size_t sent = 0U;

        if (chunk > SIFIVE_SPI_FIFO_DEPTH) {
            chunk = SIFIVE_SPI_FIFO_DEPTH;
        }
        while (sent < chunk) {
            if ((ops->read32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_TXDATA)
                 & SIFIVE_SPI_TXDATA_FULL) != 0U) {
                bool ready = false;

                if (sent > 0U) {
                    break;
                }
                for (uint32_t i = 0U; i < SIFIVE_SPI_POLL_LIMIT; ++i) {
                    if ((ops->read32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_TXDATA)
                         & SIFIVE_SPI_TXDATA_FULL) == 0U) {
                        ready = true;
                        break;
                    }
                }
                if (!ready) {
                    return false;
                }
            }
            ops->write32(
                ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_TXDATA,
                tx_buf != NULL ? (uint32_t)tx_buf[off + sent] : 0xffU
            );
            ++sent;
        }
        /* Order TXDATA stores before RXDATA loads under RVWMO (once per 8-byte FIFO burst). */
        ops->fence(ops->context);
        for (size_t r = 0U; r < sent; ++r) {
            bool got = false;

            for (uint32_t i = 0U; i < SIFIVE_SPI_POLL_LIMIT; ++i) {
                uint32_t rx = ops->read32(ops->context, ctrl->mmio_base, SIFIVE_SPI_REG_RXDATA);

                if ((rx & SIFIVE_SPI_RXDATA_EMPTY) == 0U) {
                    if (rx_buf != NULL) {
                        rx_buf[off + r] = (uint8_t)(rx & 0xffU);
                    }
                    got = true;
                    break;
                }
            }
            if (!got) {
                return false;
            }
        }
        off += sent;
    }
    return true;
}
