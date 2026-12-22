#include "kernel/platform/platform_control_core.h"

#include "micros/bootstrap.h"

static void pc_clear_bytes(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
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

enum syscall_abi_result platform_control_authorize(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process
)
{
    const struct process *process = NULL;
    const struct privilege_profile *profile = NULL;

    if (registry == NULL || objects == NULL) {
        return SYSCALL_ABI_STATE;
    }
    if (
        process_resolve(objects, caller_process, &process)
            != KERNEL_OBJECT_OK
        || process == NULL
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (
        process->privilege_profile != PRIVILEGE_PROFILE_VFS
        || privilege_profile_resolve(
            registry,
            process->privilege_profile,
            &profile
        ) != ENDPOINT_OK
        || profile == NULL
        || (profile->kernel_operations & KERNEL_OPERATION_PLATFORM_CONTROL) == 0U
    ) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result platform_control_fill_snapshot(
    const struct platform_info *platform,
    uint64_t boot_hart_id,
    uint32_t online_harts,
    struct platform_snapshot *out
)
{
    size_t cpu_count;
    size_t slot_count;

    if (platform == NULL || out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    pc_clear_bytes(out, sizeof(*out));
    out->version = PLATFORM_SNAPSHOT_VERSION;
    out->size = (uint32_t)sizeof(*out);
    if (platform->from_fdt) {
        out->flags |= PLATFORM_SNAPSHOT_FLAG_FROM_FDT;
    }
    if (platform->rtc.present) {
        out->flags |= PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT;
    }
    if (platform->pcie.present) {
        out->flags |= PLATFORM_SNAPSHOT_FLAG_PCIE_PRESENT;
    }
    if (platform->mmu_mode == 9U) {
        out->flags |= PLATFORM_SNAPSHOT_FLAG_SV48_ACTIVE;
    }
    if (platform->has_zicbom && platform->cbom_block_size != 0U) {
        out->flags |= PLATFORM_SNAPSHOT_FLAG_ZICBOM_PRESENT;
    }
    if (platform->aia.active) {
        out->flags |= PLATFORM_SNAPSHOT_FLAG_AIA_ACTIVE;
        out->aia_imsic_base = platform->aia.imsic_base;
        out->aia_imsic_size = platform->aia.imsic_size;
        out->aia_imsic_num_ids = platform->aia.imsic_num_ids;
        out->aia_msi_active = __atomic_load_n(&platform->aia.msi_active, __ATOMIC_ACQUIRE);
        out->aia_msi_delivered = __atomic_load_n(&platform->aia.msi_delivered, __ATOMIC_RELAXED);
    }
    out->mmu_mode = platform->mmu_mode != 0U ? platform->mmu_mode : 8U;
    out->cbom_block_size = platform->cbom_block_size;
    out->online_harts = online_harts;
    out->boot_hart_id = boot_hart_id;
    out->timebase_hz = platform->timebase_hz;
    pc_copy_str(out->model, sizeof(out->model), platform->model);
    pc_copy_str(out->compatible, sizeof(out->compatible), platform->compatible);

    cpu_count = platform->sv39_cpu_count;
    if (cpu_count > FDT_MAX_CPUS) {
        cpu_count = FDT_MAX_CPUS;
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

    out->rtc_base = platform->rtc.base;
    out->rtc_size = platform->rtc.size;
    out->rtc_irq_source = platform->rtc.irq_source;

    out->fdt_ram_bytes = platform->fdt_ram_bytes;
    out->managed_ram_bytes = platform->managed_ram_bytes;
    out->clamped_ram_bytes = platform->clamped_ram_bytes;
    out->pcie_ecam_base = platform->pcie.ecam_base;
    out->pcie_ecam_size = platform->pcie.ecam_size;
    out->pcie_mmio32_base = platform->pcie.mmio32_base;
    out->pcie_mmio32_size = platform->pcie.mmio32_size;

    slot_count = platform->virtio_slot_count;
    if (slot_count > FDT_MAX_VIRTIO_SLOTS) {
        slot_count = FDT_MAX_VIRTIO_SLOTS;
    }
    out->virtio_slot_count = (uint32_t)slot_count;
    for (size_t i = 0U; i < slot_count; ++i) {
        out->virtio_slots[i].base = platform->virtio_slots[i].base;
        out->virtio_slots[i].size = platform->virtio_slots[i].size;
        out->virtio_slots[i].irq_source = platform->virtio_slots[i].irq_source;
    }
    return SYSCALL_ABI_OK;
}
