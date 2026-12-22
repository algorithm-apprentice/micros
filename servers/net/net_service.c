#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/net_hw/cadence_gem.h"
#include "lib/net_hw/e1000.h"
#include "lib/pcie/pcie.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "lib/virtio/virtio_net.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/device_control.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/net.h"
#include "micros/runtime.h"
#include "micros/vfs.h"
#include "servers/net/net_core.h"
#include "servers/net/net_internal.h"

#define NET_SERVICE_DATA_MAGIC UINT64_C(0x4e45545352560001)

#ifndef MICROS_NET_CONFIGURED_SERVICE_ID
#define MICROS_NET_CONFIGURED_SERVICE_ID NET_SERVICE_ID
#endif

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static volatile uint64_t net_service_data = NET_SERVICE_DATA_MAGIC;
static struct net_state net_state;
static _Alignas(struct net_info_snapshot) uint8_t net_xfer_buf[VFS_TRANSFER_MAX];
_Static_assert(
    sizeof(net_xfer_buf) >= sizeof(struct net_info_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_route_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_route6_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_fw_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_conntrack_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_wg_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_netns_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_nat_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_bridge_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct net_config_req),
    "net_xfer_buf must hold all NET info snapshots and config requests"
);
enum net_hw_kind {
    NET_HW_NONE = 0,
    NET_HW_VIRTIO = 1,
    NET_HW_GEM = 2,
    NET_HW_E1000 = 3,
};

union net_dma_pool {
    struct virtio_net_dma virtio;
    struct cadence_gem_dma gem;
    struct e1000_dma e1000;
};

_Static_assert(
    CADENCE_GEM_DMA_PAGE_COUNT <= VIRTIO_DMA_REGION_MAX_PAGES
        && CADENCE_GEM_DMA_PAGE_COUNT <= DEVICE_DMA_PIN_BATCH_MAX
        && E1000_DMA_PAGE_COUNT <= VIRTIO_DMA_REGION_MAX_PAGES
        && E1000_DMA_PAGE_COUNT <= DEVICE_DMA_PIN_BATCH_MAX,
    "Cadence GEM and e1000 DMA page counts must fit net_dma_region and pin batch"
);

static uint8_t net_rx_frame_buf[NET_ETH_FRAME_MAX];
static struct net_poll_snapshot net_poll_snap;
static uint8_t net_dma_raw[sizeof(union net_dma_pool) + VIRTIO_DMA_PAGE_SIZE];
static enum net_hw_kind net_hw_kind;
static struct virtio_net_dma *net_virtio_dma;
static struct cadence_gem_dma *net_gem_dma;
static struct e1000_dma *net_e1000_dma;
static struct virtio_dma_region net_dma_region;
static struct virtio_mmio_ops net_mmio_ops;
static struct cadence_gem_ops net_gem_ops;
static struct e1000_ops net_e1000_ops;
static struct virtio_net_device net_virtio_dev;
static struct cadence_gem_device net_gem_dev;
static struct e1000_device net_e1000_dev;

static uint16_t net_bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t net_svc_rd32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void net_svc_wr32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static bool net_svc_bytes_zero(const uint8_t *b, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (b[i] != 0U) {
            return false;
        }
    }
    return true;
}

enum net_hw_probe_status {
    NET_HW_PROBE_NONE = 0,
    NET_HW_PROBE_FOUND = 1,
    NET_HW_PROBE_ERROR = 2,
};

static enum net_hw_probe_status net_hw_probe_gem(
    const struct device_slot_snapshot *snap,
    struct net_device_info *info_out
)
{
    bool saw_error = false;

    for (uint32_t slot = 0U; slot < snap->slot_count; ++slot) {
        const struct device_slot_entry *entry = &snap->slots[slot];
        struct device_mmio_map_request req;
        uint64_t va = 0U;

        if (
            entry->bus_kind != DEVICE_BUS_GEM
            || (entry->flags & DEVICE_SLOT_FLAG_CLAIMED) != 0U
            || entry->physical_base == 0U
            || entry->length < 4096U
        ) {
            continue;
        }
        net_zero(&req, sizeof(req));
        req.version = DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        /* Crash quiesce clears NWCTRL (RXEN=0, TXEN=0) to halt GEM DMA immediately. */
        req.quiesce_offset = GEM_REG_NWCTRL;
        req.quiesce_value = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK || va == 0U) {
            saw_error = true;
            continue;
        }
        net_gem_dma = (struct cadence_gem_dma *)virtio_align_page(net_dma_raw);
        net_zero(&net_dma_region, sizeof(net_dma_region));
        net_dma_region.va_base = (uintptr_t)net_gem_dma;
        net_dma_region.page_count = sizeof(*net_gem_dma) / VIRTIO_DMA_PAGE_SIZE;
        if (
            micros_runtime_device_dma_pin(
                net_dma_region.va_base,
                net_dma_region.page_count,
                net_dma_region.pas
            ) != SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_device_mmio_unmap(va);
            return NET_HW_PROBE_ERROR;
        }
        net_gem_ops = (struct cadence_gem_ops){
            .context = &net_dma_region,
            .read32 = virtio_user_mmio_read32,
            .write32 = virtio_user_mmio_write32,
            .fence = virtio_user_fence,
            .virt_to_phys = virtio_user_virt_to_phys,
        };
        if (
            cadence_gem_init(
                &net_gem_dev,
                net_gem_dma,
                &net_gem_ops,
                (uintptr_t)va,
                entry->irq_source,
                snap->gem_mac,
                snap->gem_mac_valid != 0U
            )
        ) {
            net_hw_kind = NET_HW_GEM;
            *info_out = net_gem_dev.info;
            return NET_HW_PROBE_FOUND;
        }
        saw_error = true;
        (void)micros_runtime_device_mmio_unmap(va);
        (void)micros_runtime_device_dma_unpin(net_dma_region.va_base, net_dma_region.page_count);
    }
    return saw_error ? NET_HW_PROBE_ERROR : NET_HW_PROBE_NONE;
}

struct net_pcie_ecam_ctx {
    uint64_t ecam_base;
    uint64_t ecam_size;
    uint8_t bus_start;
    uint64_t mapped_va;
    uint64_t mapped_pa;
};

static void net_pcie_ecam_close(struct net_pcie_ecam_ctx *ctx)
{
    if (ctx->mapped_va != 0U) {
        (void)micros_runtime_device_mmio_unmap(ctx->mapped_va);
        ctx->mapped_va = 0U;
        ctx->mapped_pa = 0U;
    }
}

static bool net_pcie_ecam_map_bdf(
    struct net_pcie_ecam_ctx *ctx,
    uint8_t bus,
    uint8_t dev,
    uint8_t func
)
{
    uint64_t rel_bus;
    uint64_t offset;
    uint64_t page_pa;
    struct device_mmio_map_request req;
    uint64_t va = 0U;

    if (bus < ctx->bus_start || dev >= PCIE_MAX_DEVICES || func >= PCIE_MAX_FUNCTIONS) {
        return false;
    }
    rel_bus = (uint64_t)(bus - ctx->bus_start);
    offset = (rel_bus << 20) | ((uint64_t)dev << 15) | ((uint64_t)func << 12);
    if (offset >= ctx->ecam_size || ctx->ecam_size - offset < PCIE_CONFIG_PAGE_SIZE) {
        return false;
    }
    page_pa = ctx->ecam_base + offset;
    if (ctx->mapped_va != 0U && ctx->mapped_pa == page_pa) {
        return true;
    }
    net_pcie_ecam_close(ctx);
    net_zero(&req, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = page_pa;
    req.length = PCIE_CONFIG_PAGE_SIZE;
    req.quiesce_offset = DEVICE_QUIESCE_NONE;
    if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK || va == 0U) {
        return false;
    }
    ctx->mapped_va = va;
    ctx->mapped_pa = page_pa;
    return true;
}

static uint32_t net_pcie_cfg_read32(
    void *context,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    uint16_t reg
)
{
    struct net_pcie_ecam_ctx *ctx = (struct net_pcie_ecam_ctx *)context;

    if ((reg & 3U) != 0U || reg >= PCIE_CONFIG_PAGE_SIZE) {
        return UINT32_C(0xffffffff);
    }
    if (!net_pcie_ecam_map_bdf(ctx, bus, dev, func)) {
        return UINT32_C(0xffffffff);
    }
    virtio_user_fence(NULL);
    {
        uint32_t v = virtio_user_mmio_read32(NULL, (uintptr_t)ctx->mapped_va, reg);

        virtio_user_fence(NULL);
        return v;
    }
}

static void net_pcie_cfg_write32(
    void *context,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    uint16_t reg,
    uint32_t value
)
{
    struct net_pcie_ecam_ctx *ctx = (struct net_pcie_ecam_ctx *)context;

    if ((reg & 3U) != 0U || reg >= PCIE_CONFIG_PAGE_SIZE) {
        return;
    }
    if (!net_pcie_ecam_map_bdf(ctx, bus, dev, func)) {
        return;
    }
    virtio_user_fence(NULL);
    virtio_user_mmio_write32(NULL, (uintptr_t)ctx->mapped_va, reg, value);
    virtio_user_fence(NULL);
}

static enum net_hw_probe_status net_hw_probe_e1000(
    const struct device_slot_snapshot *snap,
    struct net_device_info *info_out
)
{
    const struct device_slot_entry *ecam = NULL;
    const struct device_slot_entry *mmio = NULL;
    struct net_pcie_ecam_ctx ecam_ctx;
    struct pcie_ops p_ops;
    struct pcie_bus_info bus_info;
    struct pcie_device_info nic_pci;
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
        return NET_HW_PROBE_NONE;
    }

    net_zero(&bus_info, sizeof(bus_info));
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

    net_zero(&ecam_ctx, sizeof(ecam_ctx));
    ecam_ctx.ecam_base = bus_info.ecam_base;
    ecam_ctx.ecam_size = bus_info.ecam_size;
    ecam_ctx.bus_start = bus_info.bus_start;
    p_ops = (struct pcie_ops){
        .context = &ecam_ctx,
        .cfg_read32 = net_pcie_cfg_read32,
        .cfg_write32 = net_pcie_cfg_write32,
    };

    if (
        !pcie_find_class(
            &p_ops, &bus_info,
            PCIE_CLASS_NETWORK, PCIE_SUBCLASS_ETHERNET, PCIE_PROGIF_ETHERNET,
            &nic_pci
        )
        || nic_pci.vendor_id != E1000_VENDOR_INTEL
    ) {
        net_pcie_ecam_close(&ecam_ctx);
        return NET_HW_PROBE_NONE;
    }
    mmio_cursor = pcie_bdf_mmio32_slot(&bus_info, &nic_pci);
    if (!pcie_assign_bar0_and_enable(&p_ops, &bus_info, &mmio_cursor, &nic_pci, false)) {
        net_pcie_ecam_close(&ecam_ctx);
        return NET_HW_PROBE_ERROR;
    }
    net_pcie_ecam_close(&ecam_ctx);

    if (nic_pci.bar0_size < E1000_MIN_BAR_SIZE) {
        return NET_HW_PROBE_ERROR;
    }
    net_zero(&req, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = nic_pci.bar0_base;
    req.length = nic_pci.bar0_size;
    /* CTRL.RST performs full 82540EM reset halting both RX & TX DMA and masking IMS. */
    req.quiesce_offset = E1000_REG_CTRL;
    req.quiesce_value = E1000_CTRL_RST;
    if (micros_runtime_device_mmio_map(&req, &bar_va) != SYSCALL_ABI_OK || bar_va == 0U) {
        return NET_HW_PROBE_ERROR;
    }

    net_e1000_dma = (struct e1000_dma *)virtio_align_page(net_dma_raw);
    net_zero(&net_dma_region, sizeof(net_dma_region));
    net_dma_region.va_base = (uintptr_t)net_e1000_dma;
    net_dma_region.page_count = sizeof(*net_e1000_dma) / VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(
            net_dma_region.va_base, net_dma_region.page_count, net_dma_region.pas
        ) != SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_device_mmio_unmap(bar_va);
        return NET_HW_PROBE_ERROR;
    }

    net_e1000_ops = (struct e1000_ops){
        .context = &net_dma_region,
        .read32 = virtio_user_mmio_read32,
        .write32 = virtio_user_mmio_write32,
        .fence = virtio_user_fence,
        .virt_to_phys = virtio_user_virt_to_phys,
    };
    if (
        e1000_init(
            &net_e1000_dev,
            net_e1000_dma,
            &net_e1000_ops,
            (uintptr_t)bar_va,
            (uint32_t)nic_pci.bar0_size,
            nic_pci.irq_source
        )
    ) {
        net_hw_kind = NET_HW_E1000;
        *info_out = net_e1000_dev.info;
        return NET_HW_PROBE_FOUND;
    }
    (void)micros_runtime_device_mmio_unmap(bar_va);
    (void)micros_runtime_device_dma_unpin(net_dma_region.va_base, net_dma_region.page_count);
    return NET_HW_PROBE_ERROR;
}

static bool net_hw_probe_and_init(struct net_device_info *info_out)
{
    struct device_slot_snapshot snap;
    bool saw_error = false;

    net_hw_kind = NET_HW_NONE;
    net_zero(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != SYSCALL_ABI_OK) {
        return false;
    }
    for (uint32_t slot = 0U; slot < snap.slot_count; ++slot) {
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
        net_zero(&req, sizeof(req));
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
            || dev_id != VIRTIO_DEVICE_ID_NET
        ) {
            continue;
        }
        req.quiesce_offset = VIRTIO_MMIO_REG_STATUS;
        req.quiesce_value = 0U;
        va = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
            saw_error = true;
            continue;
        }
        net_virtio_dma = (struct virtio_net_dma *)virtio_align_page(net_dma_raw);
        net_zero(&net_dma_region, sizeof(net_dma_region));
        net_dma_region.va_base = (uintptr_t)net_virtio_dma;
        net_dma_region.page_count = sizeof(*net_virtio_dma) / VIRTIO_DMA_PAGE_SIZE;
        if (
            micros_runtime_device_dma_pin(
                net_dma_region.va_base,
                net_dma_region.page_count,
                net_dma_region.pas
            ) != SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_device_mmio_unmap(va);
            return false;
        }
        net_mmio_ops = virtio_user_make_ops(&net_dma_region);
        if (
            virtio_net_init_mapped(
                &net_virtio_dev,
                net_virtio_dma,
                &net_mmio_ops,
                (uintptr_t)va,
                slot,
                entry->irq_source
            )
        ) {
            net_hw_kind = NET_HW_VIRTIO;
            *info_out = net_virtio_dev.info;
            return true;
        }
        saw_error = true;
        (void)micros_runtime_device_mmio_unmap(va);
        (void)micros_runtime_device_dma_unpin(net_dma_region.va_base, net_dma_region.page_count);
    }
    enum net_hw_probe_status gem_status = net_hw_probe_gem(&snap, info_out);

    if (gem_status == NET_HW_PROBE_FOUND) {
        return true;
    }
    if (gem_status == NET_HW_PROBE_ERROR) {
        return false;
    }
    enum net_hw_probe_status e1000_status = net_hw_probe_e1000(&snap, info_out);

    if (e1000_status == NET_HW_PROBE_FOUND) {
        return true;
    }
    if (e1000_status == NET_HW_PROBE_ERROR) {
        return false;
    }
    return !saw_error;
}

static bool net_hw_tx_frame(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    if (net_hw_kind == NET_HW_GEM) {
        return cadence_gem_transmit(&net_gem_dev, &net_gem_ops, frame, len);
    }
    if (net_hw_kind == NET_HW_E1000) {
        return e1000_transmit(&net_e1000_dev, &net_e1000_ops, frame, len);
    }
    return net_hw_kind == NET_HW_VIRTIO
        && virtio_net_transmit(&net_virtio_dev, &net_mmio_ops, frame, len);
}

static uint64_t net_hw_now_ms(void *ctx)
{
    uint64_t ms = 0U;

    (void)ctx;
    (void)micros_runtime_device_clock_ms(&ms);
    return ms;
}

static const struct net_io k_net_hw_io = {
    .context = NULL,
    .tx_frame = net_hw_tx_frame,
    .now_ms = net_hw_now_ms,
};

static bool net_svc_validate_config(
    endpoint_t *vfs_ep_out,
    bool *reincarnated_out
)
{
    uint64_t flags = micros_bootstrap_service_config.reserved[0];

    if (
        net_service_data != NET_SERVICE_DATA_MAGIC
        || micros_bootstrap_service_config.version != BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version != BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id != MICROS_NET_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.launcher_endpoint == 0U
        || micros_bootstrap_service_config.self_endpoint == 0U
        || micros_bootstrap_service_config.service_count < MICROS_NET_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count > BOOTSTRAP_SERVICE_CAPACITY
        || (flags & ~BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U
        || micros_bootstrap_service_config.reserved[1] != 0U
        || micros_bootstrap_service_config.reserved[2] != 0U
        || micros_bootstrap_service_config.reserved[3] != 0U
    ) {
        return false;
    }
    for (size_t i = 0; i < micros_bootstrap_service_config.service_count; ++i) {
        if (
            micros_bootstrap_service_config.services[i].service_id != i + 1U
            || micros_bootstrap_service_config.services[i].endpoint == 0U
        ) {
            return false;
        }
    }
    for (size_t i = micros_bootstrap_service_config.service_count; i < BOOTSTRAP_SERVICE_CAPACITY; ++i) {
        if (
            micros_bootstrap_service_config.services[i].service_id != 0U
            || micros_bootstrap_service_config.services[i].endpoint != 0U
        ) {
            return false;
        }
    }
    *vfs_ep_out = micros_bootstrap_service_config.services[VFS_SERVICE_ID - 1U].endpoint;
    if (reincarnated_out != NULL) {
        *reincarnated_out = (flags & BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U;
    }
    return *vfs_ep_out != 0U;
}

static bool net_svc_send_ready(void)
{
    struct ipc_message msg;

    net_zero(&msg, sizeof(msg));
    msg.type = BOOTSTRAP_MESSAGE_READY;
    net_svc_wr32_le(&msg.payload[0], BOOTSTRAP_MANIFEST_VERSION);
    net_svc_wr32_le(&msg.payload[4], MICROS_NET_CONFIGURED_SERVICE_ID);
    net_svc_wr32_le(&msg.payload[8], BOOTSTRAP_MANIFEST_VERSION);
    net_svc_wr32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
            == SYSCALL_ABI_OK
        && msg.source == micros_bootstrap_service_config.launcher_endpoint
        && msg.type == BOOTSTRAP_MESSAGE_READY_ACK
        && msg.reply_token == 0U
        && net_svc_rd32_le(&msg.payload[0]) == BOOTSTRAP_MANIFEST_VERSION
        && net_svc_rd32_le(&msg.payload[4]) == MICROS_NET_CONFIGURED_SERVICE_ID
        && net_svc_rd32_le(&msg.payload[8]) == BOOTSTRAP_MANIFEST_VERSION
        && net_svc_rd32_le(&msg.payload[12]) == 0U
        && net_svc_rd32_le(&msg.payload[16]) == micros_bootstrap_service_config.self_endpoint
        && net_svc_bytes_zero(&msg.payload[20], 28U);
}

static void wire_to_net_addr(
    const struct vfs_socket_addr_wire *wire,
    struct net_addr *out
)
{
    net_zero(out, sizeof(*out));
    out->family = wire->family;
    out->port = net_bswap16(wire->port);
    if (wire->family == VFS_AF_INET) {
        net_ipv4_to_bytes(wire->ipv4, out->ip);
    } else if (wire->family == VFS_AF_INET6) {
        out->flowinfo = wire->ipv4;
        out->scope_id = wire->reserved;
        net_copy(out->ip, wire->path, 16U);
    }
}

static void net_addr_to_wire(
    const struct net_addr *in,
    struct vfs_socket_addr_wire *wire
)
{
    net_zero(wire, sizeof(*wire));
    wire->family = in->family;
    wire->port = net_bswap16(in->port);
    if (in->family == VFS_AF_INET) {
        wire->ipv4 = net_ipv4_from_bytes(in->ip);
    } else if (in->family == VFS_AF_INET6) {
        wire->ipv4 = in->flowinfo;
        wire->reserved = in->scope_id;
        net_copy(wire->path, in->ip, 16U);
    }
}

static bool net_svc_drain_rx(void)
{
    size_t rx_len = 0U;

    if (net_hw_kind == NET_HW_NONE) {
        return false;
    }
    for (uint32_t budget = 0U; budget < 64U; ++budget) {
        if (net_hw_kind == NET_HW_GEM) {
            enum cadence_gem_rx_status st = cadence_gem_receive(
                &net_gem_dev, &net_gem_ops, net_rx_frame_buf, sizeof(net_rx_frame_buf), &rx_len
            );

            if (st == CADENCE_GEM_RX_EMPTY) {
                return false;
            }
            if (st == CADENCE_GEM_RX_TOO_LARGE) {
                continue;
            }
            if (st != CADENCE_GEM_RX_OK) {
                return false;
            }
        } else if (net_hw_kind == NET_HW_E1000) {
            enum e1000_rx_status st = e1000_receive(
                &net_e1000_dev, &net_e1000_ops, net_rx_frame_buf, sizeof(net_rx_frame_buf), &rx_len
            );

            if (st == E1000_RX_EMPTY) {
                return false;
            }
            if (st == E1000_RX_TOO_LARGE || st == E1000_RX_DROPPED) {
                continue;
            }
            if (st != E1000_RX_OK) {
                return false;
            }
        } else {
            enum virtio_net_rx_status st = virtio_net_receive(
                &net_virtio_dev, &net_mmio_ops, net_rx_frame_buf, sizeof(net_rx_frame_buf), &rx_len
            );

            if (st == VIRTIO_NET_RX_EMPTY) {
                return false;
            }
            if (st == VIRTIO_NET_RX_TOO_LARGE) {
                /* Single oversized/malformed RX frame was dropped and re-posted; keep draining. */
                continue;
            }
            if (st != VIRTIO_NET_RX_OK) {
                return false;
            }
        }
        net_rx_frame(&net_state, &k_net_hw_io, net_rx_frame_buf, rx_len);
    }
    return true;
}

static void build_result(
    struct ipc_message *reply,
    enum vfs_result res,
    uint32_t v0,
    uint32_t v1
)
{
    net_zero(reply, sizeof(*reply));
    reply->type = NET_MESSAGE_RESULT;
    net_svc_wr32_le(&reply->payload[0], NET_PROTOCOL_VERSION);
    net_svc_wr32_le(&reply->payload[4], (uint32_t)(int32_t)res);
    net_svc_wr32_le(&reply->payload[8], v0);
    net_svc_wr32_le(&reply->payload[12], v1);
}

static void handle_socket_message(
    endpoint_t caller,
    const struct ipc_message *req,
    struct ipc_message *reply
)
{
    uint32_t ver = net_svc_rd32_le(&req->payload[0]);
    uint32_t cmd = net_svc_rd32_le(&req->payload[4]);
    uint32_t handle = net_svc_rd32_le(&req->payload[8]);
    uint32_t arg0 = net_svc_rd32_le(&req->payload[12]);
    uint32_t arg1 = net_svc_rd32_le(&req->payload[16]);
    grant_t grant = net_svc_rd32_le(&req->payload[20]);
    uint32_t grant_len = net_svc_rd32_le(&req->payload[24]);
    struct vfs_socket_wire *wire = (struct vfs_socket_wire *)net_xfer_buf;

    if (ver != NET_PROTOCOL_VERSION) {
        build_result(reply, VFS_RESULT_BAD_VERSION, 0U, 0U);
        return;
    }

    switch (cmd) {
    case NET_SOCK_CREATE: {
        uint16_t domain = (uint16_t)handle;
        uint16_t stype = (uint16_t)(arg0 & 0xffU);
        uint8_t proto = (uint8_t)((arg0 >> 16) & 0xffU);
        bool is_root = (arg0 & 0x8000U) != 0U;
        uint8_t net_ns = (arg1 < NET_NS_MAX) ? (uint8_t)arg1 : (uint8_t)NET_NS_MAX;
        uint32_t new_h = 0U;
        enum vfs_result r = net_socket_create_ns(
            &net_state, net_ns, domain, stype, proto, is_root, &new_h
        );
        uint16_t pm = r == VFS_RESULT_OK ? net_socket_poll_mask(&net_state, new_h) : 0U;

        build_result(reply, r, new_h, (uint32_t)pm << 16);
        return;
    }
    case NET_SOCK_BIND: {
        struct net_addr addr;

        if (grant == GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                != SYSCALL_ABI_OK
        ) {
            build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        wire_to_net_addr(&wire->addr, &addr);
        enum vfs_result r = net_socket_bind(&net_state, handle, &addr);
        uint16_t pm = net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case NET_SOCK_LISTEN: {
        enum vfs_result r = net_socket_listen(&net_state, handle, arg0);
        uint16_t pm = net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case NET_SOCK_ACCEPT: {
        uint32_t new_h = 0U;
        struct net_addr peer;

        if (grant != GRANT_NONE && grant_len != sizeof(*wire)) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(&peer, sizeof(peer));
        enum vfs_result r = net_socket_accept(&net_state, handle, &new_h, &peer);

        if (r == VFS_RESULT_OK && grant != GRANT_NONE) {
            net_zero(wire, sizeof(*wire));
            net_addr_to_wire(&peer, &wire->addr);
            if (
                micros_runtime_grant_copy_to(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                    != SYSCALL_ABI_OK
            ) {
                (void)net_socket_close(&net_state, &k_net_hw_io, new_h);
                build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        uint16_t listener_pm = net_socket_poll_mask(&net_state, handle);
        uint32_t v1 = r == VFS_RESULT_OK
            ? (((uint32_t)net_socket_poll_mask(&net_state, new_h) << 16) | listener_pm)
            : ((uint32_t)listener_pm << 16);

        build_result(reply, r, new_h, v1);
        return;
    }
    case NET_SOCK_CONNECT: {
        struct net_addr addr;

        if (grant == GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                != SYSCALL_ABI_OK
        ) {
            build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        wire_to_net_addr(&wire->addr, &addr);
        enum vfs_result r = net_socket_connect(
            &net_state, &k_net_hw_io, handle, &addr, arg0 != 0U
        );
        uint16_t pm = net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case NET_SOCK_SEND: {
        size_t sent = 0U;
        struct net_addr dst_addr;
        const struct net_addr *dst_ptr = NULL;

        if (
            grant == GRANT_NONE
            || grant_len < sizeof(*wire)
            || grant_len > VFS_TRANSFER_MAX
            || arg1 > grant_len - sizeof(*wire)
        ) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)net_xfer_buf, grant_len)
                != SYSCALL_ABI_OK
        ) {
            build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        if (wire->addr.family != VFS_AF_UNSPEC) {
            wire_to_net_addr(&wire->addr, &dst_addr);
            dst_ptr = &dst_addr;
        }
        enum vfs_result r = net_socket_send(
            &net_state,
            &k_net_hw_io,
            handle,
            net_xfer_buf + sizeof(*wire),
            arg1,
            arg0,
            dst_ptr,
            &sent
        );
        uint16_t pm = net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, (uint32_t)sent, (uint32_t)pm << 16);
        return;
    }
    case NET_SOCK_RECV: {
        size_t got = 0U;
        struct net_addr src_addr;
        uint32_t out_flags = 0U;

        if (
            grant == GRANT_NONE
            || grant_len < sizeof(*wire)
            || grant_len > VFS_TRANSFER_MAX
            || arg1 > grant_len - sizeof(*wire)
        ) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(wire, sizeof(*wire));
        net_zero(&src_addr, sizeof(src_addr));
        enum vfs_result r = net_socket_recv(
            &net_state,
            &k_net_hw_io,
            handle,
            net_xfer_buf + sizeof(*wire),
            arg1,
            arg0,
            &got,
            &src_addr,
            &out_flags
        );

        if (r == VFS_RESULT_OK) {
            size_t copy_bytes = got < arg1 ? got : arg1;

            net_addr_to_wire(&src_addr, &wire->addr);
            wire->data_len = (uint32_t)got;
            wire->flags = out_flags;
            if (
                micros_runtime_grant_copy_to(
                    caller, grant, 0U, (uintptr_t)net_xfer_buf, sizeof(*wire) + copy_bytes
                ) != SYSCALL_ABI_OK
            ) {
                build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        uint16_t pm = net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, (uint32_t)got, (out_flags & 0xffffU) | ((uint32_t)pm << 16));
        return;
    }
    case NET_SOCK_SHUTDOWN: {
        enum vfs_result r = net_socket_shutdown(&net_state, &k_net_hw_io, handle, arg0);
        uint16_t pm = net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case NET_SOCK_GETSOCKNAME:
    case NET_SOCK_GETPEERNAME: {
        struct net_addr addr;

        if (grant == GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(&addr, sizeof(addr));
        enum vfs_result r = (cmd == NET_SOCK_GETSOCKNAME)
            ? net_socket_getsockname(&net_state, handle, &addr)
            : net_socket_getpeername(&net_state, handle, &addr);

        if (r == VFS_RESULT_OK) {
            net_zero(wire, sizeof(*wire));
            net_addr_to_wire(&addr, &wire->addr);
            if (
                micros_runtime_grant_copy_to(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                    != SYSCALL_ABI_OK
            ) {
                build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        build_result(reply, r, 0U, 0U);
        return;
    }
    case NET_SOCK_GETSOCKOPT: {
        uint32_t opt_len = 0U;

        if (grant == GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(wire, sizeof(*wire));
        enum vfs_result r = net_socket_getsockopt(
            &net_state, handle, arg0, arg1, wire->opt_val, &opt_len
        );

        if (r == VFS_RESULT_OK) {
            wire->data_len = opt_len;
            if (
                micros_runtime_grant_copy_to(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                    != SYSCALL_ABI_OK
            ) {
                build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        build_result(reply, r, opt_len, 0U);
        return;
    }
    case NET_SOCK_SETSOCKOPT: {
        if (grant == GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                != SYSCALL_ABI_OK
        ) {
            build_result(reply, VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        enum vfs_result r = net_socket_setsockopt(
            &net_state, handle, arg0, arg1, wire->opt_val, wire->data_len
        );
        build_result(reply, r, 0U, 0U);
        return;
    }
    default:
        build_result(reply, VFS_RESULT_BAD_TYPE, 0U, 0U);
        return;
    }
}

void micros_service_main(void)
{
    endpoint_t vfs_ep = 0U;
    struct net_device_info dev_info;
    irq_hook_t irq_hook = IRQ_HOOK_NONE;
    struct ipc_message msg;
    struct ipc_message reply;

    bool reincarnated = false;

    if (!net_svc_validate_config(&vfs_ep, &reincarnated)) {
        __builtin_trap();
    }
    net_zero(&dev_info, sizeof(dev_info));
    if (!net_hw_probe_and_init(&dev_info)) {
        __builtin_trap();
    }
    net_init(&net_state, net_hw_kind != NET_HW_NONE ? dev_info.mac : NULL);
    if (net_hw_kind == NET_HW_NONE) {
        net_state.cfg.link_up = false;
    }
    if (dev_info.irq_source != 0U) {
        (void)micros_runtime_irq_register(
            dev_info.irq_source,
            net_hw_kind == NET_HW_E1000 ? IRQ_FLAG_SHARED : IRQ_FLAG_EXCLUSIVE,
            UINT64_C(1) << KERNEL_EVENT_IRQ_SHIFT,
            &irq_hook
        );
    }
    if (!reincarnated && !net_svc_send_ready()) {
        __builtin_trap();
    }
    if (net_hw_kind != NET_HW_NONE) {
        net_dhcp_start(&net_state, &k_net_hw_io);
    }
    if (reincarnated) {
        (void)micros_runtime_notify(vfs_ep, VFS_NET_EVENT_READY);
    }

    for (;;) {
        bool rx_more = net_svc_drain_rx();

        net_tick(&net_state, &k_net_hw_io);
        if (!rx_more) {
            rx_more = net_svc_drain_rx();
        }
        if (net_consume_readiness_dirty(&net_state)) {
            (void)micros_runtime_notify(vfs_ep, VFS_NET_EVENT_READY);
        }

        uint64_t now_ms = net_hw_now_ms(NULL);
        uint64_t wait_ms = net_next_timeout_ms(&net_state, now_ms);
        micros_runtime_result_t r;

        net_zero(&msg, sizeof(msg));
        if (!rx_more && wait_ms == 0U && (irq_hook != IRQ_HOOK_NONE || net_hw_kind == NET_HW_NONE)) {
            r = micros_runtime_receive(ENDPOINT_ANY, &msg);
        } else {
            if (rx_more) {
                wait_ms = 1U;
            } else if (wait_ms == 0U) {
                wait_ms = 10U;
            }
            uint64_t ns = wait_ms * UINT64_C(1000000);

            if (ns < UINT64_C(5000000)) {
                ns = UINT64_C(5000000);
            }
            if (ns > UINT64_C(250000000)) {
                ns = UINT64_C(250000000);
            }
            r = micros_runtime_receive_timed(ENDPOINT_ANY, 0U, false, ns, &msg);
        }
        if (r == SYSCALL_ABI_TIMED_OUT) {
            continue;
        }
        if (r != SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (msg.type == IPC_TYPE_KERNEL_ALARM) {
            continue;
        }
        if (msg.type == IPC_TYPE_KERNEL_NOTIFICATION) {
            if (msg.source == ENDPOINT_NONE) {
                uint64_t events = (uint64_t)net_svc_rd32_le(&msg.payload[0])
                    | ((uint64_t)net_svc_rd32_le(&msg.payload[4]) << 32);

                if ((events & KERNEL_EVENT_IRQ_MASK) != 0U) {
                    if (net_hw_kind == NET_HW_GEM) {
                        cadence_gem_ack_irq(&net_gem_dev, &net_gem_ops);
                    } else if (net_hw_kind == NET_HW_E1000) {
                        e1000_ack_irq(&net_e1000_dev, &net_e1000_ops);
                    }
                    net_svc_drain_rx();
                    if (net_hw_kind == NET_HW_GEM) {
                        cadence_gem_ack_irq(&net_gem_dev, &net_gem_ops);
                    } else if (net_hw_kind == NET_HW_E1000) {
                        e1000_ack_irq(&net_e1000_dev, &net_e1000_ops);
                    }
                    if (irq_hook != IRQ_HOOK_NONE) {
                        (void)micros_runtime_irq_reenable(irq_hook);
                    }
                }
            }
            continue;
        }
        if (msg.source != vfs_ep || msg.reply_token == 0U) {
            if (msg.reply_token != 0U) {
                build_result(&reply, VFS_RESULT_CALLER, 0U, 0U);
                (void)micros_runtime_reply(msg.reply_token, &reply);
            }
            continue;
        }
        if (msg.type == NET_MESSAGE_SOCKET) {
            handle_socket_message(msg.source, &msg, &reply);
        } else if (msg.type == NET_MESSAGE_CLOSE) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            uint32_t h = net_svc_rd32_le(&msg.payload[4]);

            if (ver != NET_PROTOCOL_VERSION) {
                build_result(&reply, VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else {
                enum vfs_result cr = net_socket_close(&net_state, &k_net_hw_io, h);

                build_result(&reply, cr, 0U, 0U);
            }
        } else if (msg.type == NET_MESSAGE_POLL_MASKS) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            grant_t g = net_svc_rd32_le(&msg.payload[4]);

            if (ver != NET_PROTOCOL_VERSION) {
                build_result(&reply, VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else if (g == GRANT_NONE) {
                build_result(&reply, VFS_RESULT_MALFORMED, 0U, 0U);
            } else {
                net_fill_poll_snapshot(&net_state, &net_poll_snap);
                if (
                    micros_runtime_grant_copy_to(
                        msg.source, g, 0U, (uintptr_t)&net_poll_snap, sizeof(net_poll_snap)
                    ) != SYSCALL_ABI_OK
                ) {
                    build_result(&reply, VFS_RESULT_GRANT, 0U, 0U);
                } else {
                    build_result(&reply, VFS_RESULT_OK, net_poll_snap.count, 0U);
                }
            }
        } else if (msg.type == NET_MESSAGE_INFO) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            grant_t g = net_svc_rd32_le(&msg.payload[4]);
            uint32_t glen = net_svc_rd32_le(&msg.payload[8]);
            uint32_t subkind = net_svc_rd32_le(&msg.payload[12]);
            uint32_t caller_ns_u32 = net_svc_rd32_le(&msg.payload[16]);

            if (ver != NET_PROTOCOL_VERSION) {
                build_result(&reply, VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else if (g == GRANT_NONE || caller_ns_u32 >= NET_NS_MAX) {
                build_result(&reply, VFS_RESULT_MALFORMED, 0U, 0U);
            } else {
                net_tick(&net_state, &k_net_hw_io);
                size_t want_len = 0U;
                uint32_t count_v0 = 0U;
                uint64_t now_ms = net_hw_now_ms(NULL);
                uint8_t cns = (uint8_t)caller_ns_u32;

                if (subkind == NET_INFO_SUBKIND_MAIN) {
                    struct net_info_snapshot *snap =
                        (struct net_info_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_info_snapshot_ns(&net_state, cns, snap);
                        count_v0 = snap->socket_count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_ROUTES) {
                    struct net_route_snapshot *snap =
                        (struct net_route_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_route_snapshot_ns(&net_state, cns, snap);
                        count_v0 = snap->count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_FW) {
                    struct net_fw_snapshot *snap =
                        (struct net_fw_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_fw_snapshot_ns(&net_state, cns, now_ms, snap);
                        count_v0 = snap->rule_count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_CONNTRACK) {
                    struct net_conntrack_snapshot *snap =
                        (struct net_conntrack_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_conntrack_snapshot_ns(&net_state, cns, now_ms, snap);
                        count_v0 = snap->count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_WG) {
                    struct net_wg_snapshot *snap =
                        (struct net_wg_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        if (cns == 0U) {
                            net_fill_wg_snapshot(&net_state, snap);
                        } else {
                            net_zero(snap, sizeof(*snap));
                            snap->version = NET_PROTOCOL_VERSION;
                        }
                        count_v0 = snap->peer_count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_NETNS) {
                    struct net_netns_snapshot *snap =
                        (struct net_netns_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_netns_snapshot(&net_state, cns, snap);
                        count_v0 = snap->veth_count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_NAT) {
                    struct net_nat_snapshot *snap =
                        (struct net_nat_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_nat_snapshot(&net_state, cns, now_ms, snap);
                        count_v0 = snap->entry_count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_BRIDGE) {
                    struct net_bridge_snapshot *snap =
                        (struct net_bridge_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_bridge_snapshot(&net_state, cns, now_ms, snap);
                        count_v0 = snap->bridge_count;
                    }
                } else if (subkind == NET_INFO_SUBKIND_ROUTES6) {
                    struct net_route6_snapshot *snap =
                        (struct net_route6_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        net_fill_route6_snapshot_ns(&net_state, cns, snap);
                        count_v0 = snap->count;
                    }
                }
                if (want_len == 0U || glen != want_len) {
                    build_result(&reply, VFS_RESULT_MALFORMED, 0U, 0U);
                } else if (
                    micros_runtime_grant_copy_to(
                        msg.source, g, 0U, (uintptr_t)net_xfer_buf, want_len
                    ) != SYSCALL_ABI_OK
                ) {
                    build_result(&reply, VFS_RESULT_GRANT, 0U, 0U);
                } else {
                    build_result(&reply, VFS_RESULT_OK, count_v0, 0U);
                }
            }
        } else if (msg.type == NET_MESSAGE_CONFIG) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            grant_t g = net_svc_rd32_le(&msg.payload[4]);
            uint32_t glen = net_svc_rd32_le(&msg.payload[8]);
            struct net_config_req *creq =
                (struct net_config_req *)net_xfer_buf;

            if (ver != NET_PROTOCOL_VERSION) {
                build_result(&reply, VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else if (g == GRANT_NONE || glen != sizeof(*creq)) {
                build_result(&reply, VFS_RESULT_MALFORMED, 0U, 0U);
            } else if (
                micros_runtime_grant_copy_from(
                    msg.source, g, 0U, (uintptr_t)creq, sizeof(*creq)
                ) != SYSCALL_ABI_OK
            ) {
                build_result(&reply, VFS_RESULT_GRANT, 0U, 0U);
            } else if (creq->version == NET_PROTOCOL_VERSION
                && creq->cmd == NET_CFG_INJECT_FAULT) {
                /* Controlled root-only hardware Sv39 store page fault for RS self-healing test. */
#if defined(__riscv)
                uintptr_t fault_va = 0U;
                uint32_t fault_val = UINT32_C(0xdeadc0de);

                __asm__ volatile("sw %0, 0(%1)" :: "r"(fault_val), "r"(fault_va) : "memory");
#endif
                __builtin_trap();
            } else {
                uint32_t v0 = 0U;
                enum vfs_result cr = net_config(&net_state, &k_net_hw_io, creq, &v0);

                net_wg_zero(creq, sizeof(*creq));
                build_result(&reply, cr, v0, 0U);
            }
        } else {
            build_result(&reply, VFS_RESULT_BAD_TYPE, 0U, 0U);
        }
        (void)micros_runtime_reply(msg.reply_token, &reply);
    }
}
