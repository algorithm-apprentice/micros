#ifndef MICROS_ARCH_RISCV64_MMU_H
#define MICROS_ARCH_RISCV64_MMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RISCV_MMU_MODE_SV39 UINT64_C(8)
#define RISCV_MMU_MODE_SV48 UINT64_C(9)
#define RISCV_SATP_MODE_SV39 (RISCV_MMU_MODE_SV39 << 60)
#define RISCV_SATP_MODE_SV48 (RISCV_MMU_MODE_SV48 << 60)

extern uint64_t riscv_mmu_mode_active;

uint64_t riscv_write_satp_raw(uint64_t satp_value);
uint64_t riscv_read_satp(void);

uint64_t riscv_mmu_mode(void);
bool riscv_mmu_is_sv48(void);
const char *riscv_mmu_mode_name(void);
void riscv_mmu_register_kernel_root(uint64_t kernel_l2_pa);
void riscv_mmu_clear_process_l3(uint16_t process_slot);
uint64_t riscv_mmu_expected_satp(uint64_t l2_root_pa);
uint64_t riscv_mmu_active_root_from_satp(uint64_t satp);
uint64_t riscv_activate_mmu(uint64_t l2_root_pa);
uint64_t riscv_activate_sv39(uint64_t root_physical_address);

void riscv_local_sfence_vma(void);
void riscv_local_sfence_vma_address(
    uint64_t virtual_address
);
void riscv_publish_page_table(void);
void riscv_publish_page_table_address(
    uint64_t virtual_address
);
void riscv_publish_instructions(void);

/* Zicbom Cache-Block Management Operations (ADR-0275). */
void riscv_cbo_inval_line(uintptr_t virtual_address);
void riscv_cbo_clean_line(uintptr_t virtual_address);
void riscv_cbo_flush_line(uintptr_t virtual_address);
void riscv_cbo_fence(void);
void riscv_dma_sync_phys_range(
    uint64_t physical_address,
    size_t length,
    uint32_t direction,
    uint32_t cbom_block_size
);

#endif
