#include "servers/vfs/vfs_virtio_periph.h"

#ifndef MICROS_VFS_BUILTIN_SECONDARY_FS
#ifdef MICROS_BUILD_FULL_OS
#define MICROS_VFS_BUILTIN_SECONDARY_FS 0
#else
#define MICROS_VFS_BUILTIN_SECONDARY_FS 1
#endif
#endif
#if MICROS_VFS_BUILTIN_SECONDARY_FS
#include "lib/virtio/virtio_9p.h"
#endif
#include "lib/virtio/virtio_blk.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "lib/virtio/virtio_rng.h"
#include "micros/blk.h"
#include "micros/device_control.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"

#if MICROS_VFS_BUILTIN_SECONDARY_FS
struct vfs_p9_dma_arena {
    struct virtio_9p_queue_pool queues;
    struct virtio_9p_bounce bounce;
};

_Static_assert(
    sizeof(struct vfs_p9_dma_arena) == 7U * 4096U,
    "vfs_p9_dma_arena must occupy exactly 7 DMA pages"
);
#endif

struct vfs_periph_dma_storage {
    struct virtio_rng_dma rng;
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    struct vfs_p9_dma_arena p9;
#endif
    struct virtio_blk_dma blks[PLATFORM_MAX_BLK_DEVICES];
};

static uint8_t vfs_periph_dma_raw[
    sizeof(struct vfs_periph_dma_storage) + VIRTIO_DMA_PAGE_SIZE
];

static struct vfs_periph_dma_storage *vp_dma_storage(void)
{
    return (struct vfs_periph_dma_storage *)virtio_align_page(vfs_periph_dma_raw);
}

#if MICROS_VFS_BUILTIN_SECONDARY_FS
static struct virtio_dma_region vfs_p9_dma_region;
static struct virtio_mmio_ops vfs_p9_mmio_ops;
static bool vfs_p9_dma_pinned;
static struct virtio_9p_device vfs_p9_devs[PLATFORM_MAX_P9_DEVICES];
#endif

static struct virtio_dma_region vfs_blk_dma_regions[PLATFORM_MAX_BLK_DEVICES];
static struct virtio_mmio_ops vfs_blk_mmio_ops[PLATFORM_MAX_BLK_DEVICES];
static struct virtio_blk_device vfs_blk_devs[PLATFORM_MAX_BLK_DEVICES];
static uint64_t vfs_blk_phys_bases[PLATFORM_MAX_BLK_DEVICES];
static uint32_t vfs_blk_count;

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
static endpoint_t vfs_rng_driver_endpoint;
static uint8_t vfs_rng_driver_pool[VFS_RNG_DRIVER_POOL_CAP];
static size_t vfs_rng_driver_head;
static size_t vfs_rng_driver_len;

static bool vfs_primary_blk_present;
static bool vfs_periph_probed;
static uint32_t vfs_slot_count;
static struct platform_virtio_slot_snapshot vfs_slot_snaps[FDT_MAX_VIRTIO_SLOTS];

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

#if MICROS_VFS_BUILTIN_SECONDARY_FS
static bool vp_ensure_p9_dma_pinned(void)
{
    struct vfs_p9_dma_arena *arena = &vp_dma_storage()->p9;

    if (vfs_p9_dma_pinned) {
        return true;
    }
    vp_clear(&vfs_p9_dma_region, sizeof(vfs_p9_dma_region));
    vfs_p9_dma_region.va_base = (uintptr_t)arena;
    vfs_p9_dma_region.page_count = sizeof(*arena) / VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(
            vfs_p9_dma_region.va_base,
            vfs_p9_dma_region.page_count,
            vfs_p9_dma_region.pas
        ) != SYSCALL_ABI_OK
    ) {
        vp_clear(&vfs_p9_dma_region, sizeof(vfs_p9_dma_region));
        return false;
    }
    vfs_p9_mmio_ops = virtio_user_make_ops(&vfs_p9_dma_region);
    vfs_p9_dma_pinned = true;
    return true;
}
#else
static uint8_t vp_p9_cfg_read8(uintptr_t va, uint32_t off)
{
    return virtio_user_mmio_read8(NULL, va, VIRTIO_MMIO_REG_CONFIG + off);
}

static void vp_probe_p9_tag_unclaimed(
    uintptr_t va,
    struct platform_virtio_slot_snapshot *ss
)
{
    for (uint32_t attempt = 0U; attempt < 16U; ++attempt) {
        uint32_t gen0 = virtio_user_mmio_read32(NULL, va, VIRTIO_MMIO_REG_CONFIG_GENERATION);
        uint32_t tlen;
        uint32_t gen1;
        uint8_t raw[P9_MOUNT_TAG_BUF];
        char tag[P9_MOUNT_TAG_BUF];

        virtio_user_fence(NULL);
        tlen = (uint32_t)vp_p9_cfg_read8(va, 0U) | ((uint32_t)vp_p9_cfg_read8(va, 1U) << 8);
        if (tlen == 0U || tlen > P9_MOUNT_TAG_MAX) {
            virtio_user_fence(NULL);
            gen1 = virtio_user_mmio_read32(NULL, va, VIRTIO_MMIO_REG_CONFIG_GENERATION);
            if (gen0 == gen1) {
                return;
            }
            continue;
        }
        for (uint32_t i = 0U; i < tlen; ++i) {
            raw[i] = vp_p9_cfg_read8(va, 2U + i);
        }
        virtio_user_fence(NULL);
        gen1 = virtio_user_mmio_read32(NULL, va, VIRTIO_MMIO_REG_CONFIG_GENERATION);
        if (gen0 != gen1) {
            continue;
        }
        vp_clear(tag, sizeof(tag));
        for (uint32_t i = 0U; i < tlen; ++i) {
            uint8_t ch = raw[i];

            if (ch < 0x20U || ch > 0x7eU || ch == (uint8_t)'/') {
                return;
            }
            tag[i] = (char)ch;
        }
        ss->tag_len = tlen;
        vp_copy_str(ss->tag, sizeof(ss->tag), tag);
        return;
    }
}
#endif

static void vp_ensure_probed(void)
{
    struct device_slot_snapshot snap;

    if (vfs_periph_probed) {
        return;
    }
    vfs_periph_probed = true;
    vp_clear(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != SYSCALL_ABI_OK) {
        return;
    }
    vfs_slot_count = 0U;
    for (uint32_t i = 0U; i < snap.slot_count && vfs_slot_count < FDT_MAX_VIRTIO_SLOTS; ++i) {
        if (snap.slots[i].bus_kind != DEVICE_BUS_VIRTIO_MMIO) {
            continue;
        }
        vp_clear(&vfs_slot_snaps[vfs_slot_count], sizeof(vfs_slot_snaps[vfs_slot_count]));
        vfs_slot_snaps[vfs_slot_count].base = snap.slots[i].physical_base;
        vfs_slot_snaps[vfs_slot_count].size = snap.slots[i].length;
        vfs_slot_snaps[vfs_slot_count].irq_source = snap.slots[i].irq_source;
        ++vfs_slot_count;
    }

    /*
     * Probe descending by FDT slot index so QEMU virt's CLI order maps
     * deterministically to secondary VirtIO-Blk disks (hd1 -> 0, hd2 -> 1).
     */
    for (uint32_t rev = vfs_slot_count; rev > 0U; --rev) {
        uint32_t slot = rev - 1U;
        const struct device_slot_entry *entry = NULL;
        struct platform_virtio_slot_snapshot *ss = &vfs_slot_snaps[slot];
        struct device_mmio_map_request req;
        uint64_t va = 0U;
        uint32_t magic;
        uint32_t version;
        uint32_t dev_id;
        uint32_t vendor_id;

        for (uint32_t k = 0U; k < snap.slot_count; ++k) {
            if (snap.slots[k].bus_kind == DEVICE_BUS_VIRTIO_MMIO
                && snap.slots[k].physical_base == ss->base) {
                entry = &snap.slots[k];
                break;
            }
        }
        if (
            entry == NULL
            || entry->physical_base == 0U
            || entry->length < 4096U
        ) {
            continue;
        }
        if ((entry->flags & DEVICE_SLOT_FLAG_CLAIMED) != 0U) {
            ss->flags |= PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
            continue;
        }

        vp_clear(&req, sizeof(req));
        req.version = DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        req.quiesce_offset = DEVICE_QUIESCE_NONE;
        req.quiesce_value = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
            ss->flags |= PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
            continue;
        }
        magic = virtio_user_mmio_read32(NULL, (uintptr_t)va, VIRTIO_MMIO_REG_MAGIC_VALUE);
        version = virtio_user_mmio_read32(NULL, (uintptr_t)va, VIRTIO_MMIO_REG_VERSION);
        dev_id = virtio_user_mmio_read32(NULL, (uintptr_t)va, VIRTIO_MMIO_REG_DEVICE_ID);
        vendor_id = virtio_user_mmio_read32(NULL, (uintptr_t)va, VIRTIO_MMIO_REG_VENDOR_ID);
#if !MICROS_VFS_BUILTIN_SECONDARY_FS
        if (magic == VIRTIO_MMIO_MAGIC && version == VIRTIO_MMIO_VERSION_MODERN
            && dev_id == VIRTIO_DEVICE_ID_9P) {
            vp_probe_p9_tag_unclaimed((uintptr_t)va, ss);
        }
#endif
        (void)micros_runtime_device_mmio_unmap(va);

        if (magic != VIRTIO_MMIO_MAGIC) {
            continue;
        }
        ss->flags |= PLATFORM_VIRTIO_SLOT_FLAG_MAGIC_OK;
        ss->version = version;
        ss->device_id = dev_id;
        ss->vendor_id = vendor_id;
        if (version != VIRTIO_MMIO_VERSION_MODERN) {
            continue;
        }

        if (dev_id == VIRTIO_DEVICE_ID_RNG && !vfs_rng_present) {
            /* Record metadata and leave MMIO unmapped so dynamic RS drivers
             * (/sbin/virtio-rngd) can claim exclusive ownership at any time. */
            vfs_rng_present = true;
            vfs_rng_slot_index = slot;
            vfs_rng_mmio_base = entry->physical_base;
            vfs_rng_irq_source = entry->irq_source;
        } else if (
            dev_id == VIRTIO_DEVICE_ID_9P
            && vfs_p9_count < PLATFORM_MAX_P9_DEVICES
        ) {
#if MICROS_VFS_BUILTIN_SECONDARY_FS
            uint32_t idx = vfs_p9_count;

            if (!vp_ensure_p9_dma_pinned()) {
                continue;
            }
            req.quiesce_offset = VIRTIO_MMIO_REG_STATUS;
            req.quiesce_value = 0U;
            va = 0U;
            if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
                continue;
            }
            if (
                virtio_9p_init_mapped(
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
                ss->flags |= PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
                ss->tag_len = vfs_p9_devs[idx].info.tag_len;
                vp_copy_str(ss->tag, sizeof(ss->tag), vfs_p9_devs[idx].info.tag);
                ++vfs_p9_count;
            } else {
                (void)micros_runtime_device_mmio_unmap(va);
            }
#else
            /* Leave VirtIO-9p MMIO unclaimed so RS-supervised /sbin/p9fsd can claim
             * exclusive MMIO + 7-page DMA ownership via DEVICE_CONTROL (ADR-0277). */
            ++vfs_p9_count;
#endif
        } else if (
            dev_id == VIRTIO_DEVICE_ID_BLOCK
            && vfs_blk_count < PLATFORM_MAX_BLK_DEVICES
        ) {
            uint32_t idx = vfs_blk_count;
            struct virtio_blk_dma *bdma = &vp_dma_storage()->blks[idx];

            req.quiesce_offset = VIRTIO_MMIO_REG_STATUS;
            req.quiesce_value = 0U;
            va = 0U;
            if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
                continue;
            }
            vp_clear(&vfs_blk_dma_regions[idx], sizeof(vfs_blk_dma_regions[idx]));
            vfs_blk_dma_regions[idx].va_base = (uintptr_t)bdma;
            vfs_blk_dma_regions[idx].page_count =
                sizeof(*bdma) / VIRTIO_DMA_PAGE_SIZE;
            if (
                micros_runtime_device_dma_pin(
                    vfs_blk_dma_regions[idx].va_base,
                    vfs_blk_dma_regions[idx].page_count,
                    vfs_blk_dma_regions[idx].pas
                ) != SYSCALL_ABI_OK
            ) {
                (void)micros_runtime_device_mmio_unmap(va);
                continue;
            }
            vfs_blk_mmio_ops[idx] = virtio_user_make_ops(&vfs_blk_dma_regions[idx]);
            if (
                virtio_blk_init_mapped(
                    &vfs_blk_devs[idx],
                    bdma,
                    &vfs_blk_mmio_ops[idx],
                    (uintptr_t)va,
                    slot,
                    entry->irq_source
                )
            ) {
                vfs_blk_phys_bases[idx] = entry->physical_base;
                ss->flags |= PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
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

void vfs_periph_overlay_platform_snapshot(struct platform_snapshot *snap)
{
    struct device_slot_snapshot live_slots;
    bool have_live = false;

    if (snap == NULL) {
        return;
    }
    vp_ensure_probed();
    vp_clear(&live_slots, sizeof(live_slots));
    if (micros_runtime_device_query_slots(&live_slots) == SYSCALL_ABI_OK) {
        have_live = true;
    }
    if (vfs_rng_present || vfs_rng_driver_active) {
        snap->flags |= PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT;
        if (vfs_rng_driver_active) {
            snap->flags |= PLATFORM_SNAPSHOT_FLAG_RNG_DYNAMIC;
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
        if (have_live) {
            for (uint32_t k = 0U; k < live_slots.slot_count; ++k) {
                if (live_slots.slots[k].bus_kind == DEVICE_BUS_VIRTIO_MMIO
                    && live_slots.slots[k].physical_base == snap->virtio_slots[i].base
                    && (live_slots.slots[k].flags & DEVICE_SLOT_FLAG_CLAIMED) != 0U) {
                    snap->virtio_slots[i].flags |= PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
                    break;
                }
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
    endpoint_t driver_ep,
    const uint8_t *buf,
    size_t len
)
{
    if (
        driver_ep == ENDPOINT_NONE
        || buf == NULL
        || len == 0U
        || len > PLATFORM_ENTROPY_MAX_BYTES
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

uint32_t vfs_periph_rng_driver_need(endpoint_t driver_ep)
{
    if (driver_ep == ENDPOINT_NONE) {
        return 0U;
    }
    if (!vfs_rng_driver_active || vfs_rng_driver_endpoint != driver_ep) {
        return PLATFORM_ENTROPY_MAX_BYTES;
    }
    if (vfs_rng_driver_len + PLATFORM_ENTROPY_MAX_BYTES <= VFS_RNG_DRIVER_POOL_CAP) {
        return PLATFORM_ENTROPY_MAX_BYTES;
    }
    return 0U;
}

void vfs_periph_rng_driver_detach(endpoint_t driver_ep)
{
    if (vfs_rng_driver_active && vfs_rng_driver_endpoint == driver_ep) {
        vp_wipe_volatile(vfs_rng_driver_pool, sizeof(vfs_rng_driver_pool));
        vfs_rng_driver_active = false;
        vfs_rng_driver_endpoint = ENDPOINT_NONE;
        vfs_rng_driver_head = 0U;
        vfs_rng_driver_len = 0U;
    }
}

bool vfs_periph_read_hw_entropy(uint8_t *buf, size_t len)
{
    struct device_mmio_map_request req;
    struct virtio_dma_region dma_reg;
    struct virtio_mmio_ops ops;
    struct virtio_rng_device dev;
    uint64_t va = 0U;
    bool ok = false;

    if (buf == NULL || len == 0U || len > PLATFORM_ENTROPY_MAX_BYTES) {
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
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = vfs_rng_mmio_base;
    req.length = 4096U;
    req.quiesce_offset = VIRTIO_MMIO_REG_STATUS;
    req.quiesce_value = 0U;
    if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
        return false;
    }
    struct virtio_rng_dma *rng_dma = &vp_dma_storage()->rng;
    vp_clear(&dma_reg, sizeof(dma_reg));
    dma_reg.va_base = (uintptr_t)rng_dma;
    dma_reg.page_count = sizeof(*rng_dma) / VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(dma_reg.va_base, dma_reg.page_count, dma_reg.pas)
            != SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_device_mmio_unmap(va);
        return false;
    }
    ops = virtio_user_make_ops(&dma_reg);
    if (
        virtio_rng_init_mapped(
            &dev, rng_dma, &ops, (uintptr_t)va, vfs_rng_slot_index, vfs_rng_irq_source
        )
    ) {
        ok = virtio_rng_read_bytes(&dev, &ops, buf, len);
        virtio_rng_quiesce(&dev, &ops);
    }
    /* Strict teardown order: quiesce/unmap MMIO before unpinning DMA. */
    (void)micros_runtime_device_mmio_unmap(va);
    (void)micros_runtime_device_dma_unpin(dma_reg.va_base, dma_reg.page_count);
    if (ok) {
        vfs_rng_bytes_generated += len;
    }
    return ok;
}

#if MICROS_VFS_BUILTIN_SECONDARY_FS
bool vfs_periph_p9_info(
    uint32_t device_index,
    struct p9_device_info *out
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
    return out->version == PLATFORM_CONTROL_VERSION;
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
        || tx_len < P9_MIN_MESSAGE_SIZE
        || tx_len > P9_MAX_MESSAGE_SIZE
        || rx_cap < P9_MIN_MESSAGE_SIZE
        || rx_cap > P9_MAX_MESSAGE_SIZE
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
    struct virtio_9p_bounce *bounce = &vp_dma_storage()->p9.bounce;
    vp_copy(bounce->tx, tx, tx_len);
    if (
        !virtio_9p_transact(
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
#endif

bool vfs_periph_blk_info(
    uint32_t device_index,
    struct platform_blk_info *out
)
{
    const struct virtio_blk_device *dev;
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
    if ((dev->info.flags & BLK_INFO_FLAG_READ_ONLY) != 0U) {
        flags |= PLATFORM_BLK_FLAG_READ_ONLY;
    }
    if ((dev->info.flags & BLK_INFO_FLAG_FLUSH) != 0U) {
        flags |= PLATFORM_BLK_FLAG_FLUSH;
    }
    if (vfs_primary_blk_present) {
        flags |= PLATFORM_BLK_FLAG_PRIMARY_PRESENT;
    }
    out->version = PLATFORM_BLK_INFO_VERSION;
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
        || sector_count > BLK_MAX_TRANSFER_SECTORS
        || (direction != BLK_TRANSFER_READ && direction != BLK_TRANSFER_WRITE)
    ) {
        return false;
    }
    vp_ensure_probed();
    if (device_index >= vfs_blk_count || !vfs_blk_devs[device_index].initialized) {
        return false;
    }
    struct virtio_blk_dma *bdma = &vp_dma_storage()->blks[device_index];
    byte_len = (size_t)sector_count * BLK_SECTOR_SIZE;
    if (direction == BLK_TRANSFER_WRITE) {
        vp_copy(bdma->bounce, buf, byte_len);
    }
    if (
        !virtio_blk_transfer(
            &vfs_blk_devs[device_index],
            &vfs_blk_mmio_ops[device_index],
            (enum blk_transfer_direction)direction,
            lba,
            sector_count
        )
    ) {
        return false;
    }
    if (direction == BLK_TRANSFER_READ) {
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
    return virtio_blk_flush(
        &vfs_blk_devs[device_index],
        &vfs_blk_mmio_ops[device_index]
    );
}
