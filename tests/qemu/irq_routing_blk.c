#include "lib/runtime/raw_syscall.h"
#include "lib/virtio/virtio_blk.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "micros/blk.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/device_control.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "micros/tty.h"
#include "tests/qemu/irq_routing_protocol.h"

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static uint8_t blk_dma_raw[sizeof(struct micros_virtio_blk_dma) + MICROS_VIRTIO_DMA_PAGE_SIZE];
static struct micros_virtio_blk_dma *blk_dma;
static struct micros_virtio_dma_region blk_dma_region;
static struct micros_virtio_mmio_ops blk_mmio_ops;
static struct micros_virtio_blk_device blk_dev;
static uint8_t sector_buf[MICROS_BLK_SECTOR_SIZE];
static uint32_t blk_irq_source;
static micros_irq_hook_t blk_hook;
static uint64_t latched_irq_events;
static uint32_t irq_notify_count;
static volatile uint64_t blk_irq_data = UINT64_C(0x424c4b4952510001);

static void clear_bytes(void *dst, size_t n)
{
    uint8_t *p = dst;

    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

static void copy_bytes(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < n; ++i) {
        d[i] = s[i];
    }
}

static void write_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void write_u64_le(uint8_t *p, uint64_t v)
{
    for (size_t i = 0; i < 8; ++i) {
        p[i] = (uint8_t)(v >> (i * 8));
    }
}

static uint64_t read_u64_le(const uint8_t *p)
{
    uint64_t v = 0;

    for (size_t i = 0; i < 8; ++i) {
        v |= (uint64_t)p[i] << (i * 8);
    }
    return v;
}

static bool send_ready(void)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    write_u32_le(&msg.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[4], MICROS_IRQ_TEST_BLK_SERVICE_ID);
    write_u32_le(&msg.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
        == MICROS_SYSCALL_ABI_OK
        && msg.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK;
}

static bool probe_blk_device(void)
{
    struct micros_device_slot_snapshot snap;

    clear_bytes(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    for (uint32_t rev = snap.slot_count; rev > 0U; --rev) {
        uint32_t slot = rev - 1U;
        const struct micros_device_slot_entry *entry = &snap.slots[slot];
        struct micros_device_mmio_map_request req;
        uint64_t va = 0U;
        uint32_t magic;
        uint32_t version;
        uint32_t dev_id;

        if (
            entry->bus_kind != MICROS_DEVICE_BUS_VIRTIO_MMIO
            || (entry->flags & MICROS_DEVICE_SLOT_FLAG_CLAIMED) != 0U
        ) {
            continue;
        }
        clear_bytes(&req, sizeof(req));
        req.version = MICROS_DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        req.quiesce_offset = MICROS_DEVICE_QUIESCE_NONE;
        if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
            continue;
        }
        magic = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE);
        version = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_VERSION);
        dev_id = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_DEVICE_ID);
        (void)micros_runtime_device_mmio_unmap(va);

        if (
            magic != MICROS_VIRTIO_MMIO_MAGIC
            || version != MICROS_VIRTIO_MMIO_VERSION_MODERN
            || dev_id != MICROS_VIRTIO_DEVICE_ID_BLOCK
        ) {
            continue;
        }
        req.quiesce_offset = MICROS_VIRTIO_MMIO_REG_STATUS;
        req.quiesce_value = 0U;
        va = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
            continue;
        }
        blk_dma = (struct micros_virtio_blk_dma *)micros_virtio_align_page(blk_dma_raw);
        clear_bytes(&blk_dma_region, sizeof(blk_dma_region));
        blk_dma_region.va_base = (uintptr_t)blk_dma;
        blk_dma_region.page_count = sizeof(*blk_dma) / MICROS_VIRTIO_DMA_PAGE_SIZE;
        if (
            micros_runtime_device_dma_pin(
                blk_dma_region.va_base, blk_dma_region.page_count, blk_dma_region.pas
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_device_mmio_unmap(va);
            return false;
        }
        blk_mmio_ops = micros_virtio_user_make_ops(&blk_dma_region);
        if (
            micros_virtio_blk_init_mapped(
                &blk_dev, blk_dma, &blk_mmio_ops, (uintptr_t)va, slot, entry->irq_source
            )
        ) {
            blk_irq_source = blk_dev.irq_source;
            return true;
        }
        (void)micros_runtime_device_mmio_unmap(va);
        (void)micros_runtime_device_dma_unpin(blk_dma_region.va_base, blk_dma_region.page_count);
    }
    return false;
}

static int32_t handle_init(void)
{
    micros_irq_hook_t bad_hook = 0;

    if (!probe_blk_device()) {
        return -101;
    }
    if (blk_irq_source < 1U || blk_irq_source > 8U) {
        return -103;
    }

    /* Seed LBA 0 and LBA 1 with distinct deterministic patterns via sync write. */
    for (uint64_t lba = 0; lba < 2; ++lba) {
        for (uint32_t i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
            blk_dma->bounce[i] = micros_irq_test_sector_byte(lba, i);
        }
        if (
            !micros_virtio_blk_transfer(
                &blk_dev, &blk_mmio_ops, MICROS_BLK_TRANSFER_WRITE, lba, 1U
            )
        ) {
            return -104;
        }
    }

    /* Negative authority & argument checks on IRQ_CONTROL */
    if (micros_runtime_irq_register(9U, MICROS_IRQ_FLAG_SHARED,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return -105;
    }
    if (micros_runtime_irq_register(MICROS_TTY_UART_IRQ_SOURCE, MICROS_IRQ_FLAG_SHARED,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return -106;
    }
    if (micros_runtime_irq_register(blk_irq_source,
                                    MICROS_IRQ_FLAG_SHARED | MICROS_IRQ_FLAG_EXCLUSIVE,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != MICROS_SYSCALL_ABI_ARGUMENT) {
        return -107;
    }
    if (micros_runtime_irq_register(blk_irq_source, MICROS_IRQ_FLAG_SHARED,
                                    UINT64_C(1) << 3, &bad_hook)
            != MICROS_SYSCALL_ABI_ARGUMENT) {
        return -108;
    }

    /* Register shared hook on real VirtIO-MMIO PLIC source */
    if (micros_runtime_irq_register(blk_irq_source, MICROS_IRQ_FLAG_SHARED,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &blk_hook)
            != MICROS_SYSCALL_ABI_OK || blk_hook == MICROS_IRQ_HOOK_NONE) {
        return -109;
    }
    return 0;
}

static int32_t handle_submit_read(uint64_t lba)
{
    latched_irq_events = 0;
    if (!micros_virtio_blk_submit_read(&blk_dev, &blk_mmio_ops, lba, 1U)) {
        return -201;
    }
    return 0;
}

static int32_t handle_drain_reenable(uint64_t lba)
{
    uint32_t completed_sectors = 0U;

    if ((latched_irq_events & MICROS_IRQ_TEST_BLK_NOTIFY_BIT) == 0) {
        return -301;
    }
    latched_irq_events &= ~MICROS_IRQ_TEST_BLK_NOTIFY_BIT;
    clear_bytes(sector_buf, sizeof(sector_buf));
    if (
        micros_virtio_blk_complete_read(&blk_dev, &blk_mmio_ops, &completed_sectors)
            != MICROS_VIRTIO_BLK_ASYNC_OK
        || completed_sectors != 1U
    ) {
        return -302;
    }
    copy_bytes(sector_buf, blk_dma->bounce, MICROS_BLK_SECTOR_SIZE);
    for (uint32_t i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
        if (sector_buf[i] != micros_irq_test_sector_byte(lba, i)) {
            return -303;
        }
    }
    if (micros_runtime_irq_reenable(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -304;
    }
    /* Double reenable must fail with STATE */
    if (micros_runtime_irq_reenable(blk_hook) != MICROS_SYSCALL_ABI_STATE) {
        return -305;
    }
    return 0;
}

static int32_t handle_teardown(void)
{
    if (micros_runtime_irq_mask(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -401;
    }
    if (micros_runtime_irq_mask(blk_hook) != MICROS_SYSCALL_ABI_STATE) {
        return -402;
    }
    if (micros_runtime_irq_reenable(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -403;
    }
    if (micros_runtime_irq_unregister(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -404;
    }
    if (micros_runtime_irq_unregister(blk_hook) != MICROS_SYSCALL_ABI_STATE) {
        return -405;
    }
    return 0;
}

void micros_service_main(void)
{
    if (blk_irq_data != UINT64_C(0x424c4b4952510001) || !send_ready()) {
        __builtin_trap();
    }
    for (;;) {
        struct micros_ipc_message req;
        struct micros_ipc_message rep;
        int32_t rc = -999;

        clear_bytes(&req, sizeof(req));
        if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &req) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (req.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            uint64_t ev = read_u64_le(&req.payload[0]);

            if ((ev & MICROS_IRQ_TEST_BLK_NOTIFY_BIT) != 0) {
                latched_irq_events |= ev;
                ++irq_notify_count;
            }
            continue;
        }
        clear_bytes(&rep, sizeof(rep));
        rep.type = MICROS_IRQ_MSG_REPLY;
        if (req.type == MICROS_IRQ_MSG_BLK_INIT) {
            rc = handle_init();
            write_u32_le(&rep.payload[4], blk_irq_source);
            write_u64_le(&rep.payload[8], blk_hook);
        } else if (req.type == MICROS_IRQ_MSG_BLK_SUBMIT_READ) {
            rc = handle_submit_read(read_u64_le(&req.payload[0]));
        } else if (req.type == MICROS_IRQ_MSG_BLK_DRAIN_REENABLE) {
            rc = handle_drain_reenable(read_u64_le(&req.payload[0]));
            write_u32_le(&rep.payload[4], irq_notify_count);
        } else if (req.type == MICROS_IRQ_MSG_BLK_TEARDOWN) {
            rc = handle_teardown();
        }
        write_u32_le(&rep.payload[0], (uint32_t)rc);
        if (micros_runtime_reply(req.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
    }
}
