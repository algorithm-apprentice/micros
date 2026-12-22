#include "arch/riscv64/mmu.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/memory/frame_ownership_internal.h"
#include "micros/device_control.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_objects.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"

#define SATP_PPN_MASK ((UINT64_C(1) << 44) - UINT64_C(1))

struct sv48_l3_table {
    uint64_t entries[SV39_TABLE_ENTRY_COUNT];
};

_Static_assert(sizeof(struct sv48_l3_table) == SV39_PAGE_SIZE, "Sv48 L3 table must be 4096 bytes");

/* Zero post-handoff kernel RAM allocations: static BSS L3 root tables (ADR-0275). */
static _Alignas(SV39_PAGE_SIZE) struct sv48_l3_table g_sv48_kernel_l3;
static _Alignas(SV39_PAGE_SIZE) struct sv48_l3_table g_sv48_proc_l3[PROCESS_CAPACITY];
static _Alignas(SV39_PAGE_SIZE) struct sv48_l3_table g_sv48_fallback_l3;
static uint64_t g_sv48_kernel_l2_pa;

static uint64_t make_l3_table_pte(uint64_t l2_pa)
{
    return ((l2_pa >> 12) << 10) | UINT64_C(0x1);
}

static uint64_t pte_to_pa(uint64_t pte)
{
    return ((pte >> 10) & SATP_PPN_MASK) << 12;
}

uint64_t riscv_mmu_mode(void)
{
    return riscv_mmu_mode_active == RISCV_MMU_MODE_SV48
        ? RISCV_MMU_MODE_SV48
        : RISCV_MMU_MODE_SV39;
}

bool riscv_mmu_is_sv48(void)
{
    return riscv_mmu_mode() == RISCV_MMU_MODE_SV48;
}

const char *riscv_mmu_mode_name(void)
{
    return riscv_mmu_is_sv48() ? "sv48" : "sv39";
}

void riscv_mmu_register_kernel_root(uint64_t kernel_l2_pa)
{
    uint64_t kern_pte = make_l3_table_pte(kernel_l2_pa);

    g_sv48_kernel_l2_pa = kernel_l2_pa;
    platform_info_set_mmu_mode((uint32_t)riscv_mmu_mode());
    if (!riscv_mmu_is_sv48()) {
        return;
    }
    __atomic_store_n(&g_sv48_kernel_l3.entries[511], kern_pte, __ATOMIC_RELEASE);
    for (size_t s = 0U; s < PROCESS_CAPACITY; ++s) {
        __atomic_store_n(&g_sv48_proc_l3[s].entries[0], UINT64_C(0), __ATOMIC_RELAXED);
        __atomic_store_n(&g_sv48_proc_l3[s].entries[511], kern_pte, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_sv48_fallback_l3.entries[511], kern_pte, __ATOMIC_RELEASE);
    riscv_cbo_fence();
}

void riscv_mmu_clear_process_l3(uint16_t process_slot)
{
    if (process_slot < PROCESS_CAPACITY && riscv_mmu_is_sv48()) {
        __atomic_store_n(
            &g_sv48_proc_l3[process_slot].entries[0],
            UINT64_C(0),
            __ATOMIC_RELEASE
        );
        riscv_cbo_fence();
    }
}

static struct sv48_l3_table *resolve_sv48_l3_for_l2(
    uint64_t l2_root_pa,
    bool *is_kernel_out
)
{
    const struct frame_ownership *ledger;
    uint64_t frame_index = 0U;

    if (l2_root_pa == g_sv48_kernel_l2_pa && g_sv48_kernel_l2_pa != 0U) {
        if (is_kernel_out != NULL) {
            *is_kernel_out = true;
        }
        return &g_sv48_kernel_l3;
    }
    if (is_kernel_out != NULL) {
        *is_kernel_out = false;
    }
    ledger = frame_ownership_runtime_ledger();
    if (
        ledger != NULL
        && frame_ownership_physical_address_to_index(ledger, l2_root_pa, &frame_index)
            == FRAME_OWNERSHIP_OK
        && frame_index < FRAME_ALLOCATOR_MAX_MANAGED_FRAMES
    ) {
        uint8_t kind = __atomic_load_n(&ledger->owners[frame_index].kind, __ATOMIC_ACQUIRE);
        uint16_t slot = __atomic_load_n(&ledger->owners[frame_index].slot, __ATOMIC_ACQUIRE);

        if (kind == FRAME_OWNER_PROCESS_PAGE_TABLE && slot < PROCESS_CAPACITY) {
            return &g_sv48_proc_l3[slot];
        }
    }
    return &g_sv48_fallback_l3;
}

uint64_t riscv_mmu_expected_satp(uint64_t l2_root_pa)
{
    if (!riscv_mmu_is_sv48()) {
        return RISCV_SATP_MODE_SV39 | (l2_root_pa >> 12);
    }
    {
        struct sv48_l3_table *l3 = resolve_sv48_l3_for_l2(l2_root_pa, NULL);
        uint64_t l3_pa = kernel_virt_to_phys(l3);

        return RISCV_SATP_MODE_SV48 | (l3_pa >> 12);
    }
}

extern unsigned char __kernel_start[];
extern unsigned char __kernel_end[];

static const struct sv48_l3_table *sv48_l3_view_from_pa(uint64_t root_pa)
{
    uint64_t kernel_size = (uint64_t)((uintptr_t)__kernel_end - (uintptr_t)__kernel_start);

    if (
        root_pa >= kernel_phys_base
        && root_pa - kernel_phys_base < kernel_size
    ) {
        return (const struct sv48_l3_table *)(uintptr_t)(
            KERNEL_VIRTUAL_BASE + (root_pa - kernel_phys_base)
        );
    }
    return (const struct sv48_l3_table *)phys_to_virt_const(root_pa);
}

uint64_t riscv_mmu_active_root_from_satp(uint64_t satp)
{
    uint64_t mode = satp >> 60;
    uint64_t root_pa = (satp & SATP_PPN_MASK) << 12;

    if (mode == RISCV_MMU_MODE_SV39) {
        return root_pa;
    }
    if (mode == RISCV_MMU_MODE_SV48 && root_pa != 0U) {
        const struct sv48_l3_table *l3 = sv48_l3_view_from_pa(root_pa);
        uint64_t low = __atomic_load_n(&l3->entries[0], __ATOMIC_ACQUIRE);

        if ((low & UINT64_C(0x1)) != 0U) {
            return pte_to_pa(low);
        }
        {
            uint64_t high = __atomic_load_n(&l3->entries[511], __ATOMIC_ACQUIRE);

            if ((high & UINT64_C(0x1)) != 0U) {
                return pte_to_pa(high);
            }
        }
    }
    return 0U;
}

uint64_t riscv_activate_mmu(uint64_t l2_root_pa)
{
    if (!riscv_mmu_is_sv48()) {
        return riscv_write_satp_raw(RISCV_SATP_MODE_SV39 | (l2_root_pa >> 12));
    }
    {
        bool is_kernel = false;
        struct sv48_l3_table *l3 = resolve_sv48_l3_for_l2(l2_root_pa, &is_kernel);
        uint64_t l3_pa = kernel_virt_to_phys(l3);
        uint64_t l2_pte = make_l3_table_pte(l2_root_pa);

        if (is_kernel) {
            if (__atomic_load_n(&l3->entries[511], __ATOMIC_ACQUIRE) != l2_pte) {
                __atomic_store_n(&l3->entries[511], l2_pte, __ATOMIC_RELEASE);
                riscv_cbo_fence();
            }
        } else {
            uint64_t high_pte = g_sv48_kernel_l2_pa != 0U
                ? make_l3_table_pte(g_sv48_kernel_l2_pa)
                : l2_pte;
            bool changed = false;

            if (__atomic_load_n(&l3->entries[0], __ATOMIC_ACQUIRE) != l2_pte) {
                __atomic_store_n(&l3->entries[0], l2_pte, __ATOMIC_RELEASE);
                changed = true;
            }
            if (__atomic_load_n(&l3->entries[511], __ATOMIC_ACQUIRE) != high_pte) {
                __atomic_store_n(&l3->entries[511], high_pte, __ATOMIC_RELEASE);
                changed = true;
            }
            if (changed) {
                riscv_cbo_fence();
            }
        }
        return riscv_write_satp_raw(RISCV_SATP_MODE_SV48 | (l3_pa >> 12));
    }
}

uint64_t riscv_activate_sv39(uint64_t root_physical_address)
{
    return riscv_activate_mmu(root_physical_address);
}

void riscv_dma_sync_phys_range(
    uint64_t physical_address,
    size_t length,
    uint32_t direction,
    uint32_t cbom_block_size
)
{
    if (length == 0U || cbom_block_size == 0U) {
        riscv_cbo_fence();
        return;
    }
    if (
        cbom_block_size < 16U
        || cbom_block_size > 4096U
        || (cbom_block_size & (cbom_block_size - 1U)) != 0U
    ) {
        riscv_cbo_fence();
        return;
    }
    {
        uintptr_t start = (uintptr_t)phys_to_virt(physical_address);
        uintptr_t end = start + (uintptr_t)length;
        uintptr_t mask = (uintptr_t)(cbom_block_size - 1U);
        uintptr_t aligned_start = start & ~mask;
        uintptr_t aligned_end = (end + mask) & ~mask;

        if (direction == DEVICE_DMA_SYNC_TO_DEVICE) {
            for (uintptr_t p = aligned_start; p < aligned_end; p += (uintptr_t)cbom_block_size) {
                riscv_cbo_clean_line(p);
            }
        } else if (direction == DEVICE_DMA_SYNC_BIDIRECTIONAL) {
            for (uintptr_t p = aligned_start; p < aligned_end; p += (uintptr_t)cbom_block_size) {
                riscv_cbo_flush_line(p);
            }
        } else if (direction == DEVICE_DMA_SYNC_FROM_DEVICE) {
            uintptr_t inval_start = aligned_start;
            uintptr_t inval_end = end & ~mask;

            /*
             * Preserve adjacent unrelated dirty data sharing unaligned edge cache lines
             * by issuing cbo.flush on partial head/tail lines and cbo.inval only on
             * fully-covered interior lines.
             */
            if ((start & mask) != 0U) {
                riscv_cbo_flush_line(aligned_start);
                inval_start = aligned_start + (uintptr_t)cbom_block_size;
            }
            if ((end & mask) != 0U && inval_end >= inval_start) {
                riscv_cbo_flush_line(inval_end);
            }
            for (uintptr_t p = inval_start; p < inval_end; p += (uintptr_t)cbom_block_size) {
                riscv_cbo_inval_line(p);
            }
        }
        riscv_cbo_fence();
    }
}
