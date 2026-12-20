#ifndef MICROS_LIB_SPI_SD_SPI_H
#define MICROS_LIB_SPI_SD_SPI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/spi/sifive_spi.h"
#include "micros/blk.h"

struct sd_spi_device {
    bool initialized;
    bool is_sdhc;
    uint64_t capacity_sectors;
    struct sifive_spi_ctrl spi;
    struct blk_device_info info;
};

uint8_t sd_spi_crc7(const uint8_t *data, size_t len);

bool sd_spi_init(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uintptr_t mmio_base,
    uint32_t cs_id
);

bool sd_spi_read(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    uint8_t *dst
);

bool sd_spi_write(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    const uint8_t *src
);

bool sd_spi_flush(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops
);

#endif
