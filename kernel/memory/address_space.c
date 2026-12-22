#include "micros/kernel_address_space.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "kernel/memory/address_space_internal.h"
#include "micros/bootstrap_memory.h"
#include "micros/frame_allocator.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/sv39.h"

_Static_assert(
    sizeof(struct kernel_page_table)
        == SV39_PAGE_SIZE,
    "an Sv39 page table must occupy one base page"
);

extern const unsigned char __kernel_start[];
extern const unsigned char __kernel_text_start[];
extern const unsigned char __kernel_text_end[];
extern const unsigned char __kernel_rodata_start[];
extern const unsigned char __kernel_rodata_end[];
extern const unsigned char __kernel_writable_start[];
extern const unsigned char __kernel_writable_end[];
extern const unsigned char __kernel_end[];

static struct kernel_address_space_private_state
    kernel_address_space;

static struct kernel_page_table *table_at(
    uint64_t physical_address
)
{
    return (struct kernel_page_table *)
        phys_to_virt(physical_address);
}

static bool allocated_table_range(uint64_t physical_address, uint16_t *range_index)
{
    const struct frame_allocator *allocator = bootstrap_frame_allocator();
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    size_t index;

    if (allocator == NULL || ownership == NULL || range_index == NULL
        || allocator->managed_range_count > FRAME_ALLOCATOR_MAX_MANAGED_RANGES
        || allocator->managed_frame_count > FRAME_ALLOCATOR_MAX_MANAGED_FRAMES) {
        return false;
    }
    for (index = 0; index < allocator->managed_range_count; ++index) {
        const struct managed_frame_range *range = &allocator->managed_ranges[index];
        uint64_t frame_index;

        if (range->bitmap_offset > allocator->managed_frame_count
            || range->frame_count > allocator->managed_frame_count - range->bitmap_offset) {
            return false;
        }
        if (physical_address < range->base
            || physical_address - range->base >= range->frame_count * FRAME_SIZE) {
            continue;
        }
        frame_index = range->bitmap_offset + (physical_address - range->base) / FRAME_SIZE;
        if (frame_index != kernel_address_space.table_count
            || !kernel_address_space_table_frame_is_valid(
                allocator, ownership, frame_index, (uint16_t)index, physical_address
            )) {
            return false;
        }
        *range_index = (uint16_t)index;
        return true;
    }
    return false;
}

static bool selected_table_is_valid(uint64_t index)
{
    if (kernel_address_space.table_count > KERNEL_PAGE_TABLE_MAX_FRAMES
        || index >= kernel_address_space.table_count) {
        return false;
    }
    {
        uint64_t physical_address = kernel_address_space.table_frames[index];
        uint16_t range_index = kernel_address_space.table_range_indices[index];

        if (index == 0 && physical_address != kernel_address_space.root_physical_address) {
            return false;
        }
        return kernel_address_space_table_frame_is_valid(
            bootstrap_frame_allocator(), frame_ownership_runtime_ledger(),
            index, range_index, physical_address
        );
    }
}

static bool linker_layout_is_valid(void)
{
    uint64_t kernel_start = (uintptr_t)__kernel_start;
    uint64_t text_start = (uintptr_t)__kernel_text_start;
    uint64_t text_end = (uintptr_t)__kernel_text_end;
    uint64_t rodata_start = (uintptr_t)__kernel_rodata_start;
    uint64_t rodata_end = (uintptr_t)__kernel_rodata_end;
    uint64_t writable_start = (uintptr_t)__kernel_writable_start;
    uint64_t writable_end = (uintptr_t)__kernel_writable_end;
    uint64_t kernel_end = (uintptr_t)__kernel_end;
    uint64_t boundaries = kernel_start
        | text_start
        | text_end
        | rodata_start
        | rodata_end
        | writable_start
        | writable_end
        | kernel_end;

    return (
        (boundaries & (SV39_PAGE_SIZE - 1)) == 0
        && kernel_start == KERNEL_VIRTUAL_BASE
        && kernel_start == text_start
        && text_start < text_end
        && text_end == rodata_start
        && rodata_start < rodata_end
        && rodata_end == writable_start
        && writable_start < writable_end
        && writable_end == kernel_end
        && kernel_end - kernel_start <= KERNEL_IMAGE_MAX_SIZE
        && (kernel_phys_base & (KERNEL_BOOT_ALIGN - 1)) == 0
        && kernel_physmap_pa_is_valid(
            kernel_phys_base,
            kernel_end - kernel_start
        )
    );
}

static enum kernel_address_space_error allocate_table(
    uint64_t *physical_address
)
{
    struct frame_owner owner;
    struct kernel_page_table *table;
    uint64_t validation_pte;
    uint16_t range_index;
    enum frame_ownership_error ownership_error;
    size_t index;

    if (physical_address == NULL) {
        return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
    }
    if (
        kernel_address_space.table_count
            >= KERNEL_PAGE_TABLE_MAX_FRAMES
    ) {
        return KERNEL_ADDRESS_SPACE_ERROR_CAPACITY;
    }
    if (
        frame_owner_make_kernel(
            FRAME_OWNER_KERNEL_PAGE_TABLE,
            &owner
        ) != FRAME_OWNERSHIP_OK
    ) {
        return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    ownership_error = frame_ownership_runtime_allocate(
        owner,
        physical_address
    );
    if (ownership_error == FRAME_OWNERSHIP_ERROR_EXHAUSTED) {
        return KERNEL_ADDRESS_SPACE_ERROR_ALLOCATION;
    }
    if (ownership_error != FRAME_OWNERSHIP_OK) {
        return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    if (
        sv39_make_table_pte(
            *physical_address,
            &validation_pte
        ) != SV39_OK
    ) {
        if (
            frame_ownership_runtime_release(
                owner,
                *physical_address
            ) != FRAME_OWNERSHIP_OK
        ) {
            return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
        }
        return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
    }
    if (!allocated_table_range(*physical_address, &range_index)) {
        return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
    }

    table = table_at(*physical_address);
    for (index = 0; index < SV39_TABLE_ENTRY_COUNT; ++index) {
        table->entries[index] = 0;
    }
    kernel_address_space.table_frames[
        kernel_address_space.table_count
    ] = *physical_address;
    kernel_address_space.table_range_indices[kernel_address_space.table_count] = range_index;
    ++kernel_address_space.table_count;
    return KERNEL_ADDRESS_SPACE_OK;
}

static uint16_t *child_identifier(unsigned level, uint16_t root_index, uint16_t entry_index)
{
    if (root_index >= SV39_TABLE_ENTRY_COUNT || entry_index >= SV39_TABLE_ENTRY_COUNT) {
        return NULL;
    }
    if (level == 2) {
        return &kernel_address_space.level1_table_ids[root_index];
    }
    return level == 1 ? &kernel_address_space.level0_table_ids[root_index][entry_index] : NULL;
}

static enum kernel_address_space_error create_child_table(
    struct kernel_page_table *parent, unsigned level, uint16_t root_index,
    uint16_t entry_index, uint64_t *table_index
)
{
    uint16_t *identifier = child_identifier(level, root_index, entry_index);
    uint64_t physical_address;
    uint64_t pte;
    uint64_t slot;
    enum kernel_address_space_error error;
    size_t index;

    if (identifier == NULL || *identifier != 0) {
        return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    error = allocate_table(&physical_address);
    if (error != KERNEL_ADDRESS_SPACE_OK) {
        return error;
    }
    if (sv39_make_table_pte(physical_address, &pte) != SV39_OK) {
        return KERNEL_ADDRESS_SPACE_ERROR_PTE;
    }
    slot = kernel_address_space.table_count - 1;
    if (level == 2) {
        for (index = 0; index < SV39_TABLE_ENTRY_COUNT; ++index) {
            kernel_address_space.level0_table_ids[root_index][index] = 0;
        }
    }
    *identifier = (uint16_t)(slot + 1);
    parent->entries[entry_index] = pte;
    *table_index = slot;
    return KERNEL_ADDRESS_SPACE_OK;
}

static enum kernel_address_space_error select_child_table(
    struct kernel_page_table *parent, unsigned level, uint16_t root_index,
    uint16_t entry_index, struct sv39_decoded_pte decoded, uint64_t *table_index
)
{
    uint64_t selected;

    if (decoded.kind == SV39_PTE_LEAF) {
        return KERNEL_ADDRESS_SPACE_ERROR_CONFLICT;
    }
    if (decoded.kind == SV39_PTE_ABSENT) {
        return create_child_table(parent, level, root_index, entry_index, table_index);
    }
    if (child_identifier(level, root_index, entry_index) == NULL) {
        return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    {
        uint16_t identifier = *child_identifier(level, root_index, entry_index);

        if (identifier == 0 || identifier > kernel_address_space.table_count
            || kernel_address_space.table_count > KERNEL_PAGE_TABLE_MAX_FRAMES) {
            return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
        }
        selected = identifier - 1;
    }
    if (kernel_address_space.table_frames[selected] != decoded.physical_address) {
        return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    *table_index = selected;
    return KERNEL_ADDRESS_SPACE_OK;
}

static enum kernel_address_space_error map_leaf(
    uint64_t virtual_address, uint64_t physical_address, uint32_t permissions, unsigned leaf_level
)
{
    uint64_t table_index = 0;
    uint16_t root_index;
    int level;

    if (leaf_level >= SV39_LEVEL_COUNT
        || ((virtual_address | physical_address) & ((SV39_PAGE_SIZE << (9 * leaf_level)) - 1)) != 0
        || sv39_vpn_index(virtual_address, 2, &root_index) != SV39_OK) {
        return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
    }
    for (level = 2; level >= (int)leaf_level; --level) {
        struct sv39_decoded_pte decoded;
        uint16_t index;

        if (!selected_table_is_valid(table_index)) {
            return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
        }
        {
            struct kernel_page_table *table = table_at(kernel_address_space.table_frames[table_index]);

            if (sv39_vpn_index(virtual_address, (unsigned)level, &index) != SV39_OK) {
                return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
            }
            if (sv39_decode_pte(table->entries[index], &decoded) != SV39_OK) {
                return KERNEL_ADDRESS_SPACE_ERROR_PTE;
            }
            if (level == (int)leaf_level) {
                uint64_t leaf_pte;
                uint16_t *identifier = child_identifier((unsigned)level, root_index, index);

                if (decoded.kind != SV39_PTE_ABSENT) {
                    return KERNEL_ADDRESS_SPACE_ERROR_CONFLICT;
                }
                if ((identifier != NULL && *identifier != 0) || kernel_address_space.leaf_count == UINT64_MAX) {
                    return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
                }
                if (sv39_make_leaf_pte(physical_address, permissions, &leaf_pte) != SV39_OK) {
                    return KERNEL_ADDRESS_SPACE_ERROR_PTE;
                }
                table->entries[index] = leaf_pte;
                ++kernel_address_space.leaf_count;
                return KERNEL_ADDRESS_SPACE_OK;
            }
            {
                enum kernel_address_space_error error =
                    select_child_table(table, (unsigned)level, root_index, index, decoded, &table_index);

                if (error != KERNEL_ADDRESS_SPACE_OK) {
                    return error;
                }
            }
        }
    }
    return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
}

static enum kernel_address_space_error map_kernel_range(
    uint64_t va_start,
    uint64_t va_end,
    uint64_t pa_start,
    uint32_t permissions
)
{
    uint64_t va;
    uint64_t pa;

    if (
        va_start >= va_end
        || va_start < KERNEL_HALF_BASE
        || ((va_start | va_end | pa_start) & (SV39_PAGE_SIZE - 1)) != 0
        || !sv39_virtual_address_is_canonical(va_start)
        || !sv39_virtual_address_is_canonical(va_end - 1)
        || va_end - va_start > UINT64_MAX - pa_start
    ) {
        return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
    }
    for (va = va_start, pa = pa_start; va < va_end;) {
        unsigned level = kernel_sv39_leaf_level(va, pa, va_end - va);
        uint64_t step = SV39_PAGE_SIZE << (9 * level);
        enum kernel_address_space_error error =
            map_leaf(va, pa, permissions, level);

        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
        va += step;
        pa += step;
    }
    return KERNEL_ADDRESS_SPACE_OK;
}

static enum kernel_address_space_error map_physmap_range(
    uint64_t pa_start,
    uint64_t pa_end,
    uint32_t permissions
)
{
    if (
        pa_start >= pa_end
        || !kernel_physmap_pa_is_valid(pa_start, pa_end - pa_start)
    ) {
        return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
    }
    return map_kernel_range(
        KERNEL_PHYSMAP_BASE + pa_start,
        KERNEL_PHYSMAP_BASE + pa_end,
        pa_start,
        permissions
    );
}

static enum kernel_address_space_error map_kernel_image(void)
{
    uint64_t kernel_va_base = (uintptr_t)__kernel_start;
    uint64_t text_start = (uintptr_t)__kernel_text_start;
    uint64_t text_end = (uintptr_t)__kernel_text_end;
    uint64_t rodata_start = (uintptr_t)__kernel_rodata_start;
    uint64_t rodata_end = (uintptr_t)__kernel_rodata_end;
    uint64_t writable_start = (uintptr_t)__kernel_writable_start;
    uint64_t writable_end = (uintptr_t)__kernel_writable_end;
    enum kernel_address_space_error error;

    error = map_kernel_range(
        text_start,
        text_end,
        kernel_phys_base + (text_start - kernel_va_base),
        SV39_PERMISSION_READ
            | SV39_PERMISSION_EXECUTE
    );
    if (error != KERNEL_ADDRESS_SPACE_OK) {
        return error;
    }
    error = map_kernel_range(
        rodata_start,
        rodata_end,
        kernel_phys_base + (rodata_start - kernel_va_base),
        SV39_PERMISSION_READ
    );
    if (error != KERNEL_ADDRESS_SPACE_OK) {
        return error;
    }
    return map_kernel_range(
        writable_start,
        writable_end,
        kernel_phys_base + (writable_start - kernel_va_base),
        SV39_PERMISSION_READ
            | SV39_PERMISSION_WRITE
    );
}

static enum kernel_address_space_error map_managed_memory(
    const struct frame_allocator *allocator
)
{
    size_t index;

    for (index = 0; index < allocator->managed_range_count; ++index) {
        const struct managed_frame_range *range =
            &allocator->managed_ranges[index];
        uint64_t size;
        uint64_t end;
        enum kernel_address_space_error error;

        if (
            range->frame_count > UINT64_MAX / FRAME_SIZE
        ) {
            return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
        }
        size = range->frame_count * FRAME_SIZE;
        if (size > UINT64_MAX - range->base) {
            return KERNEL_ADDRESS_SPACE_ERROR_RANGE;
        }
        end = range->base + size;
        error = map_physmap_range(
            range->base,
            end,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    return KERNEL_ADDRESS_SPACE_OK;
}

enum kernel_address_space_error
kernel_address_space_initialize(void)
{
    const struct frame_allocator *allocator =
        bootstrap_frame_allocator();
    uint64_t observed_satp;
    uint64_t expected_satp;
    enum kernel_address_space_error error;

    if (kernel_address_space.initialized) {
        return KERNEL_ADDRESS_SPACE_ERROR_ALREADY_INITIALIZED;
    }
    if (riscv_irq_is_enabled()) {
        return KERNEL_ADDRESS_SPACE_ERROR_INTERRUPTS_ENABLED;
    }
    if (!linker_layout_is_valid()) {
        return KERNEL_ADDRESS_SPACE_ERROR_LINKER_LAYOUT;
    }
    if (
        !kernel_address_space_allocator_is_pristine(
            allocator
        )
    ) {
        return KERNEL_ADDRESS_SPACE_ERROR_ALLOCATOR_STATE;
    }

    error = allocate_table(
        &kernel_address_space.root_physical_address
    );
    if (error != KERNEL_ADDRESS_SPACE_OK) {
        return error;
    }
    error = map_kernel_image();
    if (error != KERNEL_ADDRESS_SPACE_OK) {
        return error;
    }
    error = map_managed_memory(allocator);
    if (error != KERNEL_ADDRESS_SPACE_OK) {
        return error;
    }
    error = map_physmap_range(
        platform_uart_physical_base(),
        platform_uart_physical_base() + platform_uart_mapped_length(),
        SV39_PERMISSION_READ
            | SV39_PERMISSION_WRITE
    );
    if (error != KERNEL_ADDRESS_SPACE_OK) {
        return error;
    }
    for (size_t slot_index = 0; slot_index < platform_virtio_slot_count(); ++slot_index) {
        const struct fdt_virtio_slot *slot =
            platform_virtio_slot(slot_index);

        error = map_physmap_range(
            slot->base,
            slot->base + slot->size,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    if (platform_pcie_info()->present) {
        const struct fdt_pcie_info *pcie = platform_pcie_info();

        error = map_physmap_range(
            pcie->mmio32_base,
            pcie->mmio32_base + pcie->mmio32_size,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    if (platform_spi_info()->present) {
        const struct fdt_spi_info *spi = platform_spi_info();

        error = map_physmap_range(
            spi->base,
            spi->base + spi->size,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    if (platform_gem_info()->present) {
        const struct fdt_gem_info *gem = platform_gem_info();

        error = map_physmap_range(
            gem->base,
            gem->base + gem->size,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
    }
    if (platform_has_aia()) {
        const struct platform_aia *aia = platform_aia_info();

        error = map_physmap_range(
            aia->aplic_base,
            aia->aplic_base + aia->aplic_size,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
        error = map_physmap_range(
            aia->imsic_base,
            aia->imsic_base + aia->imsic_size,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
    } else {
        error = map_physmap_range(
            platform_plic_priority_page_base(),
            platform_plic_priority_page_base()
                + SV39_PAGE_SIZE,
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
        if (error != KERNEL_ADDRESS_SPACE_OK) {
            return error;
        }
        for (size_t i = 0U; i < platform_plic_hart_count(); ++i) {
            const struct platform_plic_hart_context *hc =
                platform_plic_hart_context(i);
            bool en_seen = false;

            for (size_t prev = 0U; prev < i; ++prev) {
                if (platform_plic_hart_context(prev)->enable_page_base == hc->enable_page_base) {
                    en_seen = true;
                    break;
                }
            }
            if (!en_seen) {
                error = map_physmap_range(
                    hc->enable_page_base,
                    hc->enable_page_base + SV39_PAGE_SIZE,
                    SV39_PERMISSION_READ
                        | SV39_PERMISSION_WRITE
                );
                if (error != KERNEL_ADDRESS_SPACE_OK) {
                    return error;
                }
            }
            error = map_physmap_range(
                hc->context_page_base,
                hc->context_page_base + SV39_PAGE_SIZE,
                SV39_PERMISSION_READ
                    | SV39_PERMISSION_WRITE
            );
            if (error != KERNEL_ADDRESS_SPACE_OK) {
                return error;
            }
        }
    }

    if (
        !kernel_address_space_candidate_is_valid(
            &kernel_address_space,
            allocator
        )
    ) {
        return KERNEL_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    if (riscv_irq_is_enabled()) {
        return KERNEL_ADDRESS_SPACE_ERROR_INTERRUPTS_ENABLED;
    }

    riscv_mmu_register_kernel_root(
        kernel_address_space.root_physical_address
    );
    expected_satp = riscv_mmu_expected_satp(
        kernel_address_space.root_physical_address
    );
    observed_satp = riscv_activate_mmu(
        kernel_address_space.root_physical_address
    );
    if (observed_satp != expected_satp) {
        return KERNEL_ADDRESS_SPACE_ERROR_SATP;
    }

    kernel_address_space.report.root_physical_address =
        kernel_address_space.root_physical_address;
    kernel_address_space.report.table_count =
        kernel_address_space.table_count;
    kernel_address_space.initialized = true;
    return KERNEL_ADDRESS_SPACE_OK;
}

const struct kernel_address_space_report *
kernel_address_space_report(void)
{
    if (!kernel_address_space.initialized) {
        return NULL;
    }
    return &kernel_address_space.report;
}
