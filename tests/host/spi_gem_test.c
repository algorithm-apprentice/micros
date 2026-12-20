#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/net_hw/cadence_gem.h"
#include "lib/spi/sd_spi.h"
#include "lib/spi/sifive_spi.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

/* ---------- Mock SiFive SPI + SD/MMC Card (SDSC CSDv1 & SDHC CSDv2) ---------- */

enum {
    MOCK_SD_SECTORS = 2048U, /* 1 MiB backing image */
    MOCK_SD_BYTES = MOCK_SD_SECTORS * BLK_SECTOR_SIZE,
    MOCK_SD_RESP_CAP = 600U,
};

enum mock_sd_state {
    MOCK_SD_IDLE_CMD = 0,
    MOCK_SD_CMD_ARGS = 1,
    MOCK_SD_SEND_RESP = 2,
    MOCK_SD_WAIT_WRITE_TOKEN = 3,
    MOCK_SD_RECV_WRITE_DATA = 4,
    MOCK_SD_RECV_WRITE_CRC = 5,
    MOCK_SD_SEND_WRITE_RESP = 6,
    MOCK_SD_BUSY_POLL = 7,
};

struct mock_spi_sd {
    uint32_t sckdiv;
    uint32_t sckmode;
    uint32_t csid;
    uint32_t csdef;
    uint32_t csmode;
    uint32_t fmt;
    uint32_t ie;
    uint8_t rx_fifo[16];
    uint32_t rx_head;
    uint32_t rx_tail;
    uint32_t tx_fifo_cap;
    bool inject_tx_full;

    /* SD card model */
    bool is_sdhc;
    bool in_app_cmd;
    bool ready;
    bool cmd0_fail_once;
    bool inject_write_crc_err;
    uint32_t acmd41_busy_left;
    uint32_t block_len;
    enum mock_sd_state state;
    uint8_t cmd_buf[6];
    uint32_t cmd_pos;
    uint8_t resp_buf[MOCK_SD_RESP_CAP];
    uint32_t resp_len;
    uint32_t resp_pos;
    uint64_t write_sector;
    uint8_t write_buf[BLK_SECTOR_SIZE];
    uint32_t write_pos;
    uint32_t crc_left;
    uint32_t busy_left;
    uint32_t flush_count;
    uint8_t disk[MOCK_SD_BYTES];
};

static void mock_sd_queue_resp(struct mock_spi_sd *m, const uint8_t *bytes, uint32_t len)
{
    if (len > MOCK_SD_RESP_CAP) {
        return;
    }
    memcpy(m->resp_buf, bytes, len);
    m->resp_len = len;
    m->resp_pos = 0U;
    m->state = MOCK_SD_SEND_RESP;
}

static void mock_sd_exec_cmd(struct mock_spi_sd *m)
{
    uint8_t cmd = m->cmd_buf[0] & 0x3fU;
    uint32_t arg = ((uint32_t)m->cmd_buf[1] << 24)
        | ((uint32_t)m->cmd_buf[2] << 16)
        | ((uint32_t)m->cmd_buf[3] << 8)
        | (uint32_t)m->cmd_buf[4];
    uint8_t expect_crc = sd_spi_crc7(m->cmd_buf, 5U);
    uint8_t out[600];

    if (m->cmd_buf[5] != expect_crc) {
        out[0] = 0x08U; /* CRC error */
        mock_sd_queue_resp(m, out, 1U);
        return;
    }

    if (cmd == 0U) {
        if (m->cmd0_fail_once) {
            m->cmd0_fail_once = false;
            out[0] = 0xffU;
            mock_sd_queue_resp(m, out, 1U);
            return;
        }
        m->ready = false;
        m->in_app_cmd = false;
        out[0] = 0x01U;
        mock_sd_queue_resp(m, out, 1U);
        return;
    }
    if (cmd == 8U) {
        out[0] = 0x01U;
        out[1] = 0x00U;
        out[2] = 0x00U;
        out[3] = (uint8_t)((arg >> 8) & 0x0fU);
        out[4] = (uint8_t)(arg & 0xffU);
        mock_sd_queue_resp(m, out, 5U);
        return;
    }
    if (cmd == 55U) {
        m->in_app_cmd = true;
        out[0] = m->ready ? 0x00U : 0x01U;
        mock_sd_queue_resp(m, out, 1U);
        return;
    }
    if (cmd == 41U && m->in_app_cmd) {
        m->in_app_cmd = false;
        if (m->acmd41_busy_left > 0U) {
            --m->acmd41_busy_left;
            out[0] = 0x01U;
        } else {
            m->ready = true;
            out[0] = 0x00U;
        }
        mock_sd_queue_resp(m, out, 1U);
        return;
    }
    m->in_app_cmd = false;

    if (cmd == 58U) {
        /* Exercise both R1=0x00 (SD spec) and R1=0x01 (QEMU ssi-sd quirk). */
        out[0] = m->is_sdhc ? 0x00U : 0x01U;
        out[1] = m->is_sdhc ? 0xc0U : 0x80U; /* bit 31=ready, bit 30=CCS */
        out[2] = 0xffU;
        out[3] = 0x80U;
        out[4] = 0x00U;
        mock_sd_queue_resp(m, out, 5U);
        return;
    }
    if (cmd == 16U) {
        m->block_len = arg;
        out[0] = (arg == BLK_SECTOR_SIZE) ? 0x00U : 0x40U;
        mock_sd_queue_resp(m, out, 1U);
        return;
    }
    if (cmd == 9U) {
        /* R1=0x00, 0xff delay, 0xfe token, 16B CSD, 2B CRC */
        uint32_t p = 0U;

        memset(out, 0, 21U);
        out[p++] = 0x00U;
        out[p++] = 0xffU;
        out[p++] = 0xfeU;
        if (m->is_sdhc) {
            /* CSD v2.0: (C_SIZE + 1) * 1024 = 2048 -> C_SIZE = 1 */
            out[p + 0U] = 0x40U;
            out[p + 9U] = 1U;
        } else {
            /* CSD v1.0: READ_BL_LEN=9 (512B), C_SIZE_MULT=7 (512x), C_SIZE=3 -> 4*512 = 2048 sectors */
            uint32_t c_size = 3U;
            uint32_t c_size_mult = 7U;

            out[p + 0U] = 0x00U;
            out[p + 5U] = 9U;
            out[p + 6U] = (uint8_t)((c_size >> 10) & 0x03U);
            out[p + 7U] = (uint8_t)((c_size >> 2) & 0xffU);
            out[p + 8U] = (uint8_t)((c_size & 0x03U) << 6);
            out[p + 9U] = (uint8_t)((c_size_mult >> 1) & 0x03U);
            out[p + 10U] = (uint8_t)((c_size_mult & 0x01U) << 7);
        }
        p += 16U;
        out[p++] = 0xaaU;
        out[p++] = 0x55U;
        mock_sd_queue_resp(m, out, p);
        return;
    }
    if (cmd == 13U) {
        ++m->flush_count;
        out[0] = 0x00U;
        out[1] = 0x00U;
        mock_sd_queue_resp(m, out, 2U);
        return;
    }
    if (cmd == 17U) {
        uint64_t sec = m->is_sdhc ? (uint64_t)arg : ((uint64_t)arg / BLK_SECTOR_SIZE);

        if ((!m->is_sdhc && (arg % BLK_SECTOR_SIZE) != 0U) || sec >= MOCK_SD_SECTORS) {
            out[0] = 0x40U;
            mock_sd_queue_resp(m, out, 1U);
            return;
        }
        out[0] = 0x00U;
        out[1] = 0xffU;
        out[2] = 0xfeU;
        memcpy(&out[3], m->disk + sec * BLK_SECTOR_SIZE, BLK_SECTOR_SIZE);
        out[3 + BLK_SECTOR_SIZE] = 0x11U;
        out[4 + BLK_SECTOR_SIZE] = 0x22U;
        mock_sd_queue_resp(m, out, 5U + BLK_SECTOR_SIZE);
        return;
    }
    if (cmd == 24U) {
        uint64_t sec = m->is_sdhc ? (uint64_t)arg : ((uint64_t)arg / BLK_SECTOR_SIZE);

        if ((!m->is_sdhc && (arg % BLK_SECTOR_SIZE) != 0U) || sec >= MOCK_SD_SECTORS) {
            out[0] = 0x40U;
            mock_sd_queue_resp(m, out, 1U);
            return;
        }
        m->write_sector = sec;
        out[0] = 0x00U;
        mock_sd_queue_resp(m, out, 1U);
        return;
    }
    out[0] = 0x04U; /* Illegal command */
    mock_sd_queue_resp(m, out, 1U);
}

static uint8_t mock_sd_xfer_byte(struct mock_spi_sd *m, uint8_t tx)
{
    if (m->csmode == SIFIVE_SPI_CSMODE_OFF) {
        m->state = MOCK_SD_IDLE_CMD;
        m->cmd_pos = 0U;
        return 0xffU;
    }
    switch (m->state) {
    case MOCK_SD_IDLE_CMD:
        if ((tx & 0xc0U) == 0x40U) {
            m->cmd_buf[0] = tx;
            m->cmd_pos = 1U;
            m->state = MOCK_SD_CMD_ARGS;
        }
        return 0xffU;
    case MOCK_SD_CMD_ARGS:
        m->cmd_buf[m->cmd_pos++] = tx;
        if (m->cmd_pos == 6U) {
            mock_sd_exec_cmd(m);
        }
        return 0xffU;
    case MOCK_SD_SEND_RESP: {
        uint8_t out = m->resp_buf[m->resp_pos++];

        if (m->resp_pos >= m->resp_len) {
            if ((m->cmd_buf[0] & 0x3fU) == 24U && m->resp_buf[0] == 0x00U) {
                m->state = MOCK_SD_WAIT_WRITE_TOKEN;
            } else {
                m->state = MOCK_SD_IDLE_CMD;
            }
        }
        return out;
    }
    case MOCK_SD_WAIT_WRITE_TOKEN:
        if (tx == 0xfeU) {
            m->write_pos = 0U;
            m->state = MOCK_SD_RECV_WRITE_DATA;
        }
        return 0xffU;
    case MOCK_SD_RECV_WRITE_DATA:
        m->write_buf[m->write_pos++] = tx;
        if (m->write_pos == BLK_SECTOR_SIZE) {
            m->crc_left = 2U;
            m->state = MOCK_SD_RECV_WRITE_CRC;
        }
        return 0xffU;
    case MOCK_SD_RECV_WRITE_CRC:
        --m->crc_left;
        if (m->crc_left == 0U) {
            m->state = MOCK_SD_SEND_WRITE_RESP;
        }
        return 0xffU;
    case MOCK_SD_SEND_WRITE_RESP:
        if (m->inject_write_crc_err) {
            m->state = MOCK_SD_IDLE_CMD;
            return 0x0bU; /* CRC rejected */
        }
        memcpy(m->disk + m->write_sector * BLK_SECTOR_SIZE, m->write_buf, BLK_SECTOR_SIZE);
        m->busy_left = 3U;
        m->state = MOCK_SD_BUSY_POLL;
        return 0x05U; /* Data accepted */
    case MOCK_SD_BUSY_POLL:
        if (m->busy_left > 0U) {
            --m->busy_left;
            return 0x00U;
        }
        m->state = MOCK_SD_IDLE_CMD;
        return 0xffU;
    }
    return 0xffU;
}

static uint32_t mock_spi_r32(void *ctx, uintptr_t base, uint32_t off)
{
    struct mock_spi_sd *m = ctx;

    (void)base;
    switch (off) {
    case SIFIVE_SPI_REG_SCKDIV: return m->sckdiv;
    case SIFIVE_SPI_REG_SCKMODE: return m->sckmode;
    case SIFIVE_SPI_REG_CSID: return m->csid;
    case SIFIVE_SPI_REG_CSDEF: return m->csdef;
    case SIFIVE_SPI_REG_CSMODE: return m->csmode;
    case SIFIVE_SPI_REG_FMT: return m->fmt;
    case SIFIVE_SPI_REG_IE: return m->ie;
    case SIFIVE_SPI_REG_TXDATA: {
        uint32_t queued = (m->rx_tail - m->rx_head) & 15U;

        if (m->inject_tx_full || (m->tx_fifo_cap != 0U && queued >= m->tx_fifo_cap)) {
            return SIFIVE_SPI_TXDATA_FULL;
        }
        return 0U;
    }
    case SIFIVE_SPI_REG_RXDATA:
        if (m->rx_head == m->rx_tail) {
            return SIFIVE_SPI_RXDATA_EMPTY;
        }
        {
            uint8_t b = m->rx_fifo[m->rx_head];

            m->rx_head = (m->rx_head + 1U) % 16U;
            return (uint32_t)b;
        }
    default: return 0U;
    }
}

static void mock_spi_w32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct mock_spi_sd *m = ctx;

    (void)base;
    switch (off) {
    case SIFIVE_SPI_REG_SCKDIV: m->sckdiv = val; break;
    case SIFIVE_SPI_REG_SCKMODE: m->sckmode = val; break;
    case SIFIVE_SPI_REG_CSID: m->csid = val; break;
    case SIFIVE_SPI_REG_CSDEF: m->csdef = val; break;
    case SIFIVE_SPI_REG_CSMODE:
        m->csmode = val;
        if (val == SIFIVE_SPI_CSMODE_OFF) {
            m->state = MOCK_SD_IDLE_CMD;
            m->cmd_pos = 0U;
        }
        break;
    case SIFIVE_SPI_REG_FMT: m->fmt = val; break;
    case SIFIVE_SPI_REG_IE: m->ie = val; break;
    case SIFIVE_SPI_REG_TXDATA: {
        uint8_t rx = mock_sd_xfer_byte(m, (uint8_t)(val & 0xffU));

        m->rx_fifo[m->rx_tail] = rx;
        m->rx_tail = (m->rx_tail + 1U) % 16U;
        break;
    }
    default: break;
    }
}

static void mock_fence(void *ctx)
{
    (void)ctx;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static bool run_sd_spi_suite(bool is_sdhc)
{
    static struct mock_spi_sd mock;
    struct sd_spi_device dev;
    struct spi_mmio_ops ops = {
        .context = &mock,
        .read32 = mock_spi_r32,
        .write32 = mock_spi_w32,
        .fence = mock_fence,
    };
    uint8_t wr[BLK_MAX_TRANSFER_SECTORS * BLK_SECTOR_SIZE];
    uint8_t rd[BLK_MAX_TRANSFER_SECTORS * BLK_SECTOR_SIZE];

    memset(&mock, 0, sizeof(mock));
    mock.is_sdhc = is_sdhc;
    mock.csdef = 0x0eU; /* sibling active-low chip selects 1..3 must be preserved */
    mock.cmd0_fail_once = true; /* verify warm-restart CMD0 retry */
    mock.acmd41_busy_left = 3U;
    /* Pre-fill a stale RX FIFO byte to verify sifive_spi_init drains it. */
    mock.rx_fifo[0] = 0x5aU;
    mock.rx_tail = 1U;

    /* Verify standard SD CRC7 vectors (CMD0=0x95, CMD8(0x1aa)=0x87). */
    {
        const uint8_t cmd0[5] = {0x40U, 0U, 0U, 0U, 0U};
        const uint8_t cmd8[5] = {0x48U, 0U, 0U, 0x01U, 0xaaU};

        CHECK(sd_spi_crc7(cmd0, 5U) == 0x95U);
        CHECK(sd_spi_crc7(cmd8, 5U) == 0x87U);
    }

    CHECK(sd_spi_init(&dev, &ops, 0x10050000U, 0U));
    CHECK(dev.initialized && dev.is_sdhc == is_sdhc);
    CHECK(mock.csdef == 0x0fU);
    CHECK(dev.capacity_sectors == MOCK_SD_SECTORS);
    CHECK(dev.info.version == BLK_DEVICE_INFO_VERSION);
    CHECK(dev.info.capacity_sectors == MOCK_SD_SECTORS);
    CHECK(dev.info.sector_size == BLK_SECTOR_SIZE);
    CHECK(dev.info.max_transfer_sectors == BLK_MAX_TRANSFER_SECTORS);
    CHECK((dev.info.flags & BLK_INFO_FLAG_FLUSH) != 0U);
    CHECK(mock.sckdiv == 10U);
    CHECK(mock.fmt == SIFIVE_SPI_FMT_8BIT_FULLDUPLEX);
    CHECK(is_sdhc || mock.block_len == BLK_SECTOR_SIZE);

    /* Verify sifive_spi_xfer_buf handles len==0 and mid-chunk TX FIFO full throttling. */
    CHECK(sifive_spi_xfer_buf(&dev.spi, &ops, NULL, NULL, 0U));
    memset(wr, 0x3c, BLK_SECTOR_SIZE);
    mock.tx_fifo_cap = 3U;
    CHECK(sd_spi_write(&dev, &ops, 1U, 1U, wr));
    memset(rd, 0, BLK_SECTOR_SIZE);
    CHECK(sd_spi_read(&dev, &ops, 1U, 1U, rd));
    CHECK(memcmp(wr, rd, BLK_SECTOR_SIZE) == 0);
    mock.tx_fifo_cap = 0U;

    /* Multi-sector write + read round-trip across 1, 4, and 8 sectors. */
    const uint32_t counts[3] = {1U, 4U, BLK_MAX_TRANSFER_SECTORS};
    for (size_t ci = 0U; ci < 3U; ++ci) {
        uint32_t sc = counts[ci];
        uint64_t lba = (uint64_t)(ci * 17U + 3U);

        for (size_t i = 0U; i < (size_t)sc * BLK_SECTOR_SIZE; ++i) {
            wr[i] = (uint8_t)((i * 29U + ci * 13U + (is_sdhc ? 7U : 3U)) & 0xffU);
        }
        memset(rd, 0, sizeof(rd));
        CHECK(sd_spi_write(&dev, &ops, lba, sc, wr));
        CHECK(sd_spi_read(&dev, &ops, lba, sc, rd));
        CHECK(memcmp(wr, rd, (size_t)sc * BLK_SECTOR_SIZE) == 0);
    }

    CHECK(sd_spi_flush(&dev, &ops) && mock.flush_count == 1U);

    /* Negative bounds & write CRC error token handling. */
    CHECK(!sd_spi_read(&dev, &ops, MOCK_SD_SECTORS, 1U, rd));
    CHECK(!sd_spi_write(&dev, &ops, 0U, 0U, wr));
    CHECK(!sd_spi_write(&dev, &ops, 0U, BLK_MAX_TRANSFER_SECTORS + 1U, wr));
    mock.inject_write_crc_err = true;
    CHECK(!sd_spi_write(&dev, &ops, 10U, 1U, wr));
    mock.inject_write_crc_err = false;
    CHECK(sd_spi_write(&dev, &ops, 10U, 1U, wr));

    /* Warm restart (RS reincarnation): re-initializing over an already-active card succeeds. */
    CHECK(sd_spi_init(&dev, &ops, 0x10050000U, 0U));
    memset(rd, 0, BLK_SECTOR_SIZE);
    CHECK(sd_spi_read(&dev, &ops, 10U, 1U, rd));
    CHECK(memcmp(wr, rd, BLK_SECTOR_SIZE) == 0);
    return true;
}

/* ---------- Mock Cadence GEM Controller (32-bit & 64-bit DAW64 DMA) ---------- */

struct mock_gem_ctrl {
    bool daw64;
    uint32_t nwctrl;
    uint32_t nwcfg;
    uint32_t dmacfg;
    uint32_t txstatus;
    uint32_t rxstatus;
    uint32_t isr;
    uint32_t imr;
    uint32_t hash_bot;
    uint32_t hash_top;
    uint32_t sab1;
    uint32_t sat1;
    uint64_t rxqbase;
    uint64_t txqbase;
    uint32_t rx_hw_idx;
    uint32_t tx_hw_idx;
    uint32_t nwctrl_rx_kicks;
    bool inject_tx_amba_err;
    bool inject_tx_hresp_err;
    bool inject_tx_stall;
    uint32_t tx_count;
    uint8_t last_tx[NET_ETH_FRAME_MAX];
    size_t last_tx_len;
    struct cadence_gem_dma *dma;
    uint64_t page_pas[CADENCE_GEM_DMA_PAGE_COUNT];
};

static uint8_t *mock_gem_pa_to_ptr(struct mock_gem_ctrl *g, uint64_t pa)
{
    uint8_t *base = (uint8_t *)g->dma;

    for (size_t p = 0U; p < CADENCE_GEM_DMA_PAGE_COUNT; ++p) {
        if (pa >= g->page_pas[p] && pa < g->page_pas[p] + CADENCE_GEM_PAGE_SIZE) {
            return base + p * CADENCE_GEM_PAGE_SIZE + (size_t)(pa - g->page_pas[p]);
        }
    }
    return NULL;
}

static uint64_t mock_gem_virt_to_phys(void *ctx, const void *ptr)
{
    const struct mock_gem_ctrl *g = ctx;
    uintptr_t va = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)g->dma;

    if (va < base || va >= base + sizeof(*g->dma)) {
        return 0U;
    }
    {
        size_t delta = (size_t)(va - base);
        size_t page = delta / CADENCE_GEM_PAGE_SIZE;

        return g->page_pas[page] + (uint64_t)(delta % CADENCE_GEM_PAGE_SIZE);
    }
}

static void mock_gem_run_tx(struct mock_gem_ctrl *g)
{
    uint32_t stride = g->daw64 ? 4U : 2U;
    uint32_t *ring = (uint32_t *)mock_gem_pa_to_ptr(g, g->txqbase);

    if (ring == NULL || (g->nwctrl & GEM_NWCTRL_TXEN) == 0U) {
        return;
    }
    if (g->inject_tx_amba_err) {
        g->txstatus |= GEM_TXSTATUS_AMBA_ERR;
        return;
    }
    if (g->inject_tx_hresp_err) {
        g->txstatus |= GEM_TXSTATUS_HRESP;
        return;
    }
    if (g->inject_tx_stall) {
        return;
    }
    for (uint32_t steps = 0U; steps < CADENCE_GEM_TX_RING_SIZE; ++steps) {
        uint32_t base = g->tx_hw_idx * stride;
        uint32_t word1 = ring[base + 1U];

        if ((word1 & GEM_TXDESC_USED) != 0U) {
            break;
        }
        uint64_t pa = (uint64_t)ring[base + 0U]
            | (g->daw64 ? ((uint64_t)ring[base + 2U] << 32) : 0U);
        uint32_t len = word1 & GEM_TXDESC_LEN_MASK;
        uint8_t *buf = mock_gem_pa_to_ptr(g, pa);

        if (buf != NULL && len <= sizeof(g->last_tx)) {
            memcpy(g->last_tx, buf, len);
            g->last_tx_len = len;
            ++g->tx_count;
        }
        ring[base + 1U] = word1 | GEM_TXDESC_USED;
        if ((word1 & GEM_TXDESC_WRAP) != 0U) {
            g->tx_hw_idx = 0U;
        } else {
            g->tx_hw_idx = (g->tx_hw_idx + 1U) % CADENCE_GEM_TX_RING_SIZE;
        }
        g->txstatus |= GEM_TXSTATUS_TXCMPLT;
    }
}

static bool mock_gem_inject_rx(
    struct mock_gem_ctrl *g,
    const uint8_t *frame,
    size_t len,
    uint32_t extra_flags
)
{
    uint32_t stride = g->daw64 ? 4U : 2U;
    uint32_t *ring = (uint32_t *)mock_gem_pa_to_ptr(g, g->rxqbase);
    uint32_t base = g->rx_hw_idx * stride;
    uint32_t word0;
    uint64_t pa;
    uint8_t *buf;

    if (ring == NULL || (g->nwctrl & GEM_NWCTRL_RXEN) == 0U) {
        return false;
    }
    word0 = ring[base + 0U];
    if ((word0 & GEM_RXDESC_OWN) != 0U) {
        g->rxstatus |= GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR;
        g->isr |= GEM_INT_RXUSED | GEM_INT_RXOVR;
        return false;
    }
    pa = (uint64_t)(word0 & ~UINT32_C(3))
        | (g->daw64 ? ((uint64_t)ring[base + 2U] << 32) : 0U);
    buf = mock_gem_pa_to_ptr(g, pa);
    if (buf == NULL || len > CADENCE_GEM_BUF_SIZE) {
        return false;
    }
    memcpy(buf, frame, len);
    ring[base + 1U] = ((uint32_t)len & GEM_RXDESC_LEN_MASK) | extra_flags;
    ring[base + 0U] = word0 | GEM_RXDESC_OWN;
    if ((word0 & GEM_RXDESC_WRAP) != 0U) {
        g->rx_hw_idx = 0U;
    } else {
        g->rx_hw_idx = (g->rx_hw_idx + 1U) % CADENCE_GEM_RX_RING_SIZE;
    }
    g->rxstatus |= GEM_RXSTATUS_FRMRX;
    g->isr |= GEM_INT_RXCMPLT;
    return true;
}

static uint32_t mock_gem_r32(void *ctx, uintptr_t base, uint32_t off)
{
    const struct mock_gem_ctrl *g = ctx;

    (void)base;
    switch (off) {
    case GEM_REG_NWCTRL: return g->nwctrl;
    case GEM_REG_NWCFG: return g->nwcfg;
    case GEM_REG_DMACFG: return g->dmacfg;
    case GEM_REG_TXSTATUS: return g->txstatus;
    case GEM_REG_RXSTATUS: return g->rxstatus;
    case GEM_REG_ISR: return g->isr;
    case GEM_REG_IMR: return g->imr;
    case GEM_REG_HASH_BOT: return g->hash_bot;
    case GEM_REG_HASH_TOP: return g->hash_top;
    case GEM_REG_SAB1: return g->sab1;
    case GEM_REG_SAT1: return g->sat1;
    case GEM_REG_DCFG6: return g->daw64 ? GEM_DCFG6_DAW64 : 0U;
    default: return 0U;
    }
}

static void mock_gem_w32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct mock_gem_ctrl *g = ctx;

    (void)base;
    switch (off) {
    case GEM_REG_NWCTRL:
        g->nwctrl = val & ~(GEM_NWCTRL_STARTTX | GEM_NWCTRL_CLRSTAT);
        if ((val & (GEM_NWCTRL_RXEN | GEM_NWCTRL_TXEN | GEM_NWCTRL_STARTTX))
            == (GEM_NWCTRL_RXEN | GEM_NWCTRL_TXEN)) {
            ++g->nwctrl_rx_kicks;
        }
        if ((val & GEM_NWCTRL_STARTTX) != 0U) {
            mock_gem_run_tx(g);
        }
        break;
    case GEM_REG_NWCFG: g->nwcfg = val; break;
    case GEM_REG_DMACFG: g->dmacfg = val; break;
    case GEM_REG_TXSTATUS: g->txstatus &= ~val; break;
    case GEM_REG_RXSTATUS: g->rxstatus &= ~val; break;
    case GEM_REG_ISR: g->isr &= ~val; break;
    case GEM_REG_IER: g->imr &= ~val; break;
    case GEM_REG_IDR: g->imr |= val; break;
    case GEM_REG_HASH_BOT: g->hash_bot = val; break;
    case GEM_REG_HASH_TOP: g->hash_top = val; break;
    case GEM_REG_SAB1: g->sab1 = val; break;
    case GEM_REG_SAT1: g->sat1 = val; break;
    case GEM_REG_RXQBASE:
        g->rxqbase = (g->rxqbase & UINT64_C(0xffffffff00000000)) | (uint64_t)val;
        g->rx_hw_idx = 0U;
        break;
    case GEM_REG_RXQBASE_HI:
        g->rxqbase = (g->rxqbase & UINT64_C(0x00000000ffffffff)) | ((uint64_t)val << 32);
        break;
    case GEM_REG_TXQBASE:
        g->txqbase = (g->txqbase & UINT64_C(0xffffffff00000000)) | (uint64_t)val;
        g->tx_hw_idx = 0U;
        break;
    case GEM_REG_TXQBASE_HI:
        g->txqbase = (g->txqbase & UINT64_C(0x00000000ffffffff)) | ((uint64_t)val << 32);
        break;
    default: break;
    }
}

static bool run_gem_suite(bool daw64)
{
    static struct mock_gem_ctrl mock;
    static _Alignas(CADENCE_GEM_PAGE_SIZE) struct cadence_gem_dma dma;
    struct cadence_gem_device dev;
    struct cadence_gem_ops ops = {
        .context = &mock,
        .read32 = mock_gem_r32,
        .write32 = mock_gem_w32,
        .fence = mock_fence,
        .virt_to_phys = mock_gem_virt_to_phys,
    };
    const uint8_t fdt_mac[6] = {0x52U, 0x54U, 0x00U, 0xabU, 0xcdU, 0xefU};
    uint8_t frame[CADENCE_GEM_BUF_SIZE];
    uint8_t rx_out[NET_ETH_FRAME_MAX];
    size_t rx_len = 0U;

    memset(&mock, 0, sizeof(mock));
    mock.daw64 = daw64;
    mock.imr = 0xffffffffU;
    mock.dma = &dma;
    /* Scatter physical DMA frames across non-contiguous addresses (>4 GiB when DAW64=1!). */
    for (size_t p = 0U; p < CADENCE_GEM_DMA_PAGE_COUNT; ++p) {
        uint64_t hi = daw64 ? UINT64_C(0x180000000) : UINT64_C(0x88000000);

        mock.page_pas[p] = hi + (uint64_t)((CADENCE_GEM_DMA_PAGE_COUNT - p) * 11U)
            * CADENCE_GEM_PAGE_SIZE;
    }

    CHECK(cadence_gem_init(&dev, &dma, &ops, 0x10090000U, 53U, fdt_mac, true));
    CHECK(dev.initialized && dev.use_64bit_dma == daw64);
    CHECK(dev.info.version == NET_DEVICE_INFO_VERSION);
    CHECK(dev.info.mtu == NET_MTU_DEFAULT && dev.info.irq_source == 53U);
    CHECK((dev.info.flags & (NET_INFO_FLAG_LINK_UP | NET_INFO_FLAG_HAS_MAC))
          == (NET_INFO_FLAG_LINK_UP | NET_INFO_FLAG_HAS_MAC));
    CHECK(memcmp(dev.info.mac, fdt_mac, 6U) == 0);
    CHECK(mock.sab1 == 0xab005452U && mock.sat1 == 0x0000efcdU);
    CHECK(mock.hash_bot == 0xffffffffU && mock.hash_top == 0xffffffffU);
    CHECK((mock.nwcfg & (GEM_NWCFG_FCS_REMOVE | GEM_NWCFG_MULTI_HASH_EN))
          == (GEM_NWCFG_FCS_REMOVE | GEM_NWCFG_MULTI_HASH_EN));
    CHECK(((mock.dmacfg & GEM_DMACFG_ADDR64) != 0U) == daw64);
    CHECK((mock.nwctrl & (GEM_NWCTRL_RXEN | GEM_NWCTRL_TXEN))
          == (GEM_NWCTRL_RXEN | GEM_NWCTRL_TXEN));

    /* TX short-frame padding (< 60 B -> padded to 60 B) + 20-frame ring wraparound. */
    for (uint32_t i = 0U; i < 20U; ++i) {
        size_t flen = (i == 0U) ? 42U : (size_t)(64U + i * 37U);

        for (size_t b = 0U; b < flen; ++b) {
            frame[b] = (uint8_t)((b + i * 17U) & 0xffU);
        }
        CHECK(cadence_gem_transmit(&dev, &ops, frame, flen));
        CHECK(mock.tx_count == i + 1U);
        CHECK(mock.last_tx_len == (flen < 60U ? 60U : flen));
        CHECK(memcmp(mock.last_tx, frame, flen) == 0);
    }
    CHECK(!cadence_gem_transmit(&dev, &ops, frame, 13U));
    CHECK(!cadence_gem_transmit(&dev, &ops, frame, NET_ETH_FRAME_MAX + 1U));

    /* Empty RX returns EMPTY. */
    CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len) == CADENCE_GEM_RX_EMPTY);

    /* 25-frame RX wraparound across the 16-entry RX ring + IRQ ACK. */
    for (uint32_t i = 0U; i < 25U; ++i) {
        size_t flen = (size_t)(60U + (i * 53U) % 1400U);

        for (size_t b = 0U; b < flen; ++b) {
            frame[b] = (uint8_t)((b * 3U + i * 11U + 0x5aU) & 0xffU);
        }
        CHECK(mock_gem_inject_rx(&mock, frame, flen, GEM_RXDESC_SOF | GEM_RXDESC_EOF));
        CHECK((mock.isr & GEM_INT_RXCMPLT) != 0U);
        cadence_gem_ack_irq(&dev, &ops);
        CHECK(mock.isr == 0U);
        memset(rx_out, 0, sizeof(rx_out));
        rx_len = 0U;
        CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len) == CADENCE_GEM_RX_OK);
        CHECK(rx_len == flen && memcmp(rx_out, frame, flen) == 0);
    }
    CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len) == CADENCE_GEM_RX_EMPTY);

    /* Oversized / fragmented RX descriptor is dropped cleanly and slot is recycled. */
    CHECK(mock_gem_inject_rx(&mock, frame, 1600U, GEM_RXDESC_SOF | GEM_RXDESC_EOF));
    CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len)
          == CADENCE_GEM_RX_TOO_LARGE);
    CHECK(mock_gem_inject_rx(&mock, frame, 64U, GEM_RXDESC_SOF)); /* missing EOF */
    CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len)
          == CADENCE_GEM_RX_TOO_LARGE);
    CHECK(mock_gem_inject_rx(&mock, frame, 64U, GEM_RXDESC_SOF | GEM_RXDESC_EOF));
    CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len) == CADENCE_GEM_RX_OK);
    CHECK(rx_len == 64U);

    /* 17-frame RX ring overflow: ack_irq + per-frame drain must preserve BUFNOTAVAIL/RXOVR
     * until empty-ring recovery clears RXSTATUS and kicks NWCTRL. */
    {
        uint32_t kicks_before = mock.nwctrl_rx_kicks;

        for (uint32_t i = 0U; i < CADENCE_GEM_RX_RING_SIZE; ++i) {
            CHECK(mock_gem_inject_rx(&mock, frame, 64U, GEM_RXDESC_SOF | GEM_RXDESC_EOF));
        }
        CHECK(!mock_gem_inject_rx(&mock, frame, 64U, GEM_RXDESC_SOF | GEM_RXDESC_EOF));
        CHECK((mock.rxstatus & (GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR))
              == (GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR));
        cadence_gem_ack_irq(&dev, &ops);
        CHECK(mock.isr == 0U);
        CHECK((mock.rxstatus & (GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR))
              == (GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR));
        for (uint32_t i = 0U; i < CADENCE_GEM_RX_RING_SIZE; ++i) {
            CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len)
                  == CADENCE_GEM_RX_OK);
            CHECK((mock.rxstatus & (GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR))
                  == (GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR));
        }
        CHECK(cadence_gem_receive(&dev, &ops, rx_out, sizeof(rx_out), &rx_len)
              == CADENCE_GEM_RX_EMPTY);
        CHECK(mock.rxstatus == 0U && mock.nwctrl_rx_kicks == kicks_before + 1U);
    }

    /* TX AMBA_ERR (bit 4) and HRESP (bit 8) fail closed cleanly. */
    mock.inject_tx_amba_err = true;
    CHECK(!cadence_gem_transmit(&dev, &ops, frame, 64U));
    CHECK(!dev.initialized && mock.nwctrl == 0U);
    mock.inject_tx_amba_err = false;
    CHECK(!cadence_gem_transmit(&dev, &ops, frame, 64U));

    /* Re-init without FDT MAC reads back hardware SAB1/SAT1 cleanly, then verify HRESP fault. */
    CHECK(cadence_gem_init(&dev, &dma, &ops, 0x10090000U, 53U, NULL, false));
    CHECK(memcmp(dev.info.mac, fdt_mac, 6U) == 0);
    mock.inject_tx_hresp_err = true;
    CHECK(!cadence_gem_transmit(&dev, &ops, frame, 64U));
    CHECK(!dev.initialized && mock.nwctrl == 0U);
    mock.inject_tx_hresp_err = false;

    /* 32-bit DMA controller rejects physical DMA addresses above 4 GiB cleanly. */
    if (!daw64) {
        mock.page_pas[0] = UINT64_C(0x180000000);
        CHECK(!cadence_gem_init(&dev, &dma, &ops, 0x10090000U, 53U, fdt_mac, true));
    }
    return true;
}

int main(void)
{
    if (
        !run_sd_spi_suite(false)
        || !run_sd_spi_suite(true)
        || !run_gem_suite(false)
        || !run_gem_suite(true)
    ) {
        return EXIT_FAILURE;
    }
    printf("spi_gem_test: PASS\n");
    return EXIT_SUCCESS;
}
