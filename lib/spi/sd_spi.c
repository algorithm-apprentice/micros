#include "lib/spi/sd_spi.h"

enum {
    SD_CMD_GO_IDLE_STATE = 0,
    SD_CMD_SEND_IF_COND = 8,
    SD_CMD_SEND_CSD = 9,
    SD_CMD_STOP_TRANSMISSION = 12,
    SD_CMD_SEND_STATUS = 13,
    SD_CMD_SET_BLOCKLEN = 16,
    SD_CMD_READ_SINGLE_BLOCK = 17,
    SD_CMD_WRITE_BLOCK = 24,
    SD_CMD_APP_CMD = 55,
    SD_CMD_READ_OCR = 58,
    SD_ACMD_SEND_OP_COND = 41,

    SD_R1_IDLE = 0x01,
    SD_R1_ILLEGAL_CMD = 0x04,

    SD_TOKEN_START_BLOCK = 0xfe,
    SD_DATA_RESP_MASK = 0x1f,
    SD_DATA_RESP_ACCEPTED = 0x05,

    /* SD-spec-safe dividers for 500 MHz FU540 / 260 MHz FU740 TLCLK:
     *   init: <= 400 kHz (1023 -> 244 kHz @ 500 MHz, 127 kHz @ 260 MHz)
     *   run:  <= 25 MHz  (10   -> 22.7 MHz @ 500 MHz, 11.8 MHz @ 260 MHz)
     * Wait budgets cover >= 100 ms read token and >= 250 ms write busy at 25 MHz. */
    SD_SPI_INIT_SCKDIV = 1023U,
    SD_SPI_RUN_SCKDIV = 10U,
    SD_CMD0_RETRIES = 16U,
    SD_ACMD41_RETRIES = 4096U,
    SD_R1_WAIT_BYTES = 64U,
    SD_READY_WAIT_BYTES = 65536U,
    SD_TOKEN_WAIT_BYTES = 393216U,
    SD_BUSY_WAIT_BYTES = 1048576U,
};

static void sd_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

uint8_t sd_spi_crc7(const uint8_t *data, size_t len)
{
    uint8_t crc = 0U;

    for (size_t i = 0U; i < len; ++i) {
        uint8_t byte = data[i];

        for (uint8_t bit = 0U; bit < 8U; ++bit) {
            uint8_t top = (uint8_t)((crc >> 6) ^ ((byte >> (7U - bit)) & 1U));

            crc = (uint8_t)((crc << 1) & 0x7fU);
            if (top != 0U) {
                crc ^= 0x09U;
            }
        }
    }
    return (uint8_t)((crc << 1) | 1U);
}

static bool sd_clock_idle(
    const struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint32_t bytes
)
{
    for (uint32_t i = 0U; i < bytes; ++i) {
        if (!sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, NULL)) {
            return false;
        }
    }
    return true;
}

static bool sd_wait_ready(
    const struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops
)
{
    for (uint32_t i = 0U; i < SD_READY_WAIT_BYTES; ++i) {
        uint8_t rx = 0U;

        if (!sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, &rx)) {
            return false;
        }
        if (rx == 0xffU) {
            return true;
        }
    }
    return false;
}

static bool sd_wait_not_busy(
    const struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops
)
{
    for (uint32_t i = 0U; i < SD_BUSY_WAIT_BYTES; ++i) {
        uint8_t rx = 0U;

        if (!sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, &rx)) {
            return false;
        }
        if (rx != 0x00U) {
            return true;
        }
    }
    return false;
}

static bool sd_send_cmd_raw(
    const struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint8_t cmd,
    uint32_t arg,
    uint8_t *r1_out
)
{
    uint8_t pkt[6];

    pkt[0] = (uint8_t)(0x40U | (cmd & 0x3fU));
    pkt[1] = (uint8_t)(arg >> 24);
    pkt[2] = (uint8_t)(arg >> 16);
    pkt[3] = (uint8_t)(arg >> 8);
    pkt[4] = (uint8_t)(arg & 0xffU);
    pkt[5] = sd_spi_crc7(pkt, 5U);

    for (size_t i = 0U; i < 6U; ++i) {
        if (!sifive_spi_xfer_byte(&dev->spi, ops, pkt[i], NULL)) {
            return false;
        }
    }
    if (cmd == SD_CMD_STOP_TRANSMISSION) {
        /* CMD12 has one stuff byte before R1. */
        if (!sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, NULL)) {
            return false;
        }
    }
    for (uint32_t i = 0U; i < SD_R1_WAIT_BYTES; ++i) {
        uint8_t rx = 0xffU;

        if (!sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, &rx)) {
            return false;
        }
        if ((rx & 0x80U) == 0U) {
            *r1_out = rx;
            return true;
        }
    }
    return false;
}

static void sd_end_tx(
    const struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops
)
{
    (void)sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, NULL);
    sifive_spi_cs_deassert(&dev->spi, ops);
    (void)sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, NULL);
}

static bool sd_read_bytes(
    const struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint8_t *dst,
    size_t len
)
{
    return sifive_spi_xfer_buf(&dev->spi, ops, NULL, dst, len);
}

static bool sd_read_data_block(
    const struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint8_t *dst,
    size_t len
)
{
    bool got_token = false;
    uint8_t crc[2];

    for (uint32_t i = 0U; i < SD_TOKEN_WAIT_BYTES; ++i) {
        uint8_t tok = 0xffU;

        if (!sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, &tok)) {
            return false;
        }
        if (tok == SD_TOKEN_START_BLOCK) {
            got_token = true;
            break;
        }
        if (tok != 0xffU) {
            /* Data error token (0x01..0x0f). */
            return false;
        }
    }
    if (!got_token) {
        return false;
    }
    if (!sd_read_bytes(dev, ops, dst, len)) {
        return false;
    }
    return sd_read_bytes(dev, ops, crc, sizeof(crc));
}

static bool sd_parse_csd_sectors(const uint8_t csd[16], uint64_t *sectors_out)
{
    uint8_t csd_structure = (uint8_t)((csd[0] >> 6) & 0x03U);

    if (csd_structure == 1U) {
        /* CSD v2.0 (SDHC / SDXC): capacity = (C_SIZE + 1) * 512 KiB = (C_SIZE + 1) * 1024 sectors. */
        uint64_t c_size = ((uint64_t)(csd[7] & 0x3fU) << 16)
            | ((uint64_t)csd[8] << 8)
            | (uint64_t)csd[9];

        *sectors_out = (c_size + 1U) * UINT64_C(1024);
        return *sectors_out > 0U;
    }
    if (csd_structure == 0U) {
        /* CSD v1.0 (SDSC): capacity = (C_SIZE + 1) * 2^(C_SIZE_MULT + 2) * 2^READ_BL_LEN bytes. */
        uint32_t read_bl_len = csd[5] & 0x0fU;
        uint64_t c_size = ((uint64_t)(csd[6] & 0x03U) << 10)
            | ((uint64_t)csd[7] << 2)
            | (uint64_t)((csd[8] >> 6) & 0x03U);
        uint32_t c_size_mult = ((uint32_t)(csd[9] & 0x03U) << 1)
            | (uint32_t)((csd[10] >> 7) & 0x01U);
        uint32_t shift = c_size_mult + 2U + read_bl_len;

        if (read_bl_len < 9U || read_bl_len > 11U || shift < 9U || shift > 32U) {
            return false;
        }
        *sectors_out = (c_size + 1U) << (shift - 9U);
        return *sectors_out > 0U;
    }
    return false;
}

static bool sd_encode_addr(
    const struct sd_spi_device *dev,
    uint64_t sector_lba,
    uint32_t *addr_out
)
{
    if (dev->is_sdhc) {
        if (sector_lba > UINT32_MAX) {
            return false;
        }
        *addr_out = (uint32_t)sector_lba;
        return true;
    }
    if (sector_lba > UINT32_MAX / BLK_SECTOR_SIZE) {
        return false;
    }
    *addr_out = (uint32_t)(sector_lba * BLK_SECTOR_SIZE);
    return true;
}

bool sd_spi_init(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uintptr_t mmio_base,
    uint32_t cs_id
)
{
    uint8_t r1 = 0xffU;
    bool idle_ok = false;
    bool is_v2 = false;
    bool acmd41_ok = false;
    uint8_t csd[16];
    uint64_t sectors = 0U;

    if (dev == NULL || ops == NULL) {
        return false;
    }
    sd_zero(dev, sizeof(*dev));
    if (!sifive_spi_init(&dev->spi, ops, mmio_base, cs_id, SD_SPI_INIT_SCKDIV)) {
        return false;
    }

    /* 1. Power-up / warm-restart reset: >= 74 dummy clocks with CS deasserted, then CMD0. */
    for (uint32_t attempt = 0U; attempt < SD_CMD0_RETRIES; ++attempt) {
        sifive_spi_cs_deassert(&dev->spi, ops);
        if (!sd_clock_idle(dev, ops, 16U)) {
            return false;
        }
        sifive_spi_cs_assert(&dev->spi, ops);
        if (!sd_clock_idle(dev, ops, 2U)) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (sd_send_cmd_raw(dev, ops, SD_CMD_GO_IDLE_STATE, 0U, &r1) && r1 == SD_R1_IDLE) {
            sd_end_tx(dev, ops);
            idle_ok = true;
            break;
        }
        sd_end_tx(dev, ops);
    }
    if (!idle_ok) {
        return false;
    }

    /* 2. CMD8 (SEND_IF_COND) to distinguish SDv2+ vs SDv1. */
    sifive_spi_cs_assert(&dev->spi, ops);
    if (!sd_send_cmd_raw(dev, ops, SD_CMD_SEND_IF_COND, 0x000001aaU, &r1)) {
        sd_end_tx(dev, ops);
        return false;
    }
    if (r1 == SD_R1_IDLE) {
        uint8_t r7[4];

        if (!sd_read_bytes(dev, ops, r7, sizeof(r7))) {
            sd_end_tx(dev, ops);
            return false;
        }
        sd_end_tx(dev, ops);
        if ((r7[2] & 0x0fU) != 0x01U || r7[3] != 0xaaU) {
            return false;
        }
        is_v2 = true;
    } else if ((r1 & SD_R1_ILLEGAL_CMD) != 0U) {
        sd_end_tx(dev, ops);
        is_v2 = false;
    } else {
        sd_end_tx(dev, ops);
        return false;
    }

    /* 3. ACMD41 (CMD55 + CMD41) initialization handshake. */
    for (uint32_t i = 0U; i < SD_ACMD41_RETRIES; ++i) {
        uint8_t r55 = 0xffU;

        sifive_spi_cs_assert(&dev->spi, ops);
        if (!sd_send_cmd_raw(dev, ops, SD_CMD_APP_CMD, 0U, &r55)) {
            sd_end_tx(dev, ops);
            return false;
        }
        sd_end_tx(dev, ops);
        if (r55 > SD_R1_IDLE) {
            return false;
        }

        sifive_spi_cs_assert(&dev->spi, ops);
        if (!sd_send_cmd_raw(
                dev, ops, SD_ACMD_SEND_OP_COND, is_v2 ? UINT32_C(0x40000000) : 0U, &r1
            )) {
            sd_end_tx(dev, ops);
            return false;
        }
        sd_end_tx(dev, ops);
        if (r1 == 0U) {
            acmd41_ok = true;
            break;
        }
        if (r1 != SD_R1_IDLE) {
            return false;
        }
    }
    if (!acmd41_ok) {
        return false;
    }

    /* 4. CMD58 (READ_OCR) to detect SDHC/SDXC block addressing (CCS bit 30).
     * Accept r1 == 0x00 or 0x01 (no error bits): QEMU ssi-sd returns R1=0x01 for R3. */
    dev->is_sdhc = false;
    if (is_v2) {
        uint8_t ocr[4];

        sifive_spi_cs_assert(&dev->spi, ops);
        if (!sd_send_cmd_raw(dev, ops, SD_CMD_READ_OCR, 0U, &r1) || (r1 & ~SD_R1_IDLE) != 0U) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (!sd_read_bytes(dev, ops, ocr, sizeof(ocr))) {
            sd_end_tx(dev, ops);
            return false;
        }
        sd_end_tx(dev, ops);
        dev->is_sdhc = (ocr[0] & 0x40U) != 0U;
    }

    /* 5. For SDSC (byte-addressed), explicitly set 512-byte block length via CMD16. */
    if (!dev->is_sdhc) {
        sifive_spi_cs_assert(&dev->spi, ops);
        if (!sd_send_cmd_raw(dev, ops, SD_CMD_SET_BLOCKLEN, BLK_SECTOR_SIZE, &r1) || r1 != 0U) {
            sd_end_tx(dev, ops);
            return false;
        }
        sd_end_tx(dev, ops);
    }

    /* 6. CMD9 (SEND_CSD) to determine total capacity in 512-byte sectors. */
    sd_zero(csd, sizeof(csd));
    sifive_spi_cs_assert(&dev->spi, ops);
    if (!sd_send_cmd_raw(dev, ops, SD_CMD_SEND_CSD, 0U, &r1) || r1 != 0U) {
        sd_end_tx(dev, ops);
        return false;
    }
    if (!sd_read_data_block(dev, ops, csd, sizeof(csd))) {
        sd_end_tx(dev, ops);
        return false;
    }
    sd_end_tx(dev, ops);
    if (!sd_parse_csd_sectors(csd, &sectors)) {
        return false;
    }
    if (!dev->is_sdhc && sectors > ((uint64_t)UINT32_MAX / BLK_SECTOR_SIZE) + 1U) {
        return false;
    }

    /* 7. Switch to high-speed SPI clock now that card initialization is complete. */
    sifive_spi_set_div(&dev->spi, ops, SD_SPI_RUN_SCKDIV);

    dev->capacity_sectors = sectors;
    dev->info.version = BLK_DEVICE_INFO_VERSION;
    dev->info.flags = BLK_INFO_FLAG_FLUSH;
    dev->info.capacity_sectors = sectors;
    dev->info.sector_size = BLK_SECTOR_SIZE;
    dev->info.max_transfer_sectors = BLK_MAX_TRANSFER_SECTORS;
    dev->info.reserved = 0U;
    dev->initialized = true;
    return true;
}

bool sd_spi_read(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    uint8_t *dst
)
{
    if (
        dev == NULL
        || !dev->initialized
        || ops == NULL
        || dst == NULL
        || sector_count == 0U
        || sector_count > BLK_MAX_TRANSFER_SECTORS
        || sector_lba > dev->capacity_sectors
        || sector_count > dev->capacity_sectors - sector_lba
    ) {
        return false;
    }
    for (uint32_t i = 0U; i < sector_count; ++i) {
        uint32_t addr = 0U;
        uint8_t r1 = 0xffU;

        if (!sd_encode_addr(dev, sector_lba + i, &addr)) {
            return false;
        }
        sifive_spi_cs_assert(&dev->spi, ops);
        if (!sd_wait_ready(dev, ops)) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (!sd_send_cmd_raw(dev, ops, SD_CMD_READ_SINGLE_BLOCK, addr, &r1) || r1 != 0U) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (!sd_read_data_block(
                dev, ops, dst + (size_t)i * BLK_SECTOR_SIZE, BLK_SECTOR_SIZE
            )) {
            sd_end_tx(dev, ops);
            return false;
        }
        sd_end_tx(dev, ops);
    }
    return true;
}

bool sd_spi_write(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    const uint8_t *src
)
{
    if (
        dev == NULL
        || !dev->initialized
        || ops == NULL
        || src == NULL
        || sector_count == 0U
        || sector_count > BLK_MAX_TRANSFER_SECTORS
        || sector_lba > dev->capacity_sectors
        || sector_count > dev->capacity_sectors - sector_lba
    ) {
        return false;
    }
    for (uint32_t i = 0U; i < sector_count; ++i) {
        const uint8_t *sec = src + (size_t)i * BLK_SECTOR_SIZE;
        uint32_t addr = 0U;
        uint8_t r1 = 0xffU;
        uint8_t resp = 0xffU;

        if (!sd_encode_addr(dev, sector_lba + i, &addr)) {
            return false;
        }
        sifive_spi_cs_assert(&dev->spi, ops);
        if (!sd_wait_ready(dev, ops)) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (!sd_send_cmd_raw(dev, ops, SD_CMD_WRITE_BLOCK, addr, &r1) || r1 != 0U) {
            sd_end_tx(dev, ops);
            return false;
        }
        /* One dummy byte (Nwr), data start token 0xfe, 512 data bytes, 2 dummy CRC bytes. */
        if (
            !sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, NULL)
            || !sifive_spi_xfer_byte(&dev->spi, ops, SD_TOKEN_START_BLOCK, NULL)
        ) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (!sifive_spi_xfer_buf(&dev->spi, ops, sec, NULL, BLK_SECTOR_SIZE)) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (
            !sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, NULL)
            || !sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, NULL)
            || !sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, &resp)
        ) {
            sd_end_tx(dev, ops);
            return false;
        }
        if ((resp & SD_DATA_RESP_MASK) != SD_DATA_RESP_ACCEPTED) {
            sd_end_tx(dev, ops);
            return false;
        }
        if (!sd_wait_not_busy(dev, ops)) {
            sd_end_tx(dev, ops);
            return false;
        }
        sd_end_tx(dev, ops);
    }
    return true;
}

bool sd_spi_flush(
    struct sd_spi_device *dev,
    const struct spi_mmio_ops *ops
)
{
    uint8_t r1 = 0xffU;
    uint8_t r2 = 0xffU;

    if (dev == NULL || !dev->initialized || ops == NULL) {
        return false;
    }
    sifive_spi_cs_assert(&dev->spi, ops);
    if (!sd_wait_ready(dev, ops)) {
        sd_end_tx(dev, ops);
        return false;
    }
    if (
        !sd_send_cmd_raw(dev, ops, SD_CMD_SEND_STATUS, 0U, &r1)
        || !sifive_spi_xfer_byte(&dev->spi, ops, 0xffU, &r2)
    ) {
        sd_end_tx(dev, ops);
        return false;
    }
    sd_end_tx(dev, ops);
    return r1 == 0U && r2 == 0U;
}
