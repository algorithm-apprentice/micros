#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/platform/platform_control_core.h"
#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/platform_info.h"

struct mock_virtio_slot {
    uintptr_t base;
    uint32_t magic;
    uint32_t version;
    uint32_t device_id;
    uint32_t vendor_id;
    uint32_t features_lo;
    uint32_t features_hi;
    uint32_t device_features_sel;
    uint32_t driver_features_sel;
    uint32_t driver_features_lo;
    uint32_t driver_features_hi;
    uint32_t status;
    uint32_t queue_sel;
    uint32_t queue_num_max;
    uint32_t queue_num;
    uint32_t queue_ready;
    uint32_t interrupt_status;
    uint32_t isr_acks;
    uint32_t resets;
    uint32_t config_gen;
    uint32_t tear_config_once;
    uint32_t config_len;
    uint8_t config[64];
    bool reject_features_ok;
    bool timeout_notify;
    bool bad_used_id;
    bool zero_used_len;
    bool oversize_used_len;

    uint64_t desc_pa;
    uint64_t avail_pa;
    uint64_t used_pa;

    /* RNG mock state */
    uint8_t rng_seed;
    uint32_t rng_chunk_sizes[4];
    size_t rng_chunk_cursor;

    /* 9P mock state */
    uint8_t p9_last_tx[MICROS_P9_MAX_MESSAGE_SIZE];
    uint32_t p9_last_tx_len;
    uint8_t p9_reply[MICROS_P9_MAX_MESSAGE_SIZE];
    uint32_t p9_reply_len;

    /* BLK mock state */
    uint8_t *blk_backing;
    uint64_t blk_sectors;
    uint32_t blk_flushes;
};

struct mock_virtio_bus {
    struct mock_virtio_slot slots[MICROS_FDT_MAX_VIRTIO_SLOTS];
    size_t count;
};

static struct mock_virtio_slot *find_slot(struct mock_virtio_bus *bus, uintptr_t base)
{
    for (size_t i = 0; i < bus->count; ++i) {
        if (bus->slots[i].base == base) {
            return &bus->slots[i];
        }
    }
    return NULL;
}

static uint8_t mock_read8(void *context, uintptr_t base, uint32_t offset)
{
    struct mock_virtio_bus *bus = context;
    struct mock_virtio_slot *s = find_slot(bus, base);

    if (s == NULL || offset < MICROS_VIRTIO_MMIO_REG_CONFIG) {
        return 0U;
    }
    uint32_t off = offset - MICROS_VIRTIO_MMIO_REG_CONFIG;
    uint32_t limit = s->config_len != 0U ? s->config_len : (uint32_t)sizeof(s->config);

    if (off >= limit || off >= sizeof(s->config)) {
        return 0U;
    }
    return s->config[off];
}

static uint32_t mock_read32(void *context, uintptr_t base, uint32_t offset)
{
    struct mock_virtio_bus *bus = context;
    struct mock_virtio_slot *s = find_slot(bus, base);

    if (s == NULL) {
        return 0U;
    }
    switch (offset) {
    case MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE:
        return s->magic;
    case MICROS_VIRTIO_MMIO_REG_VERSION:
        return s->version;
    case MICROS_VIRTIO_MMIO_REG_DEVICE_ID:
        return s->device_id;
    case MICROS_VIRTIO_MMIO_REG_VENDOR_ID:
        return s->vendor_id;
    case MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES:
        return s->device_features_sel == 0U ? s->features_lo : s->features_hi;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX:
        return s->queue_num_max;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_READY:
        return s->queue_ready;
    case MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS:
        return s->interrupt_status;
    case MICROS_VIRTIO_MMIO_REG_STATUS:
        return s->status;
    case MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION:
        if (s->tear_config_once != 0U) {
            --s->tear_config_once;
            return s->config_gen + 1U;
        }
        return s->config_gen;
    default:
        if (offset >= MICROS_VIRTIO_MMIO_REG_CONFIG) {
            uint32_t off = offset - MICROS_VIRTIO_MMIO_REG_CONFIG;
            uint32_t limit = s->config_len != 0U ? s->config_len : (uint32_t)sizeof(s->config);

            /* Match QEMU virtio-mmio.c: over-reading past config_len returns 0! */
            if (off + 4U > limit || off + 4U > sizeof(s->config)) {
                return 0U;
            }
            return (uint32_t)s->config[off + 0U]
                | ((uint32_t)s->config[off + 1U] << 8)
                | ((uint32_t)s->config[off + 2U] << 16)
                | ((uint32_t)s->config[off + 3U] << 24);
        }
        return 0U;
    }
}

static void mock_handle_rng_notify(struct mock_virtio_slot *s)
{
    struct micros_virtq_desc *descs = (struct micros_virtq_desc *)(uintptr_t)s->desc_pa;
    struct micros_virtio_rng_avail *avail =
        (struct micros_virtio_rng_avail *)(uintptr_t)s->avail_pa;
    struct micros_virtio_rng_used *used =
        (struct micros_virtio_rng_used *)(uintptr_t)s->used_pa;
    uint16_t head;
    uint32_t want;
    uint32_t give;
    uint8_t *buf;

    if (s->timeout_notify) {
        return;
    }
    head = avail->ring[(uint16_t)(avail->idx - 1U) % MICROS_VIRTIO_RNG_QUEUE_SIZE];
    want = descs[head].len;
    buf = (uint8_t *)(uintptr_t)descs[head].addr;

    give = want;
    if (s->rng_chunk_sizes[s->rng_chunk_cursor % 4U] != 0U) {
        uint32_t limit = s->rng_chunk_sizes[s->rng_chunk_cursor % 4U];

        ++s->rng_chunk_cursor;
        if (give > limit) {
            give = limit;
        }
    }
    if (s->zero_used_len) {
        give = 0U;
    } else if (s->oversize_used_len) {
        give = want + 1U;
    } else {
        for (uint32_t i = 0U; i < give; ++i) {
            buf[i] = (uint8_t)(s->rng_seed + i * 3U + 0x11U);
        }
        s->rng_seed = (uint8_t)(s->rng_seed + 0x29U);
    }

    uint16_t slot = used->idx % MICROS_VIRTIO_RNG_QUEUE_SIZE;
    used->ring[slot].id = s->bad_used_id ? 1U : (uint32_t)head;
    used->ring[slot].len = give;
    used->idx = (uint16_t)(used->idx + 1U);
    s->interrupt_status = 1U;
}

static void mock_handle_9p_notify(struct mock_virtio_slot *s)
{
    struct micros_virtq_desc *descs = (struct micros_virtq_desc *)(uintptr_t)s->desc_pa;
    struct micros_virtio_9p_avail *avail =
        (struct micros_virtio_9p_avail *)(uintptr_t)s->avail_pa;
    struct micros_virtio_9p_used *used =
        (struct micros_virtio_9p_used *)(uintptr_t)s->used_pa;
    uint16_t head;
    uint16_t rx_idx;
    const uint8_t *tx;
    uint8_t *rx;
    uint32_t give;

    if (s->timeout_notify) {
        return;
    }
    head = avail->ring[(uint16_t)(avail->idx - 1U) % MICROS_VIRTIO_9P_QUEUE_SIZE];
    if ((descs[head].flags & MICROS_VIRTQ_DESC_F_NEXT) == 0U) {
        return;
    }
    rx_idx = descs[head].next;
    if ((descs[rx_idx].flags & MICROS_VIRTQ_DESC_F_WRITE) == 0U) {
        return;
    }
    tx = (const uint8_t *)(uintptr_t)descs[head].addr;
    rx = (uint8_t *)(uintptr_t)descs[rx_idx].addr;
    s->p9_last_tx_len = descs[head].len;
    memcpy(s->p9_last_tx, tx, descs[head].len);

    give = s->p9_reply_len;
    if (s->zero_used_len) {
        give = 4U; /* < 7 minimum 9P header */
    } else if (s->oversize_used_len) {
        give = descs[rx_idx].len + 1U;
    } else if (give <= descs[rx_idx].len) {
        memcpy(rx, s->p9_reply, give);
    }

    uint16_t slot = used->idx % MICROS_VIRTIO_9P_QUEUE_SIZE;
    used->ring[slot].id = s->bad_used_id ? 3U : (uint32_t)head;
    used->ring[slot].len = give;
    used->idx = (uint16_t)(used->idx + 1U);
    s->interrupt_status = 1U;
}

static void mock_handle_blk_notify(struct mock_virtio_slot *s)
{
    struct micros_virtq_desc *descs = (struct micros_virtq_desc *)(uintptr_t)s->desc_pa;
    struct micros_virtq_avail *avail = (struct micros_virtq_avail *)(uintptr_t)s->avail_pa;
    struct micros_virtq_used *used = (struct micros_virtq_used *)(uintptr_t)s->used_pa;
    uint16_t head;
    const struct micros_virtio_blk_req_header *hdr;
    uint8_t *status_ptr;
    uint8_t status_val = MICROS_VIRTIO_BLK_S_OK;

    if (s->timeout_notify) {
        return;
    }
    head = avail->ring[(uint16_t)(avail->idx - 1U) % MICROS_VIRTIO_BLK_QUEUE_SIZE];
    hdr = (const struct micros_virtio_blk_req_header *)(uintptr_t)descs[head].addr;
    if (hdr->type == MICROS_VIRTIO_BLK_T_FLUSH) {
        uint16_t st_idx = descs[head].next;

        status_ptr = (uint8_t *)(uintptr_t)descs[st_idx].addr;
        ++s->blk_flushes;
        *status_ptr = MICROS_VIRTIO_BLK_S_OK;
    } else {
        uint16_t data_idx = descs[head].next;
        uint16_t st_idx = descs[data_idx].next;
        uint8_t *data = (uint8_t *)(uintptr_t)descs[data_idx].addr;
        uint32_t len = descs[data_idx].len;
        uint64_t byte_off = hdr->sector * MICROS_BLK_SECTOR_SIZE;

        status_ptr = (uint8_t *)(uintptr_t)descs[st_idx].addr;
        if (s->blk_backing == NULL || byte_off + len > s->blk_sectors * MICROS_BLK_SECTOR_SIZE) {
            status_val = MICROS_VIRTIO_BLK_S_IOERR;
        } else if (hdr->type == MICROS_VIRTIO_BLK_T_IN) {
            memcpy(data, s->blk_backing + byte_off, len);
        } else if (hdr->type == MICROS_VIRTIO_BLK_T_OUT) {
            if ((s->features_lo & MICROS_VIRTIO_BLK_F_RO) != 0U) {
                status_val = MICROS_VIRTIO_BLK_S_IOERR;
            } else {
                memcpy(s->blk_backing + byte_off, data, len);
            }
        } else {
            status_val = MICROS_VIRTIO_BLK_S_UNSUPP;
        }
        *status_ptr = status_val;
    }
    uint16_t slot = used->idx % MICROS_VIRTIO_BLK_QUEUE_SIZE;
    used->ring[slot].id = (uint32_t)head;
    used->ring[slot].len = 1U;
    used->idx = (uint16_t)(used->idx + 1U);
    s->interrupt_status = 1U;
}

static void mock_write32(void *context, uintptr_t base, uint32_t offset, uint32_t value)
{
    struct mock_virtio_bus *bus = context;
    struct mock_virtio_slot *s = find_slot(bus, base);

    if (s == NULL) {
        return;
    }
    switch (offset) {
    case MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL:
        s->device_features_sel = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL:
        s->driver_features_sel = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES:
        if (s->driver_features_sel == 0U) {
            s->driver_features_lo = value;
        } else {
            s->driver_features_hi = value;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_SEL:
        s->queue_sel = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NUM:
        s->queue_num = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_READY:
        s->queue_ready = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW:
        s->desc_pa = (s->desc_pa & UINT64_C(0xffffffff00000000)) | (uint64_t)value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH:
        s->desc_pa = (s->desc_pa & UINT64_C(0x00000000ffffffff)) | ((uint64_t)value << 32);
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW:
        s->avail_pa = (s->avail_pa & UINT64_C(0xffffffff00000000)) | (uint64_t)value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH:
        s->avail_pa = (s->avail_pa & UINT64_C(0x00000000ffffffff)) | ((uint64_t)value << 32);
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW:
        s->used_pa = (s->used_pa & UINT64_C(0xffffffff00000000)) | (uint64_t)value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH:
        s->used_pa = (s->used_pa & UINT64_C(0x00000000ffffffff)) | ((uint64_t)value << 32);
        break;
    case MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK:
        s->interrupt_status &= ~value;
        ++s->isr_acks;
        break;
    case MICROS_VIRTIO_MMIO_REG_STATUS:
        if (value == 0U) {
            s->status = 0U;
            s->queue_ready = 0U;
            ++s->resets;
        } else if (s->reject_features_ok && (value & MICROS_VIRTIO_STATUS_FEATURES_OK) != 0U) {
            s->status = value & ~MICROS_VIRTIO_STATUS_FEATURES_OK;
        } else {
            s->status = value;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY:
        if (s->device_id == MICROS_VIRTIO_DEVICE_ID_RNG) {
            mock_handle_rng_notify(s);
        } else if (s->device_id == MICROS_VIRTIO_DEVICE_ID_9P) {
            mock_handle_9p_notify(s);
        } else if (s->device_id == MICROS_VIRTIO_DEVICE_ID_BLOCK) {
            mock_handle_blk_notify(s);
        }
        break;
    default:
        break;
    }
}

static void mock_fence(void *context)
{
    (void)context;
}

static uint64_t mock_virt_to_phys(void *context, const void *ptr)
{
    (void)context;
    return (uint64_t)(uintptr_t)ptr;
}

static void set_9p_tag(struct mock_virtio_slot *s, const char *tag)
{
    size_t len = strlen(tag);

    memset(s->config, 0, sizeof(s->config));
    s->config_len = (uint32_t)(2U + len);
    s->config[0] = (uint8_t)(len & 0xffU);
    s->config[1] = (uint8_t)((len >> 8) & 0xffU);
    memcpy(&s->config[2], tag, len);
}

static bool test_virtio_rng_short_reads_and_fail_closed(void)
{
    struct mock_virtio_bus bus;
    struct micros_virtio_mmio_ops ops = {
        .context = &bus,
        .read8 = mock_read8,
        .read32 = mock_read32,
        .write32 = mock_write32,
        .fence = mock_fence,
        .virt_to_phys = mock_virt_to_phys,
    };
    struct micros_fdt_virtio_slot fdt_slots[2] = {
        {.base = 0x10001000U, .size = 0x1000U, .irq_source = 1U},
        {.base = 0x10002000U, .size = 0x1000U, .irq_source = 2U},
    };
    struct micros_virtio_rng_device dev;
    struct micros_virtio_rng_dma dma;
    uint8_t out[32];

    memset(&bus, 0, sizeof(bus));
    bus.count = 2;
    /* Slot 0: legacy RNG (version 1) -> must be skipped */
    bus.slots[0].base = 0x10001000U;
    bus.slots[0].magic = MICROS_VIRTIO_MMIO_MAGIC;
    bus.slots[0].version = 1U;
    bus.slots[0].device_id = MICROS_VIRTIO_DEVICE_ID_RNG;
    /* Slot 1: modern RNG */
    bus.slots[1].base = 0x10002000U;
    bus.slots[1].magic = MICROS_VIRTIO_MMIO_MAGIC;
    bus.slots[1].version = MICROS_VIRTIO_MMIO_VERSION_MODERN;
    bus.slots[1].device_id = MICROS_VIRTIO_DEVICE_ID_RNG;
    bus.slots[1].features_hi = MICROS_VIRTIO_F_VERSION_1_HI;
    bus.slots[1].queue_num_max = 16U;
    bus.slots[1].rng_seed = 0x42U;
    bus.slots[1].rng_chunk_sizes[0] = 5U;
    bus.slots[1].rng_chunk_sizes[1] = 7U;
    bus.slots[1].rng_chunk_sizes[2] = 4U;
    bus.slots[1].rng_chunk_sizes[3] = 16U;

    if (!micros_virtio_rng_probe_slots(&dev, &dma, &ops, fdt_slots, 2)) {
        return false;
    }
    if (!dev.initialized || dev.slot_index != 1U || dev.irq_source != 2U) {
        return false;
    }
    /* Reject invalid lengths */
    if (micros_virtio_rng_read_bytes(&dev, &ops, out, 0U)
        || micros_virtio_rng_read_bytes(&dev, &ops, out, MICROS_PLATFORM_ENTROPY_MAX_BYTES + 1U)) {
        return false;
    }
    /* Multi-chunk short read: 5 + 7 + 4 = 16 bytes across 3 virtqueue completions */
    memset(out, 0, sizeof(out));
    if (!micros_virtio_rng_read_bytes(&dev, &ops, out, 16U)) {
        return false;
    }
    if (dev.bytes_generated != 16U || bus.slots[1].isr_acks != 3U) {
        return false;
    }
    /* Verify bounce buffer wiped after read */
    for (size_t i = 0; i < sizeof(dma.bounce); ++i) {
        if (dma.bounce[i] != 0U) {
            return false;
        }
    }
    /* Verify non-zero deterministic pattern produced by mock */
    bool any_nonzero = false;
    for (size_t i = 0; i < 16U; ++i) {
        if (out[i] != 0U) {
            any_nonzero = true;
        }
    }
    if (!any_nonzero) {
        return false;
    }
    /* Bad used_len > want must fail closed and reset device */
    bus.slots[1].oversize_used_len = true;
    if (micros_virtio_rng_read_bytes(&dev, &ops, out, 8U)) {
        return false;
    }
    if (dev.initialized || bus.slots[1].status != 0U) {
        return false;
    }
    /* Subsequent read after fail-closed must fail */
    if (micros_virtio_rng_read_bytes(&dev, &ops, out, 8U)) {
        return false;
    }
    return true;
}

static bool test_virtio_9p_tag_and_transact(void)
{
    struct mock_virtio_bus bus;
    struct micros_virtio_mmio_ops ops = {
        .context = &bus,
        .read8 = mock_read8,
        .read32 = mock_read32,
        .write32 = mock_write32,
        .fence = mock_fence,
        .virt_to_phys = mock_virt_to_phys,
    };
    struct micros_fdt_virtio_slot slot = {
        .base = 0x10007000U, .size = 0x1000U, .irq_source = 7U,
    };
    struct micros_virtio_9p_device dev;
    struct micros_virtio_9p_queue_dma qdma;
    struct micros_virtio_9p_bounce bounce;
    uint32_t rx_len = 0U;

    memset(&bus, 0, sizeof(bus));
    bus.count = 1;
    bus.slots[0].base = 0x10007000U;
    bus.slots[0].magic = MICROS_VIRTIO_MMIO_MAGIC;
    bus.slots[0].version = MICROS_VIRTIO_MMIO_VERSION_MODERN;
    bus.slots[0].device_id = MICROS_VIRTIO_DEVICE_ID_9P;
    bus.slots[0].features_lo = MICROS_VIRTIO_9P_F_MOUNT_TAG;
    bus.slots[0].features_hi = MICROS_VIRTIO_F_VERSION_1_HI;
    bus.slots[0].queue_num_max = 16U;
    bus.slots[0].config_gen = 5U;
    bus.slots[0].tear_config_once = 1U;
    set_9p_tag(&bus.slots[0], "hostshare");

    if (!micros_virtio_9p_init_slot(&dev, &qdma, &ops, 0U, 6U, &slot)) {
        return false;
    }
    if (!dev.initialized || dev.info.tag_len != 9U || strcmp(dev.info.tag, "hostshare") != 0
        || dev.info.slot_index != 6U || dev.info.irq_source != 7U) {
        return false;
    }

    /* Prepare a 19-byte mock Tversion request and 19-byte Rversion reply */
    memset(&bounce, 0, sizeof(bounce));
    for (size_t i = 0; i < 19U; ++i) {
        bounce.tx[i] = (uint8_t)(0x50U + i);
        bus.slots[0].p9_reply[i] = (uint8_t)(0xa0U + i);
    }
    bus.slots[0].p9_reply_len = 19U;

    if (!micros_virtio_9p_transact(&dev, &bounce, &ops, 19U, 256U, &rx_len)) {
        return false;
    }
    if (rx_len != 19U || bus.slots[0].p9_last_tx_len != 19U
        || memcmp(bus.slots[0].p9_last_tx, bounce.tx, 19U) != 0
        || memcmp(bounce.rx, bus.slots[0].p9_reply, 19U) != 0
        || bus.slots[0].isr_acks != 1U) {
        return false;
    }

    /* Reject bad tags (slash or empty) */
    set_9p_tag(&bus.slots[0], "bad/tag");
    if (micros_virtio_9p_init_slot(&dev, &qdma, &ops, 0U, 6U, &slot)) {
        return false;
    }
    set_9p_tag(&bus.slots[0], "");
    if (micros_virtio_9p_init_slot(&dev, &qdma, &ops, 0U, 6U, &slot)) {
        return false;
    }

    /* Short reply (< 7 bytes) must fail closed */
    set_9p_tag(&bus.slots[0], "share2");
    if (!micros_virtio_9p_init_slot(&dev, &qdma, &ops, 0U, 6U, &slot)) {
        return false;
    }
    bus.slots[0].zero_used_len = true;
    if (micros_virtio_9p_transact(&dev, &bounce, &ops, 19U, 256U, &rx_len)) {
        return false;
    }
    if (dev.initialized || bus.slots[0].status != 0U) {
        return false;
    }
    return true;
}

static bool test_platform_control_probe_snapshot_and_auth(void)
{
    struct mock_virtio_bus bus;
    struct micros_virtio_mmio_ops ops = {
        .context = &bus,
        .read8 = mock_read8,
        .read32 = mock_read32,
        .write32 = mock_write32,
        .fence = mock_fence,
        .virt_to_phys = mock_virt_to_phys,
    };
    struct micros_platform_info plat;
    struct micros_platform_control_state pc;
    struct micros_virtio_rng_dma rng_dma;
    struct micros_virtio_9p_queue_dma p9_qdmas[MICROS_PLATFORM_MAX_P9_DEVICES];
    struct micros_platform_snapshot snap;
    struct micros_p9_device_info p9_info;

    memset(&bus, 0, sizeof(bus));
    memset(&plat, 0, sizeof(plat));
    plat.from_fdt = true;
    strcpy(plat.model, "riscv-virtio,qemu");
    strcpy(plat.compatible, "riscv-virtio");
    plat.timebase_hz = 10000000U;
    plat.sv39_cpu_count = 4U;
    for (size_t i = 0; i < 4U; ++i) {
        plat.sv39_hart_ids[i] = i;
    }
    plat.uart.kind = MICROS_UART_KIND_NS16550A;
    plat.uart.page_base = 0x10000000U;
    plat.uart.mapped_length = 0x1000U;
    plat.uart.irq_source = 10U;
    plat.uart.reg_io_width = 1U;
    plat.plic.base = 0x0c000000U;
    plat.plic.size = 0x00600000U;
    plat.plic.supervisor_context = 1U;
    plat.plic.source_count = 96U;
    plat.rtc.present = true;
    plat.rtc.base = 0x00101000U;
    plat.rtc.size = 0x1000U;
    plat.rtc.irq_source = 11U;
    plat.virtio_slot_count = 5U;

    bus.count = 5U;
    for (size_t i = 0; i < 5U; ++i) {
        plat.virtio_slots[i].base = 0x10001000U + i * 0x1000U;
        plat.virtio_slots[i].size = 0x1000U;
        plat.virtio_slots[i].irq_source = (uint32_t)(i + 1U);
        bus.slots[i].base = (uintptr_t)plat.virtio_slots[i].base;
        bus.slots[i].magic = MICROS_VIRTIO_MMIO_MAGIC;
        bus.slots[i].version = MICROS_VIRTIO_MMIO_VERSION_MODERN;
        bus.slots[i].vendor_id = 0x554d4551U;
        bus.slots[i].queue_num_max = 16U;
        bus.slots[i].features_hi = MICROS_VIRTIO_F_VERSION_1_HI;
    }
    /* Slot 0: empty (device_id = 0) */
    bus.slots[0].device_id = 0U;
    /* Slot 1: blk (must NOT be reset by platform probe!) */
    bus.slots[1].device_id = MICROS_VIRTIO_DEVICE_ID_BLOCK;
    bus.slots[1].status = 0x77U;
    /* Slot 2: 9p "hostshare" */
    bus.slots[2].device_id = MICROS_VIRTIO_DEVICE_ID_9P;
    bus.slots[2].features_lo = MICROS_VIRTIO_9P_F_MOUNT_TAG;
    set_9p_tag(&bus.slots[2], "hostshare");
    /* Slot 3: rng */
    bus.slots[3].device_id = MICROS_VIRTIO_DEVICE_ID_RNG;
    bus.slots[3].rng_seed = 0x10U;
    /* Slot 4: 9p "src" */
    bus.slots[4].device_id = MICROS_VIRTIO_DEVICE_ID_9P;
    bus.slots[4].features_lo = MICROS_VIRTIO_9P_F_MOUNT_TAG;
    set_9p_tag(&bus.slots[4], "src");

    micros_platform_control_probe_slots(&pc, &rng_dma, p9_qdmas, &ops, &plat);

    /* BLK slot was NOT touched/reset */
    if (bus.slots[1].resets != 0U || bus.slots[1].status != 0x77U) {
        return false;
    }
    if (!pc.probed || !pc.rng.initialized || pc.p9_count != 2U) {
        return false;
    }

    uint8_t entropy[32];
    if (micros_platform_control_read_entropy(&pc, &ops, entropy, sizeof(entropy))
        != MICROS_SYSCALL_ABI_OK) {
        return false;
    }

    if (micros_platform_control_fill_snapshot(&pc, &plat, 0U, 4U, &snap) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    if (
        snap.version != MICROS_PLATFORM_SNAPSHOT_VERSION
        || snap.size != sizeof(snap)
        || (snap.flags & MICROS_PLATFORM_SNAPSHOT_FLAG_FROM_FDT) == 0U
        || (snap.flags & MICROS_PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT) == 0U
        || (snap.flags & MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT) == 0U
        || snap.rng_slot_index != 3U
        || snap.rng_bytes_generated != 32U
        || snap.p9_device_count != 2U
        || snap.virtio_slot_count != 5U
        || snap.virtio_slots[1].device_id != MICROS_VIRTIO_DEVICE_ID_BLOCK
        || (snap.virtio_slots[1].flags & MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND) != 0U
        || strcmp(snap.virtio_slots[2].tag, "hostshare") != 0
        || strcmp(snap.virtio_slots[4].tag, "src") != 0
    ) {
        return false;
    }

    if (micros_platform_control_get_p9_info(&pc, 0U, &p9_info) != MICROS_SYSCALL_ABI_OK
        || strcmp(p9_info.tag, "hostshare") != 0) {
        return false;
    }
    if (micros_platform_control_get_p9_info(&pc, 1U, &p9_info) != MICROS_SYSCALL_ABI_OK
        || strcmp(p9_info.tag, "src") != 0) {
        return false;
    }
    if (micros_platform_control_get_p9_info(&pc, 2U, &p9_info) != MICROS_SYSCALL_ABI_RANGE) {
        return false;
    }
    if (micros_platform_control_validate_p9_transact(&pc, 0U, 6U, 64U)
        != MICROS_SYSCALL_ABI_ARGUMENT
        || micros_platform_control_validate_p9_transact(&pc, 0U, 64U, MICROS_P9_MAX_MESSAGE_SIZE + 1U)
            != MICROS_SYSCALL_ABI_ARGUMENT
        || micros_platform_control_validate_p9_transact(&pc, 0U, 64U, 64U)
            != MICROS_SYSCALL_ABI_OK) {
        return false;
    }

    /* No-RNG platform (e.g. sifive_u): READ_ENTROPY returns STATE explicitly */
    struct micros_platform_control_state no_rng;
    micros_platform_control_reset(&no_rng);
    if (micros_platform_control_read_entropy(&no_rng, &ops, entropy, 16U)
        != MICROS_SYSCALL_ABI_STATE) {
        return false;
    }

    /* Least-privilege authorization test */
    static struct micros_kernel_objects objects;
    static struct micros_endpoint_registry registry;
    struct micros_privilege_profile profiles[3] = {
        {
            .id = MICROS_PRIVILEGE_PROFILE_VFS,
            .name = "VFS",
            .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE,
            .kernel_operations = MICROS_KERNEL_OPERATION_PLATFORM_CONTROL,
        },
        {
            .id = MICROS_PRIVILEGE_PROFILE_APPLICATION,
            .name = "APPLICATION",
            .operations = MICROS_PRIVILEGE_OPERATION_CALL,
            .call_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
            .kernel_operations = MICROS_KERNEL_OPERATION_PLATFORM_CONTROL,
        },
        {
            .id = MICROS_PRIVILEGE_PROFILE_BLK,
            .name = "BLK",
            .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE,
            .kernel_operations = MICROS_KERNEL_OPERATION_BLK_CONTROL,
        },
    };
    struct micros_process_handle p_vfs;
    struct micros_process_handle p_app;
    struct micros_process_handle p_blk;

    memset(&objects, 0, sizeof(objects));
    memset(&registry, 0, sizeof(registry));
    if (micros_kernel_objects_initialize(&objects, 1U, 1U) != MICROS_KERNEL_OBJECT_OK
        || micros_endpoint_registry_initialize(&registry, profiles, 3U) != MICROS_ENDPOINT_OK
        || micros_process_create(&objects, &p_vfs) != MICROS_KERNEL_OBJECT_OK
        || micros_process_create(&objects, &p_app) != MICROS_KERNEL_OBJECT_OK
        || micros_process_create(&objects, &p_blk) != MICROS_KERNEL_OBJECT_OK) {
        return false;
    }
    objects.processes[p_vfs.slot].privilege_profile = MICROS_PRIVILEGE_PROFILE_VFS;
    objects.processes[p_app.slot].privilege_profile = MICROS_PRIVILEGE_PROFILE_APPLICATION;
    objects.processes[p_blk.slot].privilege_profile = MICROS_PRIVILEGE_PROFILE_BLK;

    if (micros_platform_control_authorize(&registry, &objects, p_vfs) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    if (micros_platform_control_authorize(&registry, &objects, p_app)
        != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return false;
    }
    if (micros_platform_control_authorize(&registry, &objects, p_blk)
        != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return false;
    }
    /* VFS without PLATFORM_CONTROL kernel_operations bit -> UNAUTHORIZED */
    profiles[0].kernel_operations = 0U;
    memset(&registry, 0, sizeof(registry));
    if (micros_endpoint_registry_initialize(&registry, profiles, 3U) != MICROS_ENDPOINT_OK) {
        return false;
    }
    if (micros_platform_control_authorize(&registry, &objects, p_vfs)
        != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return false;
    }
    return true;
}

static void set_blk_capacity(struct mock_virtio_slot *s, uint64_t sectors, uint8_t *backing)
{
    s->blk_backing = backing;
    s->blk_sectors = sectors;
    s->config_len = 8U;
    for (uint32_t i = 0U; i < 8U; ++i) {
        s->config[i] = (uint8_t)((sectors >> (i * 8U)) & 0xffU);
    }
}

static bool test_platform_control_multidisk_blk(void)
{
    static struct mock_virtio_bus bus;
    static struct micros_platform_control_state pc;
    static struct micros_virtio_rng_dma rng_dma;
    static struct micros_virtio_9p_queue_dma p9_qdmas[MICROS_PLATFORM_MAX_P9_DEVICES];
    static struct micros_virtio_blk_dma primary_dma;
    static struct micros_virtio_blk_dma sec_dmas[MICROS_PLATFORM_MAX_BLK_DEVICES];
    static uint8_t disk0_img[16 * 512];
    static uint8_t disk1_img[32 * 512];
    static uint8_t disk2_img[24 * 512];
    struct micros_virtio_blk_device primary_dev;
    struct micros_platform_info plat;
    struct micros_platform_blk_info binfo;
    struct micros_platform_snapshot snap;
    struct micros_virtio_mmio_ops ops = {
        .context = &bus,
        .read8 = mock_read8,
        .read32 = mock_read32,
        .write32 = mock_write32,
        .fence = mock_fence,
        .virt_to_phys = mock_virt_to_phys,
    };

    memset(&bus, 0, sizeof(bus));
    memset(&plat, 0, sizeof(plat));
    memset(disk0_img, 0xA0, sizeof(disk0_img));
    memset(disk1_img, 0xB1, sizeof(disk1_img));
    memset(disk2_img, 0xC2, sizeof(disk2_img));

    /* Mirror QEMU virt layout: CLI hd0 -> slot 7, hd1 -> slot 6, hd2(RO) -> slot 5, rng -> slot 4 */
    plat.from_fdt = true;
    plat.virtio_slot_count = 8U;
    bus.count = 8U;
    for (size_t i = 0U; i < 8U; ++i) {
        plat.virtio_slots[i].base = UINT64_C(0x10001000) + (uint64_t)i * UINT64_C(0x1000);
        plat.virtio_slots[i].size = UINT64_C(0x1000);
        plat.virtio_slots[i].irq_source = (uint32_t)i + 1U;
        bus.slots[i].base = (uintptr_t)plat.virtio_slots[i].base;
        bus.slots[i].magic = MICROS_VIRTIO_MMIO_MAGIC;
        bus.slots[i].version = MICROS_VIRTIO_MMIO_VERSION_MODERN;
        bus.slots[i].queue_num_max = 16U;
        bus.slots[i].features_hi = MICROS_VIRTIO_F_VERSION_1_HI;
    }
    bus.slots[4].device_id = MICROS_VIRTIO_DEVICE_ID_RNG;
    bus.slots[5].device_id = MICROS_VIRTIO_DEVICE_ID_BLOCK;
    bus.slots[5].features_lo = MICROS_VIRTIO_BLK_F_RO;
    set_blk_capacity(&bus.slots[5], 24U, disk2_img);
    bus.slots[6].device_id = MICROS_VIRTIO_DEVICE_ID_BLOCK;
    bus.slots[6].features_lo = MICROS_VIRTIO_BLK_F_FLUSH;
    set_blk_capacity(&bus.slots[6], 32U, disk1_img);
    bus.slots[7].device_id = MICROS_VIRTIO_DEVICE_ID_BLOCK;
    bus.slots[7].features_lo = MICROS_VIRTIO_BLK_F_FLUSH;
    set_blk_capacity(&bus.slots[7], 16U, disk0_img);

    /* Boot platform probe touches only RNG, leaving all BLK slots untouched */
    micros_platform_control_probe_slots(&pc, &rng_dma, p9_qdmas, &ops, &plat);
    if (!pc.rng.initialized || bus.slots[5].resets != 0U || bus.slots[6].resets != 0U || bus.slots[7].resets != 0U) {
        return false;
    }

    /* Primary BLK service probes descending -> MUST bind slot 7 (hd0, 16 sectors)! */
    micros_virtio_blk_reset(&primary_dev);
    if (!micros_virtio_blk_probe_and_init_slots(&primary_dev, &primary_dma, &ops, plat.virtio_slots, 8U)) {
        return false;
    }
    if (primary_dev.slot_index != 7U || primary_dev.info.capacity_sectors != 16U) {
        return false;
    }

    /* PLATFORM_CONTROL probes secondary BLK slots excluding primary slot 7 -> binds slot 6 (idx 0) & slot 5 (idx 1) */
    uint32_t hd0_resets_before = bus.slots[7].resets;
    micros_platform_control_probe_blk_slots(&pc, sec_dmas, &ops, &plat, primary_dev.mmio_base);
    if (bus.slots[7].resets != hd0_resets_before || pc.blk_count != 2U) {
        return false;
    }
    if (!micros_platform_control_state_slot_is_bound(&pc, bus.slots[6].base)
        || !micros_platform_control_state_slot_is_bound(&pc, bus.slots[5].base)
        || micros_platform_control_state_slot_is_bound(&pc, bus.slots[7].base)) {
        return false;
    }

    if (micros_platform_control_get_blk_info(&pc, 0U, &binfo) != MICROS_SYSCALL_ABI_OK
        || binfo.slot_index != 6U
        || binfo.capacity_sectors != 32U
        || (binfo.flags & MICROS_PLATFORM_BLK_FLAG_PRIMARY_PRESENT) == 0U
        || (binfo.flags & MICROS_PLATFORM_BLK_FLAG_FLUSH) == 0U
        || (binfo.flags & MICROS_PLATFORM_BLK_FLAG_READ_ONLY) != 0U) {
        return false;
    }
    if (micros_platform_control_get_blk_info(&pc, 1U, &binfo) != MICROS_SYSCALL_ABI_OK
        || binfo.slot_index != 5U
        || binfo.capacity_sectors != 24U
        || (binfo.flags & MICROS_PLATFORM_BLK_FLAG_READ_ONLY) == 0U) {
        return false;
    }
    if (micros_platform_control_get_blk_info(&pc, 2U, &binfo) != MICROS_SYSCALL_ABI_RANGE) {
        return false;
    }

    /* Validation checks: RO write rejected, OOB rejected, valid RW accepted */
    if (micros_platform_control_validate_blk_transfer(&pc, 1U, MICROS_BLK_TRANSFER_WRITE, 0U, 1U)
        != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return false;
    }
    if (micros_platform_control_validate_blk_transfer(&pc, 0U, MICROS_BLK_TRANSFER_READ, 32U, 1U)
        != MICROS_SYSCALL_ABI_RANGE) {
        return false;
    }
    if (micros_platform_control_validate_blk_transfer(&pc, 0U, MICROS_BLK_TRANSFER_WRITE, 2U, 2U)
        != MICROS_SYSCALL_ABI_OK) {
        return false;
    }

    /* Write + Flush + Read-back on secondary disk 0 (slot 6) */
    memset(sec_dmas[0].bounce, 0x5A, 1024U);
    if (!micros_virtio_blk_transfer(&pc.blk_devices[0], &ops, MICROS_BLK_TRANSFER_WRITE, 2U, 2U)) {
        return false;
    }
    if (micros_platform_control_flush_blk(&pc, &ops, 0U) != MICROS_SYSCALL_ABI_OK
        || bus.slots[6].blk_flushes != 1U) {
        return false;
    }
    memset(sec_dmas[0].bounce, 0, 1024U);
    if (!micros_virtio_blk_transfer(&pc.blk_devices[0], &ops, MICROS_BLK_TRANSFER_READ, 2U, 2U)) {
        return false;
    }
    if (sec_dmas[0].bounce[0] != 0x5AU || sec_dmas[0].bounce[1023] != 0x5AU
        || disk1_img[2 * 512] != 0x5AU || disk0_img[0] != 0xA0U) {
        return false;
    }

    /* Snapshot reflects blk_device_count == 2 and bound flags on slots 5 & 6 */
    if (micros_platform_control_fill_snapshot(&pc, &plat, 0U, 1U, &snap) != MICROS_SYSCALL_ABI_OK
        || snap.blk_device_count != 2U
        || (snap.virtio_slots[6].flags & MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND) == 0U
        || (snap.virtio_slots[7].flags & MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND) != 0U) {
        return false;
    }
    return true;
}

int main(void)
{
    if (!test_virtio_rng_short_reads_and_fail_closed()) {
        fprintf(stderr, "FAIL: test_virtio_rng_short_reads_and_fail_closed\n");
        return 1;
    }
    if (!test_virtio_9p_tag_and_transact()) {
        fprintf(stderr, "FAIL: test_virtio_9p_tag_and_transact\n");
        return 1;
    }
    if (!test_platform_control_probe_snapshot_and_auth()) {
        fprintf(stderr, "FAIL: test_platform_control_probe_snapshot_and_auth\n");
        return 1;
    }
    if (!test_platform_control_multidisk_blk()) {
        fprintf(stderr, "FAIL: test_platform_control_multidisk_blk\n");
        return 1;
    }
    printf("virtio-periph: all tests passed\n");
    return 0;
}
