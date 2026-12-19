#include "servers/vfs/vfs_virtio_periph.h"

#include "lib/virtio/virtio_9p.h"
#include "lib/virtio/virtio_blk.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "lib/virtio/virtio_rng.h"
#include "micros/blk.h"
#include "micros/device_control.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"

struct vfs_p9_dma_arena {
    struct micros_virtio_9p_queue_pool queues;
    struct micros_virtio_9p_bounce bounce;
};

_Static_assert(
    sizeof(struct vfs_p9_dma_arena) == 7U * 4096U,
    "vfs_p9_dma_arena must occupy exactly 7 DMA pages"
);

struct vfs_periph_dma_storage {
    struct micros_virtio_rng_dma rng;
    struct vfs_p9_dma_arena p9;
    struct micros_virtio_blk_dma blks[MICROS_PLATFORM_MAX_BLK_DEVICES];
};

static uint8_t vfs_periph_dma_raw[
    sizeof(struct vfs_periph_dma_storage) + MICROS_VIRTIO_DMA_PAGE_SIZE
];

static struct vfs_periph_dma_storage *vp_dma_storage(void)
{
    return (struct vfs_periph_dma_storage *)micros_virtio_align_page(vfs_periph_dma_raw);
}

static struct micros_virtio_dma_region vfs_p9_dma_region;
static struct micros_virtio_mmio_ops vfs_p9_mmio_ops;
static bool vfs_p9_dma_pinned;

static struct micros_virtio_dma_region vfs_blk_dma_regions[MICROS_PLATFORM_MAX_BLK_DEVICES];
static struct micros_virtio_mmio_ops vfs_blk_mmio_ops[MICROS_PLATFORM_MAX_BLK_DEVICES];
static struct micros_virtio_blk_device vfs_blk_devs[MICROS_PLATFORM_MAX_BLK_DEVICES];
static uint64_t vfs_blk_phys_bases[MICROS_PLATFORM_MAX_BLK_DEVICES];
static uint32_t vfs_blk_count;

static struct micros_virtio_9p_device vfs_p9_devs[MICROS_PLATFORM_MAX_P9_DEVICES];
static uint32_t vfs_p9_count;

enum {
    VFS_RNG_DRIVER_POOL_CAP = 512,
};

static bool vfs_rng_present;
static uint32_t vfs_rng_slot_index;
static uint64_t vfs_rng_mmio_base;
static uint32_t vfs_rng_irq_source;
static uint64_t vfs_rng_bytes_generated;

static bool vfs_rng_driver_active;
static micros_endpoint_t vfs_rng_driver_endpoint;
static uint8_t vfs_rng_driver_pool[VFS_RNG_DRIVER_POOL_CAP];
static size_t vfs_rng_driver_head;
static size_t vfs_rng_driver_len;

static bool vfs_primary_blk_present;
static bool vfs_periph_probed;
static uint32_t vfs_slot_count;
static struct micros_platform_virtio_slot_snapshot vfs_slot_snaps[MICROS_FDT_MAX_VIRTIO_SLOTS];

static void vp_clear(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
}

static void vp_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static void vp_copy_str(char *dst, size_t cap, const char *src)
{
    size_t i = 0U;

    if (cap == 0U) {
        return;
    }
    while (src != NULL && src[i] != '\0' && i + 1U < cap) {
        dst[i] = src[i];
        ++i;
    }
    while (i < cap) {
        dst[i++] = '\0';
    }
}

static bool vp_ensure_p9_dma_pinned(void)
{
    struct vfs_p9_dma_arena *arena = &vp_dma_storage()->p9;

    if (vfs_p9_dma_pinned) {
        return true;
    }
    vp_clear(&vfs_p9_dma_region, sizeof(vfs_p9_dma_region));
    vfs_p9_dma_region.va_base = (uintptr_t)arena;
    vfs_p9_dma_region.page_count = sizeof(*arena) / MICROS_VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(
            vfs_p9_dma_region.va_base,
            vfs_p9_dma_region.page_count,
            vfs_p9_dma_region.pas
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        vp_clear(&vfs_p9_dma_region, sizeof(vfs_p9_dma_region));
        return false;
    }
    vfs_p9_mmio_ops = micros_virtio_user_make_ops(&vfs_p9_dma_region);
    vfs_p9_dma_pinned = true;
    return true;
}

static void vp_ensure_probed(void)
{
    struct micros_device_slot_snapshot snap;

    if (vfs_periph_probed) {
        return;
    }
    vfs_periph_probed = true;
    vp_clear(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != MICROS_SYSCALL_ABI_OK) {
        return;
    }
    vfs_slot_count = snap.slot_count <= MICROS_FDT_MAX_VIRTIO_SLOTS
        ? snap.slot_count
        : MICROS_FDT_MAX_VIRTIO_SLOTS;
    for (uint32_t i = 0U; i < vfs_slot_count; ++i) {
        vp_clear(&vfs_slot_snaps[i], sizeof(vfs_slot_snaps[i]));
        vfs_slot_snaps[i].base = snap.slots[i].physical_base;
        vfs_slot_snaps[i].size = snap.slots[i].length;
        vfs_slot_snaps[i].irq_source = snap.slots[i].irq_source;
    }

    /*
     * Probe descending by FDT slot index so QEMU virt's CLI order maps
     * deterministically to secondary VirtIO-Blk disks (hd1 -> 0, hd2 -> 1).
     */
    for (uint32_t rev = vfs_slot_count; rev > 0U; --rev) {
        uint32_t slot = rev - 1U;
        const struct micros_device_slot_entry *entry = &snap.slots[slot];
        struct micros_platform_virtio_slot_snapshot *ss = &vfs_slot_snaps[slot];
        struct micros_device_mmio_map_request req;
        uint64_t va = 0U;
        uint32_t magic;
        uint32_t version;
        uint32_t dev_id;
        uint32_t vendor_id;

        if (
            entry->bus_kind != MICROS_DEVICE_BUS_VIRTIO_MMIO
            || entry->physical_base == 0U
            || entry->length < 4096U
        ) {
            continue;
        }
        if ((entry->flags & MICROS_DEVICE_SLOT_FLAG_CLAIMED) != 0U) {
            ss->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
            continue;
        }

        vp_clear(&req, sizeof(req));
        req.version = MICROS_DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        req.quiesce_offset = MICROS_DEVICE_QUIESCE_NONE;
        req.quiesce_value = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
            ss->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
            continue;
        }
        magic = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE);
        version = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_VERSION);
        dev_id = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_DEVICE_ID);
        vendor_id = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_VENDOR_ID);
        (void)micros_runtime_device_mmio_unmap(va);

        if (magic != MICROS_VIRTIO_MMIO_MAGIC) {
            continue;
        }
        ss->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_MAGIC_OK;
        ss->version = version;
        ss->device_id = dev_id;
        ss->vendor_id = vendor_id;
        if (version != MICROS_VIRTIO_MMIO_VERSION_MODERN) {
            continue;
        }

        if (dev_id == MICROS_VIRTIO_DEVICE_ID_RNG && !vfs_rng_present) {
            /* Record metadata and leave MMIO unmapped so dynamic RS drivers
             * (/sbin/virtio-rngd) can claim exclusive ownership at any time. */
            vfs_rng_present = true;
            vfs_rng_slot_index = slot;
            vfs_rng_mmio_base = entry->physical_base;
            vfs_rng_irq_source = entry->irq_source;
        } else if (
            dev_id == MICROS_VIRTIO_DEVICE_ID_9P
            && vfs_p9_count < MICROS_PLATFORM_MAX_P9_DEVICES
        ) {
            uint32_t idx = vfs_p9_count;

            if (!vp_ensure_p9_dma_pinned()) {
                continue;
            }
            req.quiesce_offset = MICROS_VIRTIO_MMIO_REG_STATUS;
            req.quiesce_value = 0U;
            va = 0U;
            if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
                continue;
            }
            if (
                micros_virtio_9p_init_mapped(
                    &vfs_p9_devs[idx],
                    &vp_dma_storage()->p9.queues.queues[idx],
                    &vfs_p9_mmio_ops,
                    (uintptr_t)va,
                    entry->physical_base,
                    idx,
                    slot,
                    entry->irq_source
                )
            ) {
                ss->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
                ss->tag_len = vfs_p9_devs[idx].info.tag_len;
                vp_copy_str(ss->tag, sizeof(ss->tag), vfs_p9_devs[idx].info.tag);
                ++vfs_p9_count;
            } else {
                (void)micros_runtime_device_mmio_unmap(va);
            }
        } else if (
            dev_id == MICROS_VIRTIO_DEVICE_ID_BLOCK
            && vfs_blk_count < MICROS_PLATFORM_MAX_BLK_DEVICES
        ) {
            uint32_t idx = vfs_blk_count;
            struct micros_virtio_blk_dma *bdma = &vp_dma_storage()->blks[idx];

            req.quiesce_offset = MICROS_VIRTIO_MMIO_REG_STATUS;
            req.quiesce_value = 0U;
            va = 0U;
            if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
                continue;
            }
            vp_clear(&vfs_blk_dma_regions[idx], sizeof(vfs_blk_dma_regions[idx]));
            vfs_blk_dma_regions[idx].va_base = (uintptr_t)bdma;
            vfs_blk_dma_regions[idx].page_count =
                sizeof(*bdma) / MICROS_VIRTIO_DMA_PAGE_SIZE;
            if (
                micros_runtime_device_dma_pin(
                    vfs_blk_dma_regions[idx].va_base,
                    vfs_blk_dma_regions[idx].page_count,
                    vfs_blk_dma_regions[idx].pas
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                (void)micros_runtime_device_mmio_unmap(va);
                continue;
            }
            vfs_blk_mmio_ops[idx] = micros_virtio_user_make_ops(&vfs_blk_dma_regions[idx]);
            if (
                micros_virtio_blk_init_mapped(
                    &vfs_blk_devs[idx],
                    bdma,
                    &vfs_blk_mmio_ops[idx],
                    (uintptr_t)va,
                    slot,
                    entry->irq_source
                )
            ) {
                vfs_blk_phys_bases[idx] = entry->physical_base;
                ss->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
                ++vfs_blk_count;
            } else {
                (void)micros_runtime_device_mmio_unmap(va);
                (void)micros_runtime_device_dma_unpin(
                    vfs_blk_dma_regions[idx].va_base,
                    vfs_blk_dma_regions[idx].page_count
                );
            }
        }
    }
}

void vfs_periph_probe_early(void)
{
    vp_ensure_probed();
}

void vfs_periph_set_primary_blk_present(bool present)
{
    vfs_primary_blk_present = present;
}

void vfs_periph_overlay_platform_snapshot(struct micros_platform_snapshot *snap)
{
    struct micros_device_slot_snapshot live_slots;
    bool have_live = false;

    if (snap == NULL) {
        return;
    }
    vp_ensure_probed();
    vp_clear(&live_slots, sizeof(live_slots));
    if (micros_runtime_device_query_slots(&live_slots) == MICROS_SYSCALL_ABI_OK) {
        have_live = true;
    }
    if (vfs_rng_present || vfs_rng_driver_active) {
        snap->flags |= MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT;
        if (vfs_rng_driver_active) {
            snap->flags |= MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_DYNAMIC;
        }
        snap->rng_slot_index = vfs_rng_slot_index;
        snap->rng_mmio_base = vfs_rng_mmio_base;
        snap->rng_irq_source = vfs_rng_irq_source;
        snap->rng_bytes_generated = vfs_rng_bytes_generated;
    }
    snap->p9_device_count = vfs_p9_count;
    snap->blk_device_count = vfs_blk_count;
    for (uint32_t i = 0U; i < vfs_slot_count && i < snap->virtio_slot_count; ++i) {
        vp_copy(&snap->virtio_slots[i], &vfs_slot_snaps[i], sizeof(snap->virtio_slots[i]));
        if (have_live && i < live_slots.slot_count) {
            if ((live_slots.slots[i].flags & MICROS_DEVICE_SLOT_FLAG_CLAIMED) != 0U) {
                snap->virtio_slots[i].flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
            }
        }
    }
}

static void vp_wipe_volatile(void *dst, size_t len)
{
    volatile uint8_t *b = (volatile uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
}

bool vfs_periph_rng_driver_feed(
    micros_endpoint_t driver_ep,
    const uint8_t *buf,
    size_t len
)
{
    if (
        driver_ep == MICROS_ENDPOINT_NONE
        || buf == NULL
        || len == 0U
        || len > MICROS_PLATFORM_ENTROPY_MAX_BYTES
    ) {
        return false;
    }
    vp_ensure_probed();
    if (vfs_rng_driver_active && vfs_rng_driver_endpoint != driver_ep) {
        vp_wipe_volatile(vfs_rng_driver_pool, sizeof(vfs_rng_driver_pool));
        vfs_rng_driver_head = 0U;
        vfs_rng_driver_len = 0U;
    }
    vfs_rng_driver_active = true;
    vfs_rng_driver_endpoint = driver_ep;
    for (size_t i = 0U; i < len; ++i) {
        if (vfs_rng_driver_len >= VFS_RNG_DRIVER_POOL_CAP) {
            /* Overwrite oldest byte so ring always holds freshest hardware entropy. */
            vfs_rng_driver_pool[vfs_rng_driver_head] = buf[i];
            vfs_rng_driver_head = (vfs_rng_driver_head + 1U) % VFS_RNG_DRIVER_POOL_CAP;
        } else {
            size_t tail = (vfs_rng_driver_head + vfs_rng_driver_len) % VFS_RNG_DRIVER_POOL_CAP;
            vfs_rng_driver_pool[tail] = buf[i];
            ++vfs_rng_driver_len;
        }
    }
    return true;
}

uint32_t vfs_periph_rng_driver_need(micros_endpoint_t driver_ep)
{
    if (driver_ep == MICROS_ENDPOINT_NONE) {
        return 0U;
    }
    if (!vfs_rng_driver_active || vfs_rng_driver_endpoint != driver_ep) {
        return MICROS_PLATFORM_ENTROPY_MAX_BYTES;
    }
    if (vfs_rng_driver_len + MICROS_PLATFORM_ENTROPY_MAX_BYTES <= VFS_RNG_DRIVER_POOL_CAP) {
        return MICROS_PLATFORM_ENTROPY_MAX_BYTES;
    }
    return 0U;
}

void vfs_periph_rng_driver_detach(micros_endpoint_t driver_ep)
{
    if (vfs_rng_driver_active && vfs_rng_driver_endpoint == driver_ep) {
        vp_wipe_volatile(vfs_rng_driver_pool, sizeof(vfs_rng_driver_pool));
        vfs_rng_driver_active = false;
        vfs_rng_driver_endpoint = MICROS_ENDPOINT_NONE;
        vfs_rng_driver_head = 0U;
        vfs_rng_driver_len = 0U;
    }
}

bool vfs_periph_read_hw_entropy(uint8_t *buf, size_t len)
{
    struct micros_device_mmio_map_request req;
    struct micros_virtio_dma_region dma_reg;
    struct micros_virtio_mmio_ops ops;
    struct micros_virtio_rng_device dev;
    uint64_t va = 0U;
    bool ok = false;

    if (buf == NULL || len == 0U || len > MICROS_PLATFORM_ENTROPY_MAX_BYTES) {
        return false;
    }
    vp_ensure_probed();
    if (vfs_rng_driver_active) {
        if (vfs_rng_driver_len < len) {
            return false;
        }
        for (size_t i = 0U; i < len; ++i) {
            buf[i] = vfs_rng_driver_pool[vfs_rng_driver_head];
            ((volatile uint8_t *)vfs_rng_driver_pool)[vfs_rng_driver_head] = 0U;
            vfs_rng_driver_head = (vfs_rng_driver_head + 1U) % VFS_RNG_DRIVER_POOL_CAP;
            --vfs_rng_driver_len;
        }
        vfs_rng_bytes_generated += len;
        return true;
    }
    if (!vfs_rng_present || vfs_rng_mmio_base == 0U) {
        return false;
    }
    vp_clear(&req, sizeof(req));
    req.version = MICROS_DEVICE_CONTROL_VERSION;
    req.physical_base = vfs_rng_mmio_base;
    req.length = 4096U;
    req.quiesce_offset = MICROS_VIRTIO_MMIO_REG_STATUS;
    req.quiesce_value = 0U;
    if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    struct micros_virtio_rng_dma *rng_dma = &vp_dma_storage()->rng;
    vp_clear(&dma_reg, sizeof(dma_reg));
    dma_reg.va_base = (uintptr_t)rng_dma;
    dma_reg.page_count = sizeof(*rng_dma) / MICROS_VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(dma_reg.va_base, dma_reg.page_count, dma_reg.pas)
            != MICROS_SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_device_mmio_unmap(va);
        return false;
    }
    ops = micros_virtio_user_make_ops(&dma_reg);
    if (
        micros_virtio_rng_init_mapped(
            &dev, rng_dma, &ops, (uintptr_t)va, vfs_rng_slot_index, vfs_rng_irq_source
        )
    ) {
        ok = micros_virtio_rng_read_bytes(&dev, &ops, buf, len);
        micros_virtio_rng_quiesce(&dev, &ops);
    }
    /* Strict teardown order: quiesce/unmap MMIO before unpinning DMA. */
    (void)micros_runtime_device_mmio_unmap(va);
    (void)micros_runtime_device_dma_unpin(dma_reg.va_base, dma_reg.page_count);
    if (ok) {
        vfs_rng_bytes_generated += len;
    }
    return ok;
}

bool vfs_periph_p9_info(
    uint32_t device_index,
    struct micros_p9_device_info *out
)
{
    if (out == NULL) {
        return false;
    }
    vp_clear(out, sizeof(*out));
    vp_ensure_probed();
    if (device_index >= vfs_p9_count || !vfs_p9_devs[device_index].initialized) {
        return false;
    }
    vp_copy(out, &vfs_p9_devs[device_index].info, sizeof(*out));
    return out->version == MICROS_PLATFORM_CONTROL_VERSION;
}

bool vfs_periph_p9_transact(
    uint32_t device_index,
    const uint8_t *tx,
    uint32_t tx_len,
    uint8_t *rx,
    uint32_t rx_cap,
    uint32_t *rx_len_out
)
{
    uint32_t got = 0U;

    if (
        tx == NULL
        || rx == NULL
        || rx_len_out == NULL
        || tx_len < MICROS_P9_MIN_MESSAGE_SIZE
        || tx_len > MICROS_P9_MAX_MESSAGE_SIZE
        || rx_cap < MICROS_P9_MIN_MESSAGE_SIZE
        || rx_cap > MICROS_P9_MAX_MESSAGE_SIZE
    ) {
        return false;
    }
    *rx_len_out = 0U;
    vp_ensure_probed();
    if (
        !vfs_p9_dma_pinned
        || device_index >= vfs_p9_count
        || !vfs_p9_devs[device_index].initialized
    ) {
        return false;
    }
    struct micros_virtio_9p_bounce *bounce = &vp_dma_storage()->p9.bounce;
    vp_copy(bounce->tx, tx, tx_len);
    if (
        !micros_virtio_9p_transact(
            &vfs_p9_devs[device_index],
            bounce,
            &vfs_p9_mmio_ops,
            tx_len,
            rx_cap,
            &got
        )
    ) {
        return false;
    }
    vp_copy(rx, bounce->rx, got);
    *rx_len_out = got;
    return true;
}

bool vfs_periph_blk_info(
    uint32_t device_index,
    struct micros_platform_blk_info *out
)
{
    const struct micros_virtio_blk_device *dev;
    uint32_t flags = 0U;

    if (out == NULL) {
        return false;
    }
    vp_clear(out, sizeof(*out));
    vp_ensure_probed();
    if (device_index >= vfs_blk_count || !vfs_blk_devs[device_index].initialized) {
        return false;
    }
    dev = &vfs_blk_devs[device_index];
    if ((dev->info.flags & MICROS_BLK_INFO_FLAG_READ_ONLY) != 0U) {
        flags |= MICROS_PLATFORM_BLK_FLAG_READ_ONLY;
    }
    if ((dev->info.flags & MICROS_BLK_INFO_FLAG_FLUSH) != 0U) {
        flags |= MICROS_PLATFORM_BLK_FLAG_FLUSH;
    }
    if (vfs_primary_blk_present) {
        flags |= MICROS_PLATFORM_BLK_FLAG_PRIMARY_PRESENT;
    }
    out->version = MICROS_PLATFORM_BLK_INFO_VERSION;
    out->device_index = device_index;
    out->slot_index = dev->slot_index;
    out->irq_source = dev->irq_source;
    out->flags = flags;
    out->sector_size = dev->info.sector_size;
    out->max_transfer_sectors = dev->info.max_transfer_sectors;
    out->mmio_base = vfs_blk_phys_bases[device_index];
    out->capacity_sectors = dev->info.capacity_sectors;
    return true;
}

bool vfs_periph_blk_transfer(
    uint32_t device_index,
    uint32_t direction,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *buf
)
{
    size_t byte_len;

    if (
        buf == NULL
        || sector_count == 0U
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
        || (direction != MICROS_BLK_TRANSFER_READ && direction != MICROS_BLK_TRANSFER_WRITE)
    ) {
        return false;
    }
    vp_ensure_probed();
    if (device_index >= vfs_blk_count || !vfs_blk_devs[device_index].initialized) {
        return false;
    }
    struct micros_virtio_blk_dma *bdma = &vp_dma_storage()->blks[device_index];
    byte_len = (size_t)sector_count * MICROS_BLK_SECTOR_SIZE;
    if (direction == MICROS_BLK_TRANSFER_WRITE) {
        vp_copy(bdma->bounce, buf, byte_len);
    }
    if (
        !micros_virtio_blk_transfer(
            &vfs_blk_devs[device_index],
            &vfs_blk_mmio_ops[device_index],
            (enum micros_blk_transfer_direction)direction,
            lba,
            sector_count
        )
    ) {
        return false;
    }
    if (direction == MICROS_BLK_TRANSFER_READ) {
        vp_copy(buf, bdma->bounce, byte_len);
    }
    return true;
}

bool vfs_periph_blk_flush(uint32_t device_index)
{
    vp_ensure_probed();
    if (device_index >= vfs_blk_count || !vfs_blk_devs[device_index].initialized) {
        return false;
    }
    return micros_virtio_blk_flush(
        &vfs_blk_devs[device_index],
        &vfs_blk_mmio_ops[device_index]
    );
}
