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

static uint8_t blk_dma_raw[sizeof(struct virtio_blk_dma) + VIRTIO_DMA_PAGE_SIZE];
static struct virtio_blk_dma *blk_dma;
static struct virtio_dma_region blk_dma_region;
static struct virtio_mmio_ops blk_mmio_ops;
static struct virtio_blk_device blk_dev;
static uint8_t sector_buf[BLK_SECTOR_SIZE];
static uint32_t blk_irq_source;
static irq_hook_t blk_hook;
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
    struct ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = BOOTSTRAP_MESSAGE_READY;
    write_u32_le(&msg.payload[0], BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[4], IRQ_TEST_BLK_SERVICE_ID);
    write_u32_le(&msg.payload[8], BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
        == SYSCALL_ABI_OK
        && msg.type == BOOTSTRAP_MESSAGE_READY_ACK;
}

static bool probe_blk_device(void)
{
    struct device_slot_snapshot snap;

    clear_bytes(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != SYSCALL_ABI_OK) {
        return false;
    }
    for (uint32_t rev = snap.slot_count; rev > 0U; --rev) {
        uint32_t slot = rev - 1U;
        const struct device_slot_entry *entry = &snap.slots[slot];
        struct device_mmio_map_request req;
        uint64_t va = 0U;
        uint32_t magic;
        uint32_t version;
        uint32_t dev_id;

        if (
            entry->bus_kind != DEVICE_BUS_VIRTIO_MMIO
            || (entry->flags & DEVICE_SLOT_FLAG_CLAIMED) != 0U
        ) {
            continue;
        }
        clear_bytes(&req, sizeof(req));
        req.version = DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        req.quiesce_offset = DEVICE_QUIESCE_NONE;
        if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
            continue;
        }
        magic = virtio_user_mmio_read32(NULL, (uintptr_t)va, VIRTIO_MMIO_REG_MAGIC_VALUE);
        version = virtio_user_mmio_read32(NULL, (uintptr_t)va, VIRTIO_MMIO_REG_VERSION);
        dev_id = virtio_user_mmio_read32(NULL, (uintptr_t)va, VIRTIO_MMIO_REG_DEVICE_ID);
        (void)micros_runtime_device_mmio_unmap(va);

        if (
            magic != VIRTIO_MMIO_MAGIC
            || version != VIRTIO_MMIO_VERSION_MODERN
            || dev_id != VIRTIO_DEVICE_ID_BLOCK
        ) {
            continue;
        }
        req.quiesce_offset = VIRTIO_MMIO_REG_STATUS;
        req.quiesce_value = 0U;
        va = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
            continue;
        }
        blk_dma = (struct virtio_blk_dma *)virtio_align_page(blk_dma_raw);
        clear_bytes(&blk_dma_region, sizeof(blk_dma_region));
        blk_dma_region.va_base = (uintptr_t)blk_dma;
        blk_dma_region.page_count = sizeof(*blk_dma) / VIRTIO_DMA_PAGE_SIZE;
        if (
            micros_runtime_device_dma_pin(
                blk_dma_region.va_base, blk_dma_region.page_count, blk_dma_region.pas
            ) != SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_device_mmio_unmap(va);
            return false;
        }
        blk_mmio_ops = virtio_user_make_ops(&blk_dma_region);
        if (
            virtio_blk_init_mapped(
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

static bool verify_pcie_bus_and_high_irq(void)
{
    struct device_slot_snapshot snap;
    const struct device_slot_entry *ecam = NULL;
    const struct device_slot_entry *mmio = NULL;
    struct device_mmio_map_request req;
    uint64_t va = 0U;
    uint32_t id_reg;
    irq_hook_t pcie_hook = IRQ_HOOK_NONE;
    struct irq_source_info info;

    clear_bytes(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != SYSCALL_ABI_OK) {
        return false;
    }
    for (uint32_t i = 0U; i < snap.slot_count; ++i) {
        if (snap.slots[i].bus_kind == DEVICE_BUS_PCIE_ECAM) {
            ecam = &snap.slots[i];
        } else if (snap.slots[i].bus_kind == DEVICE_BUS_PCIE_MMIO) {
            mmio = &snap.slots[i];
        }
    }
    if (
        ecam == NULL
        || mmio == NULL
        || ecam->physical_base != UINT64_C(0x30000000)
        || ecam->length != UINT64_C(0x10000000)
        || ecam->irq_source != 32U
        || ecam->aux != (32U | (33U << 8) | (34U << 16) | (35U << 24))
        || mmio->physical_base != UINT64_C(0x40000000)
        || mmio->length != UINT64_C(0x40000000)
    ) {
        return false;
    }
    /* Kernel quiesce on ECAM config space must be rejected cleanly. */
    clear_bytes(&req, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = ecam->physical_base;
    req.length = 4096U;
    req.quiesce_offset = 4U;
    req.quiesce_value = 0U;
    if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_ARGUMENT) {
        return false;
    }
    /* Map Bus 0 Dev 0 Fn 0 ECAM config page and read real QEMU PCIe host bridge ID (0x1b36:0x0008). */
    req.quiesce_offset = DEVICE_QUIESCE_NONE;
    va = 0U;
    if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK || va == 0U) {
        return false;
    }
    id_reg = *(const volatile uint32_t *)(uintptr_t)va;
    if (micros_runtime_device_mmio_unmap(va) != SYSCALL_ABI_OK) {
        return false;
    }
    if ((id_reg & 0xffffU) != 0x1b36U || ((id_reg >> 16) & 0xffffU) != 0x0008U) {
        return false;
    }
    /* Verify 64-source IRQ_CONTROL arms real PLIC source 32 (word 1 bit 0) and rejects source 64. */
    if (micros_runtime_irq_register(64U, IRQ_FLAG_SHARED,
                                    IRQ_TEST_BLK_NOTIFY_BIT, &pcie_hook)
            != SYSCALL_ABI_ARGUMENT) {
        return false;
    }
    if (micros_runtime_irq_register(32U, IRQ_FLAG_SHARED,
                                    IRQ_TEST_BLK_NOTIFY_BIT, &pcie_hook)
            != SYSCALL_ABI_OK || pcie_hook == IRQ_HOOK_NONE) {
        return false;
    }
    clear_bytes(&info, sizeof(info));
    if (micros_runtime_irq_query(32U, &info) != SYSCALL_ABI_OK
        || info.source != 32U
        || info.phase != IRQ_SOURCE_ARMED
        || (info.flags & IRQ_INFO_FLAG_PLIC_ENABLED) == 0U) {
        (void)micros_runtime_irq_unregister(pcie_hook);
        return false;
    }
    return micros_runtime_irq_unregister(pcie_hook) == SYSCALL_ABI_OK;
}

static int32_t handle_init(void)
{
    irq_hook_t bad_hook = 0;

    if (!probe_blk_device()) {
        return -101;
    }
    if (!verify_pcie_bus_and_high_irq()) {
        return -102;
    }
    if (blk_irq_source < 1U || blk_irq_source > 8U) {
        return -103;
    }

    /* Seed LBA 0 and LBA 1 with distinct deterministic patterns via sync write. */
    for (uint64_t lba = 0; lba < 2; ++lba) {
        for (uint32_t i = 0; i < BLK_SECTOR_SIZE; ++i) {
            blk_dma->bounce[i] = irq_test_sector_byte(lba, i);
        }
        if (
            !virtio_blk_transfer(
                &blk_dev, &blk_mmio_ops, BLK_TRANSFER_WRITE, lba, 1U
            )
        ) {
            return -104;
        }
    }

    /* Negative authority & argument checks on IRQ_CONTROL */
    if (micros_runtime_irq_register(9U, IRQ_FLAG_SHARED,
                                    IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != SYSCALL_ABI_UNAUTHORIZED) {
        return -105;
    }
    if (micros_runtime_irq_register(TTY_UART_IRQ_SOURCE, IRQ_FLAG_SHARED,
                                    IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != SYSCALL_ABI_UNAUTHORIZED) {
        return -106;
    }
    if (micros_runtime_irq_register(blk_irq_source,
                                    IRQ_FLAG_SHARED | IRQ_FLAG_EXCLUSIVE,
                                    IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != SYSCALL_ABI_ARGUMENT) {
        return -107;
    }
    if (micros_runtime_irq_register(blk_irq_source, IRQ_FLAG_SHARED,
                                    UINT64_C(1) << 3, &bad_hook)
            != SYSCALL_ABI_ARGUMENT) {
        return -108;
    }

    /* Register shared hook on real VirtIO-MMIO PLIC source */
    if (micros_runtime_irq_register(blk_irq_source, IRQ_FLAG_SHARED,
                                    IRQ_TEST_BLK_NOTIFY_BIT, &blk_hook)
            != SYSCALL_ABI_OK || blk_hook == IRQ_HOOK_NONE) {
        return -109;
    }
    return 0;
}

static int32_t handle_submit_read(uint64_t lba)
{
    latched_irq_events = 0;
    if (!virtio_blk_submit_read(&blk_dev, &blk_mmio_ops, lba, 1U)) {
        return -201;
    }
    return 0;
}

static int32_t handle_drain_reenable(uint64_t lba)
{
    uint32_t completed_sectors = 0U;

    if ((latched_irq_events & IRQ_TEST_BLK_NOTIFY_BIT) == 0) {
        return -301;
    }
    latched_irq_events &= ~IRQ_TEST_BLK_NOTIFY_BIT;
    clear_bytes(sector_buf, sizeof(sector_buf));
    if (
        virtio_blk_complete_read(&blk_dev, &blk_mmio_ops, &completed_sectors)
            != VIRTIO_BLK_ASYNC_OK
        || completed_sectors != 1U
    ) {
        return -302;
    }
    copy_bytes(sector_buf, blk_dma->bounce, BLK_SECTOR_SIZE);
    for (uint32_t i = 0; i < BLK_SECTOR_SIZE; ++i) {
        if (sector_buf[i] != irq_test_sector_byte(lba, i)) {
            return -303;
        }
    }
    if (micros_runtime_irq_reenable(blk_hook) != SYSCALL_ABI_OK) {
        return -304;
    }
    /* Double reenable must fail with STATE */
    if (micros_runtime_irq_reenable(blk_hook) != SYSCALL_ABI_STATE) {
        return -305;
    }
    return 0;
}

static int32_t handle_teardown(void)
{
    if (micros_runtime_irq_mask(blk_hook) != SYSCALL_ABI_OK) {
        return -401;
    }
    if (micros_runtime_irq_mask(blk_hook) != SYSCALL_ABI_STATE) {
        return -402;
    }
    if (micros_runtime_irq_reenable(blk_hook) != SYSCALL_ABI_OK) {
        return -403;
    }
    if (micros_runtime_irq_unregister(blk_hook) != SYSCALL_ABI_OK) {
        return -404;
    }
    if (micros_runtime_irq_unregister(blk_hook) != SYSCALL_ABI_STATE) {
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
        struct ipc_message req;
        struct ipc_message rep;
        int32_t rc = -999;

        clear_bytes(&req, sizeof(req));
        if (micros_runtime_receive(ENDPOINT_ANY, &req) != SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (req.type == IPC_TYPE_KERNEL_NOTIFICATION) {
            uint64_t ev = read_u64_le(&req.payload[0]);

            if ((ev & IRQ_TEST_BLK_NOTIFY_BIT) != 0) {
                latched_irq_events |= ev;
                ++irq_notify_count;
            }
            continue;
        }
        clear_bytes(&rep, sizeof(rep));
        rep.type = IRQ_MSG_REPLY;
        if (req.type == IRQ_MSG_BLK_INIT) {
            rc = handle_init();
            write_u32_le(&rep.payload[4], blk_irq_source);
            write_u64_le(&rep.payload[8], blk_hook);
        } else if (req.type == IRQ_MSG_BLK_SUBMIT_READ) {
            rc = handle_submit_read(read_u64_le(&req.payload[0]));
        } else if (req.type == IRQ_MSG_BLK_DRAIN_REENABLE) {
            rc = handle_drain_reenable(read_u64_le(&req.payload[0]));
            write_u32_le(&rep.payload[4], irq_notify_count);
        } else if (req.type == IRQ_MSG_BLK_TEARDOWN) {
            rc = handle_teardown();
        }
        write_u32_le(&rep.payload[0], (uint32_t)rc);
        if (micros_runtime_reply(req.reply_token, &rep) != SYSCALL_ABI_OK) {
            __builtin_trap();
        }
    }
}
