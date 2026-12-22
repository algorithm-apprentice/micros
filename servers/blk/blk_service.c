#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/ahci/ahci.h"
#include "lib/nvme/nvme.h"
#include "lib/pcie/pcie.h"
#include "lib/spi/sd_spi.h"
#include "lib/virtio/virtio_blk.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "micros/blk.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/device_control.h"
#include "micros/ds.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/runtime.h"
#include "servers/blk/blk_core.h"

#ifndef MICROS_BLK_CONFIGURED_SERVICE_ID
#define MICROS_BLK_CONFIGURED_SERVICE_ID UINT32_C(5)
#endif

#ifndef MICROS_BLK_CONFIGURED_DS_SERVICE_ID
#define MICROS_BLK_CONFIGURED_DS_SERVICE_ID UINT32_C(4)
#endif

#define BLK_SERVICE_DATA_MAGIC UINT64_C(0x424c4b5352560001)

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

enum blk_hw_kind {
    BLK_HW_NONE = 0,
    BLK_HW_VIRTIO = 1,
    BLK_HW_NVME = 2,
    BLK_HW_SD_SPI = 3,
    BLK_HW_AHCI = 4,
};

union blk_dma_pool {
    struct virtio_blk_dma virtio;
    struct nvme_dma nvme;
    struct ahci_dma ahci;
};

_Static_assert(
    NVME_DMA_PAGE_COUNT <= VIRTIO_DMA_REGION_MAX_PAGES
        && NVME_DMA_PAGE_COUNT <= DEVICE_DMA_PIN_BATCH_MAX
        && AHCI_DMA_PAGE_COUNT <= VIRTIO_DMA_REGION_MAX_PAGES
        && AHCI_DMA_PAGE_COUNT <= DEVICE_DMA_PIN_BATCH_MAX,
    "NVMe and AHCI DMA page counts must fit blk_dma_region and pin batch"
);

static struct blk_state blk_state;
static volatile uint64_t blk_service_data = BLK_SERVICE_DATA_MAGIC;
static uint8_t blk_ds_key_buffer[DS_KEY_BUFFER_SIZE];
static uint8_t blk_dma_raw[sizeof(union blk_dma_pool) + VIRTIO_DMA_PAGE_SIZE];
static enum blk_hw_kind blk_hw_kind;
static irq_hook_t blk_nvme_msi_handle;
static uint32_t blk_cbom_block_size;
static struct virtio_blk_dma *blk_virtio_dma;
static struct nvme_dma *blk_nvme_dma;
static struct ahci_dma *blk_ahci_dma;
static struct virtio_dma_region blk_dma_region;
static struct virtio_mmio_ops blk_mmio_ops;
static struct nvme_mmio_ops blk_nvme_ops;
static struct ahci_mmio_ops blk_ahci_ops;
static struct spi_mmio_ops blk_spi_ops;
static struct virtio_blk_device blk_virtio_dev;
static struct nvme_device blk_nvme_dev;
static struct ahci_device blk_ahci_dev;
static struct sd_spi_device blk_sd_dev;

static void blk_svc_clear(void *dst, size_t len)
{
    uint8_t *bytes = dst;
    size_t i;

    for (i = 0; i < len; ++i) {
        bytes[i] = 0;
    }
}

static uint32_t blk_svc_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void blk_svc_write_u32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void blk_svc_write_u64_le(uint8_t *b, uint64_t v)
{
    blk_svc_write_u32_le(b, (uint32_t)v);
    blk_svc_write_u32_le(b + 4, (uint32_t)(v >> 32));
}

static bool blk_svc_bytes_zero(const uint8_t *b, size_t len)
{
    size_t i;

    for (i = 0; i < len; ++i) {
        if (b[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool blk_svc_validate_config(bool *reincarnated_out)
{
    size_t i;
    uint64_t flags = micros_bootstrap_service_config.reserved[0];

    if (
        blk_service_data != BLK_SERVICE_DATA_MAGIC
        || micros_bootstrap_service_config.version
            != BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_BLK_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.launcher_endpoint == 0
        || micros_bootstrap_service_config.self_endpoint == 0
        || micros_bootstrap_service_config.service_count
            < MICROS_BLK_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            > BOOTSTRAP_SERVICE_CAPACITY
        || (flags & ~BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U
    ) {
        return false;
    }
    for (i = 0; i < micros_bootstrap_service_config.service_count; ++i) {
        if (
            micros_bootstrap_service_config.services[i].service_id != i + 1
            || micros_bootstrap_service_config.services[i].endpoint == 0
        ) {
            return false;
        }
    }
    if (reincarnated_out != NULL) {
        *reincarnated_out = (flags & BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U;
    }
    return true;
}

static bool blk_svc_send_ready(void)
{
    struct ipc_message message;

    blk_svc_clear(&message, sizeof(message));
    message.type = BOOTSTRAP_MESSAGE_READY;
    blk_svc_write_u32_le(&message.payload[0], BOOTSTRAP_MANIFEST_VERSION);
    blk_svc_write_u32_le(&message.payload[4], MICROS_BLK_CONFIGURED_SERVICE_ID);
    blk_svc_write_u32_le(&message.payload[8], BOOTSTRAP_MANIFEST_VERSION);
    blk_svc_write_u32_le(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    return micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) == SYSCALL_ABI_OK
        && message.source == micros_bootstrap_service_config.launcher_endpoint
        && message.type == BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && blk_svc_read_u32_le(&message.payload[0])
            == BOOTSTRAP_MANIFEST_VERSION
        && blk_svc_read_u32_le(&message.payload[4])
            == MICROS_BLK_CONFIGURED_SERVICE_ID
        && blk_svc_read_u32_le(&message.payload[8])
            == BOOTSTRAP_MANIFEST_VERSION
        && blk_svc_read_u32_le(&message.payload[12]) == 0
        && blk_svc_read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && blk_svc_bytes_zero(&message.payload[20], 28);
}

static bool blk_svc_publish_ds(endpoint_t ds_endpoint)
{
    static const char key[] = "service.blk";
    const size_t key_len = sizeof(key) - 1;
    grant_t key_grant = GRANT_NONE;
    struct ipc_message message;
    size_t i;
    bool ok;

    if (ds_endpoint == ENDPOINT_NONE) {
        return true;
    }
    blk_svc_clear(blk_ds_key_buffer, sizeof(blk_ds_key_buffer));
    for (i = 0; i < key_len; ++i) {
        blk_ds_key_buffer[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            ds_endpoint,
            (uintptr_t)blk_ds_key_buffer,
            key_len,
            GRANT_PERMISSION_READ,
            &key_grant
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    blk_svc_clear(&message, sizeof(message));
    message.type = DS_MESSAGE_PUBLISH;
    blk_svc_write_u32_le(&message.payload[0], DS_PROTOCOL_VERSION);
    blk_svc_write_u32_le(&message.payload[4], DS_TYPE_ENDPOINT);
    blk_svc_write_u32_le(
        &message.payload[8],
        DS_FLAG_PUBLIC | DS_FLAG_OVERWRITE
    );
    blk_svc_write_u32_le(&message.payload[12], key_grant);
    blk_svc_write_u32_le(&message.payload[16], (uint32_t)key_len);
    blk_svc_write_u32_le(&message.payload[20], GRANT_NONE);
    blk_svc_write_u32_le(&message.payload[24], 0);
    blk_svc_write_u32_le(&message.payload[28], ENDPOINT_NONE);
    blk_svc_write_u64_le(
        &message.payload[32],
        (uint64_t)micros_bootstrap_service_config.self_endpoint
    );
    ok = micros_runtime_call(ds_endpoint, &message) == SYSCALL_ABI_OK
        && message.source == ds_endpoint
        && message.type == DS_MESSAGE_RESULT
        && (int32_t)blk_svc_read_u32_le(&message.payload[8]) == DS_RESULT_OK;
    if (micros_runtime_grant_revoke(key_grant) != SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool blk_backend_copy_from_caller(
    void *context,
    endpoint_t caller,
    grant_t grant,
    uint8_t *dst,
    size_t length
)
{
    (void)context;
    return micros_runtime_grant_copy_from(
            caller,
            grant,
            0,
            (uintptr_t)dst,
            length
        ) == SYSCALL_ABI_OK;
}

static bool blk_backend_copy_to_caller(
    void *context,
    endpoint_t caller,
    grant_t grant,
    const uint8_t *src,
    size_t length
)
{
    (void)context;
    return micros_runtime_grant_copy_to(
            caller,
            grant,
            0,
            (uintptr_t)src,
            length
        ) == SYSCALL_ABI_OK;
}

static void blk_svc_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
}

struct blk_pcie_ecam_ctx {
    uint64_t ecam_base;
    uint64_t ecam_size;
    uint8_t bus_start;
    uint64_t mapped_pa;
    uint64_t mapped_va;
};

static void blk_pcie_ecam_close(struct blk_pcie_ecam_ctx *ctx)
{
    if (ctx->mapped_va != 0U) {
        (void)micros_runtime_device_mmio_unmap(ctx->mapped_va);
        ctx->mapped_va = 0U;
        ctx->mapped_pa = 0U;
    }
}

static bool blk_pcie_ecam_map_bdf(
    struct blk_pcie_ecam_ctx *ctx, uint8_t bus, uint8_t dev, uint8_t func
)
{
    uint64_t offset;
    uint64_t page_pa;
    struct device_mmio_map_request req;
    uint64_t va = 0U;

    if (bus < ctx->bus_start) {
        return false;
    }
    offset = ((uint64_t)(bus - ctx->bus_start) << 20)
        | ((uint64_t)dev << 15)
        | ((uint64_t)func << 12);
    if (offset >= ctx->ecam_size || ctx->ecam_size - offset < PCIE_CONFIG_PAGE_SIZE) {
        return false;
    }
    page_pa = ctx->ecam_base + offset;
    if (ctx->mapped_va != 0U && ctx->mapped_pa == page_pa) {
        return true;
    }
    blk_pcie_ecam_close(ctx);
    blk_svc_clear(&req, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = page_pa;
    req.length = PCIE_CONFIG_PAGE_SIZE;
    req.quiesce_offset = DEVICE_QUIESCE_NONE;
    if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK || va == 0U) {
        return false;
    }
    ctx->mapped_pa = page_pa;
    ctx->mapped_va = va;
    return true;
}

static uint32_t blk_pcie_cfg_read32(
    void *context, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg
)
{
    struct blk_pcie_ecam_ctx *ctx = (struct blk_pcie_ecam_ctx *)context;
    uint32_t value;

    if ((reg & 3U) != 0U || reg >= PCIE_CONFIG_PAGE_SIZE) {
        return 0xffffffffU;
    }
    if (!blk_pcie_ecam_map_bdf(ctx, bus, dev, func)) {
        return 0xffffffffU;
    }
    virtio_user_fence(NULL);
    value = *(const volatile uint32_t *)(uintptr_t)(ctx->mapped_va + (uint64_t)reg);
    virtio_user_fence(NULL);
    return value;
}

static void blk_pcie_cfg_write32(
    void *context, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg, uint32_t value
)
{
    struct blk_pcie_ecam_ctx *ctx = (struct blk_pcie_ecam_ctx *)context;

    if ((reg & 3U) != 0U || reg >= PCIE_CONFIG_PAGE_SIZE) {
        return;
    }
    if (!blk_pcie_ecam_map_bdf(ctx, bus, dev, func)) {
        return;
    }
    virtio_user_fence(NULL);
    *(volatile uint32_t *)(uintptr_t)(ctx->mapped_va + (uint64_t)reg) = value;
    virtio_user_fence(NULL);
}

static uint64_t blk_nvme_mmio_read64(void *context, uintptr_t base, uint32_t offset)
{
    (void)context;
    return *(const volatile uint64_t *)(base + (uintptr_t)offset);
}

static void blk_nvme_mmio_write64(void *context, uintptr_t base, uint32_t offset, uint64_t value)
{
    (void)context;
    *(volatile uint64_t *)(base + (uintptr_t)offset) = value;
}

static uint64_t blk_nvme_now_ms(void *ctx)
{
    uint64_t ms = 0U;

    (void)ctx;
    (void)micros_runtime_device_clock_ms(&ms);
    return ms;
}

static void blk_dma_fence(void *ctx)
{
    virtio_user_fence(ctx);
    if (
        blk_cbom_block_size != 0U
        && blk_dma_region.va_base != 0U
        && blk_dma_region.page_count != 0U
    ) {
        (void)micros_runtime_device_dma_sync(
            blk_dma_region.va_base,
            blk_dma_region.page_count * VIRTIO_DMA_PAGE_SIZE,
            DEVICE_DMA_SYNC_BIDIRECTIONAL
        );
    }
}

static bool blk_hw_probe_nvme(
    const struct device_slot_snapshot *snap,
    struct blk_device_info *info_out
)
{
    const struct device_slot_entry *ecam = NULL;
    const struct device_slot_entry *mmio = NULL;
    struct blk_pcie_ecam_ctx ecam_ctx;
    struct pcie_ops p_ops;
    struct pcie_bus_info bus_info;
    struct pcie_device_info nvme_pci;
    struct pcie_msix_cap msix_cap;
    struct irq_msi_info msi_info;
    bool nvme_use_irq = false;
    uint64_t mmio_cursor;
    struct device_mmio_map_request req;
    uint64_t bar_va = 0U;

    for (uint32_t i = 0U; i < snap->slot_count; ++i) {
        if (snap->slots[i].bus_kind == DEVICE_BUS_PCIE_ECAM) {
            ecam = &snap->slots[i];
        } else if (snap->slots[i].bus_kind == DEVICE_BUS_PCIE_MMIO) {
            mmio = &snap->slots[i];
        }
    }
    if (ecam == NULL || mmio == NULL) {
        return false;
    }

    blk_svc_clear(&bus_info, sizeof(bus_info));
    bus_info.ecam_base = ecam->physical_base;
    bus_info.ecam_size = ecam->length;
    bus_info.mmio32_base = mmio->physical_base;
    bus_info.mmio32_size = mmio->length;
    bus_info.bus_start = (uint8_t)(mmio->aux & 0xffU);
    bus_info.bus_end = (uint8_t)((mmio->aux >> 8) & 0xffU);
    bus_info.intx_irqs[0] = ecam->aux & 0xffU;
    bus_info.intx_irqs[1] = (ecam->aux >> 8) & 0xffU;
    bus_info.intx_irqs[2] = (ecam->aux >> 16) & 0xffU;
    bus_info.intx_irqs[3] = (ecam->aux >> 24) & 0xffU;

    blk_svc_clear(&ecam_ctx, sizeof(ecam_ctx));
    ecam_ctx.ecam_base = bus_info.ecam_base;
    ecam_ctx.ecam_size = bus_info.ecam_size;
    ecam_ctx.bus_start = bus_info.bus_start;
    p_ops = (struct pcie_ops){
        .context = &ecam_ctx,
        .cfg_read32 = blk_pcie_cfg_read32,
        .cfg_write32 = blk_pcie_cfg_write32,
    };

    if (!pcie_find_class(
            &p_ops, &bus_info,
            PCIE_CLASS_MASS_STORAGE, PCIE_SUBCLASS_NVM, PCIE_PROGIF_NVME,
            &nvme_pci
        )) {
        blk_pcie_ecam_close(&ecam_ctx);
        return false;
    }
    mmio_cursor = pcie_bdf_mmio32_slot(&bus_info, &nvme_pci);
    if (!pcie_assign_bar0_and_enable(&p_ops, &bus_info, &mmio_cursor, &nvme_pci, true)) {
        blk_pcie_ecam_close(&ecam_ctx);
        return false;
    }
    blk_svc_clear(&msix_cap, sizeof(msix_cap));
    (void)pcie_find_msix(&p_ops, &nvme_pci, &msix_cap);
    blk_pcie_ecam_close(&ecam_ctx);

    /* Map NVMe BAR0 with kernel crash quiesce writing CC=0 to halt DMA on service crash. */
    blk_svc_clear(&req, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = nvme_pci.bar0_base;
    req.length = nvme_pci.bar0_size;
    req.quiesce_offset = NVME_REG_CC;
    req.quiesce_value = 0U;
    if (micros_runtime_device_mmio_map(&req, &bar_va) != SYSCALL_ABI_OK || bar_va == 0U) {
        return false;
    }

    blk_nvme_dma = (struct nvme_dma *)virtio_align_page(blk_dma_raw);
    blk_svc_clear(&blk_dma_region, sizeof(blk_dma_region));
    blk_dma_region.va_base = (uintptr_t)blk_nvme_dma;
    blk_dma_region.page_count = sizeof(*blk_nvme_dma) / VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(
            blk_dma_region.va_base, blk_dma_region.page_count, blk_dma_region.pas
        ) != SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_device_mmio_unmap(bar_va);
        return false;
    }

    /* On RISC-V AIA (APLIC+IMSIC) platforms, bind NVMe vector 0 to a direct per-hart MSI-X. */
    blk_nvme_msi_handle = IRQ_HOOK_NONE;
    if (
        msix_cap.present
        && msix_cap.table_bir == 0U
        && msix_cap.table_offset < nvme_pci.bar0_size
        && nvme_pci.bar0_size - msix_cap.table_offset >= PCIE_MSIX_ENTRY_SIZE
    ) {
        blk_svc_clear(&msi_info, sizeof(msi_info));
        if (
            micros_runtime_irq_alloc_msi(
                IRQ_AFFINITY_AUTO,
                UINT64_C(1) << KERNEL_EVENT_IRQ_SHIFT,
                &msi_info
            ) == SYSCALL_ABI_OK
        ) {
            if (
                pcie_msix_set_enable(&p_ops, &nvme_pci, &msix_cap, true, true)
                && pcie_msix_program_entry(
                    (uintptr_t)bar_va,
                    (size_t)nvme_pci.bar0_size,
                    &msix_cap,
                    0U,
                    msi_info.msi_address,
                    msi_info.msi_data,
                    false
                )
            ) {
                virtio_user_fence(NULL);
                if (pcie_msix_set_enable(&p_ops, &nvme_pci, &msix_cap, true, false)) {
                    blk_nvme_msi_handle = msi_info.handle;
                    nvme_use_irq = true;
                }
            }
            if (!nvme_use_irq) {
                (void)pcie_msix_set_enable(&p_ops, &nvme_pci, &msix_cap, false, false);
                (void)micros_runtime_irq_free_msi(msi_info.handle);
            }
            blk_pcie_ecam_close(&ecam_ctx);
        }
    }

    blk_nvme_ops = (struct nvme_mmio_ops){
        .context = &blk_dma_region,
        .read32 = virtio_user_mmio_read32,
        .write32 = virtio_user_mmio_write32,
        .read64 = blk_nvme_mmio_read64,
        .write64 = blk_nvme_mmio_write64,
        .fence = blk_dma_fence,
        .virt_to_phys = virtio_user_virt_to_phys,
        .now_ms = blk_nvme_now_ms,
    };
    if (
        nvme_init(
            &blk_nvme_dev, blk_nvme_dma, &blk_nvme_ops,
            (uintptr_t)bar_va, (uint32_t)nvme_pci.bar0_size, nvme_pci.irq_source, nvme_use_irq
        )
    ) {
        blk_hw_kind = BLK_HW_NVME;
        *info_out = blk_nvme_dev.info;
        return true;
    }
    if (blk_nvme_msi_handle != IRQ_HOOK_NONE) {
        (void)pcie_msix_set_enable(&p_ops, &nvme_pci, &msix_cap, false, false);
        blk_pcie_ecam_close(&ecam_ctx);
        (void)micros_runtime_irq_free_msi(blk_nvme_msi_handle);
        blk_nvme_msi_handle = IRQ_HOOK_NONE;
    }
    (void)micros_runtime_device_mmio_unmap(bar_va);
    (void)micros_runtime_device_dma_unpin(blk_dma_region.va_base, blk_dma_region.page_count);
    return false;
}

static bool blk_hw_probe_ahci(
    const struct device_slot_snapshot *snap,
    struct blk_device_info *info_out
)
{
    const struct device_slot_entry *ecam = NULL;
    const struct device_slot_entry *mmio = NULL;
    struct blk_pcie_ecam_ctx ecam_ctx;
    struct pcie_ops p_ops;
    struct pcie_bus_info bus_info;
    struct pcie_device_info ahci_pci;
    uint64_t mmio_cursor;
    struct device_mmio_map_request req;
    uint64_t bar_va = 0U;

    for (uint32_t i = 0U; i < snap->slot_count; ++i) {
        if (snap->slots[i].bus_kind == DEVICE_BUS_PCIE_ECAM) {
            ecam = &snap->slots[i];
        } else if (snap->slots[i].bus_kind == DEVICE_BUS_PCIE_MMIO) {
            mmio = &snap->slots[i];
        }
    }
    if (ecam == NULL || mmio == NULL) {
        return false;
    }

    blk_svc_clear(&bus_info, sizeof(bus_info));
    bus_info.ecam_base = ecam->physical_base;
    bus_info.ecam_size = ecam->length;
    bus_info.mmio32_base = mmio->physical_base;
    bus_info.mmio32_size = mmio->length;
    bus_info.bus_start = (uint8_t)(mmio->aux & 0xffU);
    bus_info.bus_end = (uint8_t)((mmio->aux >> 8) & 0xffU);
    bus_info.intx_irqs[0] = ecam->aux & 0xffU;
    bus_info.intx_irqs[1] = (ecam->aux >> 8) & 0xffU;
    bus_info.intx_irqs[2] = (ecam->aux >> 16) & 0xffU;
    bus_info.intx_irqs[3] = (ecam->aux >> 24) & 0xffU;

    blk_svc_clear(&ecam_ctx, sizeof(ecam_ctx));
    ecam_ctx.ecam_base = bus_info.ecam_base;
    ecam_ctx.ecam_size = bus_info.ecam_size;
    ecam_ctx.bus_start = bus_info.bus_start;
    p_ops = (struct pcie_ops){
        .context = &ecam_ctx,
        .cfg_read32 = blk_pcie_cfg_read32,
        .cfg_write32 = blk_pcie_cfg_write32,
    };

    if (!pcie_find_class(
            &p_ops, &bus_info,
            PCIE_CLASS_MASS_STORAGE, PCIE_SUBCLASS_SATA, PCIE_PROGIF_AHCI,
            &ahci_pci
        )) {
        blk_pcie_ecam_close(&ecam_ctx);
        return false;
    }
    mmio_cursor = pcie_bdf_mmio32_slot(&bus_info, &ahci_pci);
    if (!pcie_assign_bar_and_enable(&p_ops, &bus_info, &mmio_cursor, &ahci_pci, 5U, true)) {
        blk_pcie_ecam_close(&ecam_ctx);
        return false;
    }
    blk_pcie_ecam_close(&ecam_ctx);

    /* Map AHCI ABAR (BAR5) with kernel crash quiesce asserting GHC.HR to halt DMA on crash. */
    blk_svc_clear(&req, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = ahci_pci.bar0_base;
    req.length = ahci_pci.bar0_size;
    req.quiesce_offset = AHCI_REG_GHC;
    req.quiesce_value = AHCI_GHC_AE | AHCI_GHC_HR;
    if (micros_runtime_device_mmio_map(&req, &bar_va) != SYSCALL_ABI_OK || bar_va == 0U) {
        return false;
    }

    blk_ahci_dma = (struct ahci_dma *)virtio_align_page(blk_dma_raw);
    blk_svc_clear(&blk_dma_region, sizeof(blk_dma_region));
    blk_dma_region.va_base = (uintptr_t)blk_ahci_dma;
    blk_dma_region.page_count = sizeof(*blk_ahci_dma) / VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(
            blk_dma_region.va_base, blk_dma_region.page_count, blk_dma_region.pas
        ) != SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_device_mmio_unmap(bar_va);
        return false;
    }

    blk_ahci_ops = (struct ahci_mmio_ops){
        .context = &blk_dma_region,
        .read32 = virtio_user_mmio_read32,
        .write32 = virtio_user_mmio_write32,
        .fence = blk_dma_fence,
        .virt_to_phys = virtio_user_virt_to_phys,
        .now_ms = blk_nvme_now_ms,
    };
    if (
        ahci_init(
            &blk_ahci_dev, blk_ahci_dma, &blk_ahci_ops,
            (uintptr_t)bar_va, (uint32_t)ahci_pci.bar0_size, ahci_pci.irq_source
        )
    ) {
        blk_hw_kind = BLK_HW_AHCI;
        *info_out = blk_ahci_dev.info;
        return true;
    }
    (void)micros_runtime_device_mmio_unmap(bar_va);
    (void)micros_runtime_device_dma_unpin(blk_dma_region.va_base, blk_dma_region.page_count);
    return false;
}

static bool blk_hw_probe_sd_spi(
    const struct device_slot_snapshot *snap,
    struct blk_device_info *info_out
)
{
    for (uint32_t i = 0U; i < snap->slot_count; ++i) {
        const struct device_slot_entry *entry = &snap->slots[i];
        struct device_mmio_map_request req;
        uint64_t va = 0U;

        if (
            entry->bus_kind != DEVICE_BUS_SPI
            || (entry->flags & DEVICE_SLOT_FLAG_CLAIMED) != 0U
            || entry->physical_base == 0U
            || entry->length < 4096U
        ) {
            continue;
        }
        blk_svc_clear(&req, sizeof(req));
        req.version = DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        req.quiesce_offset = SIFIVE_SPI_REG_CSMODE;
        req.quiesce_value = SIFIVE_SPI_CSMODE_OFF;
        if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK || va == 0U) {
            continue;
        }
        blk_spi_ops = (struct spi_mmio_ops){
            .context = NULL,
            .read32 = virtio_user_mmio_read32,
            .write32 = virtio_user_mmio_write32,
            .fence = virtio_user_fence,
        };
        if (sd_spi_init(&blk_sd_dev, &blk_spi_ops, (uintptr_t)va, entry->aux)) {
            blk_hw_kind = BLK_HW_SD_SPI;
            *info_out = blk_sd_dev.info;
            return true;
        }
        (void)micros_runtime_device_mmio_unmap(va);
    }
    return false;
}

static bool blk_hw_probe_and_init(struct blk_device_info *info_out)
{
    struct device_slot_snapshot snap;

    blk_hw_kind = BLK_HW_NONE;
    blk_svc_clear(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != SYSCALL_ABI_OK) {
        return false;
    }
    blk_cbom_block_size = device_slot_cbom_block_size(&snap);
    /* Scan descending so QEMU virt's first CLI -device virtio-blk-device (highest MMIO slot)
     * binds as the primary root BLK device when multiple disks are attached. */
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
            || entry->physical_base == 0U
            || entry->length < 4096U
        ) {
            continue;
        }
        blk_svc_clear(&req, sizeof(req));
        req.version = DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        req.quiesce_offset = DEVICE_QUIESCE_NONE;
        req.quiesce_value = 0U;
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
        blk_virtio_dma = (struct virtio_blk_dma *)virtio_align_page(blk_dma_raw);
        blk_svc_clear(&blk_dma_region, sizeof(blk_dma_region));
        blk_dma_region.va_base = (uintptr_t)blk_virtio_dma;
        blk_dma_region.page_count = sizeof(*blk_virtio_dma) / VIRTIO_DMA_PAGE_SIZE;
        if (
            micros_runtime_device_dma_pin(
                blk_dma_region.va_base,
                blk_dma_region.page_count,
                blk_dma_region.pas
            ) != SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_device_mmio_unmap(va);
            return false;
        }
        blk_mmio_ops = virtio_user_make_ops(&blk_dma_region);
        blk_mmio_ops.fence = blk_dma_fence;
        if (
            virtio_blk_init_mapped(
                &blk_virtio_dev,
                blk_virtio_dma,
                &blk_mmio_ops,
                (uintptr_t)va,
                slot,
                entry->irq_source
            )
        ) {
            blk_hw_kind = BLK_HW_VIRTIO;
            *info_out = blk_virtio_dev.info;
            return true;
        }
        (void)micros_runtime_device_mmio_unmap(va);
        (void)micros_runtime_device_dma_unpin(blk_dma_region.va_base, blk_dma_region.page_count);
    }
    if (blk_hw_probe_nvme(&snap, info_out)) {
        return true;
    }
    if (blk_hw_probe_ahci(&snap, info_out)) {
        return true;
    }
    return blk_hw_probe_sd_spi(&snap, info_out);
}

static bool blk_backend_hw_read(
    void *context,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *dst
)
{
    (void)context;
    if (
        dst == NULL
        || sector_count == 0U
        || sector_count > BLK_MAX_TRANSFER_SECTORS
    ) {
        return false;
    }
    if (blk_hw_kind == BLK_HW_NVME) {
        return nvme_read(&blk_nvme_dev, &blk_nvme_ops, lba, sector_count, dst);
    }
    if (blk_hw_kind == BLK_HW_AHCI) {
        return ahci_read(&blk_ahci_dev, &blk_ahci_ops, lba, sector_count, dst);
    }
    if (blk_hw_kind == BLK_HW_SD_SPI) {
        return sd_spi_read(&blk_sd_dev, &blk_spi_ops, lba, sector_count, dst);
    }
    if (blk_hw_kind != BLK_HW_VIRTIO || blk_virtio_dma == NULL) {
        return false;
    }
    if (
        !virtio_blk_transfer(
            &blk_virtio_dev, &blk_mmio_ops, BLK_TRANSFER_READ, lba, sector_count
        )
    ) {
        return false;
    }
    blk_svc_copy(dst, blk_virtio_dma->bounce, (size_t)sector_count * BLK_SECTOR_SIZE);
    return true;
}

static bool blk_backend_hw_write(
    void *context,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *src
)
{
    (void)context;
    if (
        src == NULL
        || sector_count == 0U
        || sector_count > BLK_MAX_TRANSFER_SECTORS
    ) {
        return false;
    }
    if (blk_hw_kind == BLK_HW_NVME) {
        return nvme_write(&blk_nvme_dev, &blk_nvme_ops, lba, sector_count, src);
    }
    if (blk_hw_kind == BLK_HW_AHCI) {
        return ahci_write(&blk_ahci_dev, &blk_ahci_ops, lba, sector_count, src);
    }
    if (blk_hw_kind == BLK_HW_SD_SPI) {
        return sd_spi_write(&blk_sd_dev, &blk_spi_ops, lba, sector_count, src);
    }
    if (blk_hw_kind != BLK_HW_VIRTIO || blk_virtio_dma == NULL) {
        return false;
    }
    blk_svc_copy(blk_virtio_dma->bounce, src, (size_t)sector_count * BLK_SECTOR_SIZE);
    return virtio_blk_transfer(
        &blk_virtio_dev, &blk_mmio_ops, BLK_TRANSFER_WRITE, lba, sector_count
    );
}

static bool blk_backend_hw_flush(void *context)
{
    (void)context;
    if (blk_hw_kind == BLK_HW_NVME) {
        return nvme_flush(&blk_nvme_dev, &blk_nvme_ops);
    }
    if (blk_hw_kind == BLK_HW_AHCI) {
        return ahci_flush(&blk_ahci_dev, &blk_ahci_ops);
    }
    if (blk_hw_kind == BLK_HW_SD_SPI) {
        return sd_spi_flush(&blk_sd_dev, &blk_spi_ops);
    }
    return blk_hw_kind == BLK_HW_VIRTIO
        && virtio_blk_flush(&blk_virtio_dev, &blk_mmio_ops);
}

void micros_service_main(void)
{
    struct blk_device_info info;
    endpoint_t ds_endpoint = ENDPOINT_NONE;
    static const struct blk_backend backend = {
        .context = NULL,
        .copy_from_caller = blk_backend_copy_from_caller,
        .copy_to_caller = blk_backend_copy_to_caller,
        .hw_read = blk_backend_hw_read,
        .hw_write = blk_backend_hw_write,
        .hw_flush = blk_backend_hw_flush,
    };
    struct ipc_message request;
    struct ipc_message response;
    bool have_reply = false;
    bool reincarnated = false;
    uint64_t reply_token = 0;

    if (!blk_svc_validate_config(&reincarnated)) {
        __builtin_trap();
    }
    blk_svc_clear(&info, sizeof(info));
    if (
        !blk_hw_probe_and_init(&info)
        || !blk_state_initialize(&blk_state, &info)
    ) {
        __builtin_trap();
    }
#if MICROS_BLK_CONFIGURED_DS_SERVICE_ID != 0
    if (MICROS_BLK_CONFIGURED_DS_SERVICE_ID <= micros_bootstrap_service_config.service_count) {
        ds_endpoint = micros_bootstrap_service_config
            .services[MICROS_BLK_CONFIGURED_DS_SERVICE_ID - 1].endpoint;
    }
#endif
    if (!blk_svc_publish_ds(ds_endpoint)) {
        __builtin_trap();
    }
    if (!reincarnated && !blk_svc_send_ready()) {
        __builtin_trap();
    }

    for (;;) {
        micros_runtime_result_t status;

        blk_svc_clear(&request, sizeof(request));
        if (have_reply) {
            status = micros_runtime_reply_receive(
                reply_token,
                &response,
                ENDPOINT_ANY,
                &request
            );
            have_reply = false;
            reply_token = 0;
        } else {
            status = micros_runtime_receive(ENDPOINT_ANY, &request);
        }
        if (status != SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (
            request.type == IPC_TYPE_KERNEL_NOTIFICATION
            || request.reply_token == 0
        ) {
            continue;
        }
        if (
            request.type == BLK_MESSAGE_INJECT_FAULT
            && blk_svc_read_u32_le(&request.payload[0]) == BLK_PROTOCOL_VERSION
            && blk_svc_bytes_zero(&request.payload[4], 44)
        ) {
            /* Controlled root-only hardware Sv39 store page fault for RS self-healing test. */
#if defined(__riscv)
            uintptr_t fault_va = 0U;
            uint32_t fault_val = UINT32_C(0xdeadc0de);

            __asm__ volatile("sw %0, 0(%1)" :: "r"(fault_val), "r"(fault_va) : "memory");
#endif
            __builtin_trap();
        }
        blk_handle_request(&blk_state, &backend, &request, &response);
        reply_token = request.reply_token;
        have_reply = true;
    }
}
