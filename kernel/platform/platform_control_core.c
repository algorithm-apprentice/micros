#include "kernel/platform/platform_control_core.h"

#include "micros/bootstrap.h"

static void pc_clear_bytes(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
}

static void pc_copy_bytes(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static void pc_copy_str(char *dst, size_t cap, const char *src)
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

void micros_platform_control_reset(struct micros_platform_control_state *state)
{
    if (state != NULL) {
        pc_clear_bytes(state, sizeof(*state));
    }
}

void micros_platform_control_probe_slots(
    struct micros_platform_control_state *state,
    struct micros_virtio_rng_dma *rng_dma,
    struct micros_virtio_9p_queue_dma p9_qdmas[MICROS_PLATFORM_MAX_P9_DEVICES],
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_platform_info *platform
)
{
    size_t count;

    if (state == NULL || ops == NULL || ops->read32 == NULL || platform == NULL) {
        return;
    }
    micros_platform_control_reset(state);
    count = platform->virtio_slot_count;
    if (count > MICROS_FDT_MAX_VIRTIO_SLOTS) {
        count = MICROS_FDT_MAX_VIRTIO_SLOTS;
    }
    state->slot_count = count;

    for (size_t i = 0U; i < count; ++i) {
        const struct micros_fdt_virtio_slot *slot = &platform->virtio_slots[i];
        struct micros_platform_virtio_slot_snapshot *snap = &state->slots[i];
        uintptr_t base = (uintptr_t)slot->base;
        uint32_t magic;

        snap->base = slot->base;
        snap->size = slot->size;
        snap->irq_source = slot->irq_source;
        if (slot->base == 0U) {
            continue;
        }
        magic = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE);
        if (magic != MICROS_VIRTIO_MMIO_MAGIC) {
            continue;
        }
        snap->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_MAGIC_OK;
        snap->version = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_VERSION);
        snap->device_id = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_ID);
        snap->vendor_id = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_VENDOR_ID);

        if (
            snap->version == MICROS_VIRTIO_MMIO_VERSION_MODERN
            && snap->device_id == MICROS_VIRTIO_DEVICE_ID_RNG
            && !state->rng.initialized
            && rng_dma != NULL
        ) {
            if (micros_virtio_rng_init_slot(&state->rng, rng_dma, ops, (uint32_t)i, slot)) {
                snap->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
            }
        } else if (
            snap->version == MICROS_VIRTIO_MMIO_VERSION_MODERN
            && snap->device_id == MICROS_VIRTIO_DEVICE_ID_9P
            && state->p9_count < MICROS_PLATFORM_MAX_P9_DEVICES
            && p9_qdmas != NULL
        ) {
            uint32_t idx = state->p9_count;

            if (micros_virtio_9p_init_slot(
                    &state->p9_devices[idx], &p9_qdmas[idx], ops, idx, (uint32_t)i, slot
                )) {
                snap->flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
                snap->tag_len = state->p9_devices[idx].info.tag_len;
                pc_copy_str(snap->tag, sizeof(snap->tag), state->p9_devices[idx].info.tag);
                ++state->p9_count;
            }
        }
    }
    state->probed = true;
}

void micros_platform_control_probe_blk_slots(
    struct micros_platform_control_state *state,
    struct micros_virtio_blk_dma blk_dmas[MICROS_PLATFORM_MAX_BLK_DEVICES],
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_platform_info *platform,
    uintptr_t excluded_mmio_base
)
{
    size_t count;

    if (
        state == NULL
        || state->blk_probed
        || blk_dmas == NULL
        || ops == NULL
        || ops->read32 == NULL
        || platform == NULL
    ) {
        return;
    }
    count = platform->virtio_slot_count;
    if (count > MICROS_FDT_MAX_VIRTIO_SLOTS) {
        count = MICROS_FDT_MAX_VIRTIO_SLOTS;
    }
    state->blk_primary_present = excluded_mmio_base != 0U;
    state->blk_count = 0U;

    /* Scan descending by FDT base address so QEMU virt's CLI device order
     * maps deterministically to secondary disk indices (hd1 -> 0, hd2 -> 1). */
    for (size_t rev = count; rev > 0U && state->blk_count < MICROS_PLATFORM_MAX_BLK_DEVICES; --rev) {
        size_t i = rev - 1U;
        const struct micros_fdt_virtio_slot *slot = &platform->virtio_slots[i];
        uintptr_t base = (uintptr_t)slot->base;

        if (base == 0U || base == excluded_mmio_base) {
            continue;
        }
        if (
            state->probed
            && i < state->slot_count
            && (state->slots[i].flags & MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND) != 0U
        ) {
            continue;
        }
        if (
            ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE)
                != MICROS_VIRTIO_MMIO_MAGIC
            || ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_VERSION)
                != MICROS_VIRTIO_MMIO_VERSION_MODERN
            || ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_ID)
                != MICROS_VIRTIO_DEVICE_ID_BLOCK
        ) {
            continue;
        }
        uint32_t idx = state->blk_count;

        if (micros_virtio_blk_init_slot(
                &state->blk_devices[idx], &blk_dmas[idx], ops, (uint32_t)i, slot
            )) {
            if (state->probed && i < state->slot_count) {
                state->slots[i].flags |= MICROS_PLATFORM_VIRTIO_SLOT_FLAG_BOUND;
            }
            ++state->blk_count;
        }
    }
    state->blk_probed = true;
}

bool micros_platform_control_state_slot_is_bound(
    const struct micros_platform_control_state *state,
    uintptr_t mmio_base
)
{
    if (state == NULL || mmio_base == 0U) {
        return false;
    }
    if (state->rng.initialized && state->rng.mmio_base == mmio_base) {
        return true;
    }
    for (uint32_t i = 0U; i < state->p9_count && i < MICROS_PLATFORM_MAX_P9_DEVICES; ++i) {
        if (state->p9_devices[i].initialized && state->p9_devices[i].mmio_base == mmio_base) {
            return true;
        }
    }
    for (uint32_t i = 0U; i < state->blk_count && i < MICROS_PLATFORM_MAX_BLK_DEVICES; ++i) {
        if (state->blk_devices[i].initialized && state->blk_devices[i].mmio_base == mmio_base) {
            return true;
        }
    }
    return false;
}

enum micros_syscall_abi_result micros_platform_control_authorize(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process
)
{
    const struct micros_process *process = NULL;
    const struct micros_privilege_profile *profile = NULL;

    if (registry == NULL || objects == NULL) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        micros_process_resolve(objects, caller_process, &process)
            != MICROS_KERNEL_OBJECT_OK
        || process == NULL
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        process->privilege_profile != MICROS_PRIVILEGE_PROFILE_VFS
        || micros_privilege_profile_resolve(
            registry,
            process->privilege_profile,
            &profile
        ) != MICROS_ENDPOINT_OK
        || profile == NULL
        || (profile->kernel_operations & MICROS_KERNEL_OPERATION_PLATFORM_CONTROL) == 0U
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_platform_control_fill_snapshot(
    const struct micros_platform_control_state *state,
    const struct micros_platform_info *platform,
    uint64_t boot_hart_id,
    uint32_t online_harts,
    struct micros_platform_snapshot *out
)
{
    size_t cpu_count;
    size_t slot_count;

    if (state == NULL || platform == NULL || out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    pc_clear_bytes(out, sizeof(*out));
    out->version = MICROS_PLATFORM_SNAPSHOT_VERSION;
    out->size = (uint32_t)sizeof(*out);
    if (platform->from_fdt) {
        out->flags |= MICROS_PLATFORM_SNAPSHOT_FLAG_FROM_FDT;
    }
    if (platform->rtc.present) {
        out->flags |= MICROS_PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT;
        out->rtc_base = platform->rtc.base;
        out->rtc_size = platform->rtc.size;
        out->rtc_irq_source = platform->rtc.irq_source;
    }
    if (state->rng.initialized) {
        out->flags |= MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT;
        out->rng_slot_index = state->rng.slot_index;
        out->rng_mmio_base = (uint64_t)state->rng.mmio_base;
        out->rng_irq_source = state->rng.irq_source;
        out->rng_bytes_generated = state->rng.bytes_generated;
    }
    out->online_harts = online_harts;
    out->boot_hart_id = boot_hart_id;
    out->timebase_hz = platform->timebase_hz;
    pc_copy_str(out->model, sizeof(out->model), platform->model);
    pc_copy_str(out->compatible, sizeof(out->compatible), platform->compatible);

    cpu_count = platform->sv39_cpu_count;
    if (cpu_count > MICROS_FDT_MAX_CPUS) {
        cpu_count = MICROS_FDT_MAX_CPUS;
    }
    out->sv39_cpu_count = (uint32_t)cpu_count;
    for (size_t i = 0U; i < cpu_count; ++i) {
        out->sv39_hart_ids[i] = platform->sv39_hart_ids[i];
    }

    out->uart_kind = (uint32_t)platform->uart.kind;
    out->uart_page_base = platform->uart.page_base;
    out->uart_page_offset = platform->uart.page_offset;
    out->uart_mapped_length = platform->uart.mapped_length;
    out->uart_irq_source = platform->uart.irq_source;
    out->uart_reg_shift = platform->uart.reg_shift;
    out->uart_reg_io_width = platform->uart.reg_io_width;
    out->uart_clock_hz = platform->uart.clock_frequency;

    out->plic_base = platform->plic.base;
    out->plic_size = platform->plic.size;
    out->plic_target_hart = platform->plic.target_hart_id;
    out->plic_context = platform->plic.supervisor_context;
    out->plic_source_count = platform->plic.source_count;

    out->p9_device_count = state->p9_count;

    slot_count = state->probed ? state->slot_count : platform->virtio_slot_count;
    if (slot_count > MICROS_FDT_MAX_VIRTIO_SLOTS) {
        slot_count = MICROS_FDT_MAX_VIRTIO_SLOTS;
    }
    out->virtio_slot_count = (uint32_t)slot_count;
    out->blk_device_count = state->blk_count;
    out->fdt_ram_bytes = platform->fdt_ram_bytes;
    out->managed_ram_bytes = platform->managed_ram_bytes;
    out->clamped_ram_bytes = platform->clamped_ram_bytes;
    for (size_t i = 0U; i < slot_count; ++i) {
        if (state->probed) {
            pc_copy_bytes(&out->virtio_slots[i], &state->slots[i], sizeof(out->virtio_slots[i]));
        } else {
            out->virtio_slots[i].base = platform->virtio_slots[i].base;
            out->virtio_slots[i].size = platform->virtio_slots[i].size;
            out->virtio_slots[i].irq_source = platform->virtio_slots[i].irq_source;
        }
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_platform_control_read_entropy(
    struct micros_platform_control_state *state,
    const struct micros_virtio_mmio_ops *ops,
    uint8_t *out,
    size_t length
)
{
    if (
        state == NULL
        || out == NULL
        || length == 0U
        || length > MICROS_PLATFORM_ENTROPY_MAX_BYTES
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!state->rng.initialized) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!micros_virtio_rng_read_bytes(&state->rng, ops, out, length)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_platform_control_get_p9_info(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    struct micros_p9_device_info *out
)
{
    if (state == NULL || out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (device_index >= state->p9_count || device_index >= MICROS_PLATFORM_MAX_P9_DEVICES) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    if (!state->p9_devices[device_index].initialized) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    pc_copy_bytes(out, &state->p9_devices[device_index].info, sizeof(*out));
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_platform_control_validate_p9_transact(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    uint64_t tx_len,
    uint64_t rx_cap
)
{
    if (
        state == NULL
        || tx_len < MICROS_P9_MIN_MESSAGE_SIZE
        || tx_len > MICROS_P9_MAX_MESSAGE_SIZE
        || rx_cap < MICROS_P9_MIN_MESSAGE_SIZE
        || rx_cap > MICROS_P9_MAX_MESSAGE_SIZE
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (device_index >= state->p9_count || device_index >= MICROS_PLATFORM_MAX_P9_DEVICES) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    if (!state->p9_devices[device_index].initialized) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_platform_control_get_blk_info(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    struct micros_platform_blk_info *out
)
{
    const struct micros_virtio_blk_device *dev;

    if (state == NULL || out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (device_index >= state->blk_count || device_index >= MICROS_PLATFORM_MAX_BLK_DEVICES) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    dev = &state->blk_devices[device_index];
    if (!dev->initialized) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    pc_clear_bytes(out, sizeof(*out));
    out->version = MICROS_PLATFORM_BLK_INFO_VERSION;
    out->device_index = device_index;
    out->slot_index = dev->slot_index;
    out->irq_source = dev->irq_source;
    out->flags = 0U;
    if ((dev->info.flags & MICROS_BLK_INFO_FLAG_READ_ONLY) != 0U) {
        out->flags |= MICROS_PLATFORM_BLK_FLAG_READ_ONLY;
    }
    if ((dev->info.flags & MICROS_BLK_INFO_FLAG_FLUSH) != 0U) {
        out->flags |= MICROS_PLATFORM_BLK_FLAG_FLUSH;
    }
    if (state->blk_primary_present) {
        out->flags |= MICROS_PLATFORM_BLK_FLAG_PRIMARY_PRESENT;
    }
    out->sector_size = dev->info.sector_size;
    out->max_transfer_sectors = dev->info.max_transfer_sectors;
    out->mmio_base = (uint64_t)dev->mmio_base;
    out->capacity_sectors = dev->info.capacity_sectors;
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_platform_control_validate_blk_transfer(
    const struct micros_platform_control_state *state,
    uint32_t device_index,
    uint64_t direction,
    uint64_t lba,
    uint64_t sector_count
)
{
    const struct micros_virtio_blk_device *dev;

    if (state == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (device_index >= state->blk_count || device_index >= MICROS_PLATFORM_MAX_BLK_DEVICES) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    dev = &state->blk_devices[device_index];
    if (!dev->initialized || dev->async_pending) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        (direction != MICROS_BLK_TRANSFER_READ && direction != MICROS_BLK_TRANSFER_WRITE)
        || sector_count == 0U
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (
        direction == MICROS_BLK_TRANSFER_WRITE
        && (dev->info.flags & MICROS_BLK_INFO_FLAG_READ_ONLY) != 0U
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (
        lba >= dev->info.capacity_sectors
        || sector_count > dev->info.capacity_sectors - lba
    ) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_platform_control_flush_blk(
    struct micros_platform_control_state *state,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t device_index
)
{
    if (state == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (device_index >= state->blk_count || device_index >= MICROS_PLATFORM_MAX_BLK_DEVICES) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    if (!state->blk_devices[device_index].initialized) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!micros_virtio_blk_flush(&state->blk_devices[device_index], ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}
