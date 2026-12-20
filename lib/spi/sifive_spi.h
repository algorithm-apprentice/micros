#ifndef MICROS_LIB_SPI_SIFIVE_SPI_H
#define MICROS_LIB_SPI_SIFIVE_SPI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    /* SiFive FU540 / FU740 QSPI (sifive,spi0) Register Offsets */
    SIFIVE_SPI_REG_SCKDIV = 0x00,
    SIFIVE_SPI_REG_SCKMODE = 0x04,
    SIFIVE_SPI_REG_CSID = 0x10,
    SIFIVE_SPI_REG_CSDEF = 0x14,
    SIFIVE_SPI_REG_CSMODE = 0x18,
    SIFIVE_SPI_REG_DELAY0 = 0x28,
    SIFIVE_SPI_REG_DELAY1 = 0x2c,
    SIFIVE_SPI_REG_FMT = 0x40,
    SIFIVE_SPI_REG_TXDATA = 0x48,
    SIFIVE_SPI_REG_RXDATA = 0x4c,
    SIFIVE_SPI_REG_TXMARK = 0x50,
    SIFIVE_SPI_REG_RXMARK = 0x54,
    SIFIVE_SPI_REG_IE = 0x70,
    SIFIVE_SPI_REG_IP = 0x74,

    /* CSMODE values */
    SIFIVE_SPI_CSMODE_AUTO = 0,
    SIFIVE_SPI_CSMODE_HOLD = 2,
    SIFIVE_SPI_CSMODE_OFF = 3,

    /* FMT bits: single-bit MOSI/MISO, MSB-first, DIR=0 (RX enabled = full duplex), 8-bit frame */
    SIFIVE_SPI_FMT_8BIT_FULLDUPLEX = 8U << 16,
};

/* TXDATA / RXDATA status bit 31 */
#define SIFIVE_SPI_TXDATA_FULL UINT32_C(0x80000000)
#define SIFIVE_SPI_RXDATA_EMPTY UINT32_C(0x80000000)

struct spi_mmio_ops {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    void (*fence)(void *context);
};

struct sifive_spi_ctrl {
    bool initialized;
    uintptr_t mmio_base;
    uint32_t cs_id;
};

bool sifive_spi_init(
    struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    uintptr_t mmio_base,
    uint32_t cs_id,
    uint32_t sckdiv
);

void sifive_spi_set_div(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    uint32_t sckdiv
);

void sifive_spi_cs_assert(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops
);

void sifive_spi_cs_deassert(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops
);

bool sifive_spi_xfer_byte(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    uint8_t tx_byte,
    uint8_t *rx_out
);

bool sifive_spi_xfer_buf(
    const struct sifive_spi_ctrl *ctrl,
    const struct spi_mmio_ops *ops,
    const uint8_t *tx_buf,
    uint8_t *rx_buf,
    size_t len
);

#endif
