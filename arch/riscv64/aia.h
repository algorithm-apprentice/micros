#ifndef MICROS_ARCH_RISCV64_AIA_H
#define MICROS_ARCH_RISCV64_AIA_H

#include <stdint.h>

/*
 * RISC-V Advanced Interrupt Architecture (AIA) v1.0 Supervisor IMSIC CSRs.
 * Numeric CSR addresses keep target builds locked to rv64imac_zicsr_zifencei (ADR-0259).
 */
enum {
    RISCV_IMSIC_EIDELIVERY = 0x70U,
    RISCV_IMSIC_EITHRESHOLD = 0x72U,
    RISCV_IMSIC_EIP0 = 0x80U,
    RISCV_IMSIC_EIE0 = 0xc0U,
};

static inline void riscv_imsic_write_indirect(uint64_t selector, uint64_t value)
{
    __asm__ volatile(
        "csrw 0x150, %0\n\t"
        "csrw 0x151, %1"
        :
        : "r"(selector), "r"(value)
        : "memory"
    );
}

static inline uint64_t riscv_imsic_read_indirect(uint64_t selector)
{
    uint64_t value = 0U;

    __asm__ volatile(
        "csrw 0x150, %1\n\t"
        "csrr %0, 0x151"
        : "=r"(value)
        : "r"(selector)
        : "memory"
    );
    return value;
}

/*
 * Atomically claim and clear the highest-priority pending-and-enabled
 * Supervisor external interrupt identity on the current hart via stopei (0x15c).
 * Returns EIID (1..num_ids) or 0 if no external interrupt is pending.
 */
static inline uint32_t riscv_imsic_claim_topei(void)
{
    uint64_t topei = 0U;

    __asm__ volatile("csrrwi %0, 0x15c, 0" : "=r"(topei) : : "memory");
    return (uint32_t)((topei >> 16) & UINT64_C(0x7ff));
}

static inline void riscv_imsic_init_hart(uint32_t num_ids)
{
    uint32_t max_id = num_ids;

    if (max_id < 63U) {
        max_id = 63U;
    }
    if (max_id > 2047U) {
        max_id = 2047U;
    }
    riscv_imsic_write_indirect(RISCV_IMSIC_EIDELIVERY, UINT64_C(0));
    riscv_imsic_write_indirect(RISCV_IMSIC_EITHRESHOLD, UINT64_C(0));

    /* On RV64, even-numbered eip/eie registers cover 64 identities each (0, 2, 4, ...). */
    for (uint32_t word = 0U; word * 64U <= max_id; ++word) {
        uint32_t lo = word * 64U;
        uint32_t hi = lo + 63U;
        uint64_t mask;

        if (hi <= max_id) {
            mask = UINT64_MAX;
        } else {
            uint32_t valid_bits = (max_id - lo) + 1U;

            mask = (valid_bits >= 64U)
                ? UINT64_MAX
                : ((UINT64_C(1) << valid_bits) - UINT64_C(1));
        }
        if (word == 0U) {
            mask &= ~UINT64_C(1); /* identity 0 is reserved */
        }
        riscv_imsic_write_indirect(RISCV_IMSIC_EIP0 + (uint64_t)word * 2U, UINT64_C(0));
        riscv_imsic_write_indirect(RISCV_IMSIC_EIE0 + (uint64_t)word * 2U, mask);
    }

    riscv_imsic_write_indirect(RISCV_IMSIC_EIDELIVERY, UINT64_C(1));
}

static inline void riscv_imsic_disable_hart(void)
{
    riscv_imsic_write_indirect(RISCV_IMSIC_EIDELIVERY, UINT64_C(0));
}

#endif
