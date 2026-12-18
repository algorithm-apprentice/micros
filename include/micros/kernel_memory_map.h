#ifndef MICROS_KERNEL_MEMORY_MAP_H
#define MICROS_KERNEL_MEMORY_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/sv39.h"

/*
 * Sv39 Higher-Half Kernel Virtual Address Layout (ADR-0264):
 *
 *   [0x0000000000000000 .. 0x0000004000000000) : Lower canonical half (256 GiB, user only)
 *   [0xffffffc000000000 .. 0xffffffefffffffff] : Linear direct physmap (192 GiB, VPN2 256..447)
 *   [0xfffffff000000000 .. 0xffffffff7fffffff] : Reserved kernel dynamic/MMIO window (62 GiB)
 *   [0xffffffff80000000 .. 0xffffffffffffffff] : Relocatable higher-half kernel image (2 GiB)
 */
#define MICROS_KERNEL_HALF_BASE       UINT64_C(0xffffffc000000000)
#define MICROS_KERNEL_PHYSMAP_BASE    UINT64_C(0xffffffc000000000)
#define MICROS_KERNEL_PHYSMAP_SIZE    (UINT64_C(192) << 30)
#define MICROS_KERNEL_PHYSMAP_END     (MICROS_KERNEL_PHYSMAP_BASE + MICROS_KERNEL_PHYSMAP_SIZE)
#define MICROS_KERNEL_MMIO_RESERVE    UINT64_C(0xfffffff000000000)
#define MICROS_KERNEL_VIRTUAL_BASE    UINT64_C(0xffffffff80000000)
#define MICROS_KERNEL_IMAGE_MAX_SIZE  (UINT64_C(1) << 30)
#define MICROS_KERNEL_BOOT_ALIGN      UINT64_C(0x0000000000200000)

enum {
    MICROS_SV39_USER_ROOT_SLOT_COUNT = 256,
    MICROS_SV39_PHYSMAP_ROOT_SLOT_START = 256,
    MICROS_SV39_PHYSMAP_ROOT_SLOT_COUNT = 192,
    MICROS_SV39_KERNEL_IMAGE_ROOT_SLOT = 510,
};

extern uint64_t micros_kernel_phys_base;
extern uint64_t micros_early_boot_root_pa;

bool micros_kernel_is_higher_half_va(uint64_t va);
bool micros_kernel_physmap_pa_is_valid(uint64_t pa, uint64_t size);
bool micros_kernel_physmap_pa_to_va(uint64_t pa, uint64_t *va_out);
bool micros_kernel_physmap_va_to_pa(uint64_t va, uint64_t *pa_out);
bool micros_kernel_image_va_to_pa(
    uint64_t va,
    uint64_t kernel_phys_base,
    uint64_t kernel_size,
    uint64_t *pa_out
);
unsigned micros_kernel_sv39_leaf_level(uint64_t va, uint64_t pa, uint64_t remaining);
bool micros_kernel_early_identity_slots(
    uint64_t kernel_phys_base,
    uint64_t kernel_size,
    uint16_t *slot_start_out,
    uint16_t *slot_end_out
);

#if defined(__riscv)
void micros_early_boot_identity_enable(void);
void micros_early_boot_identity_disable(void);

static inline void *micros_phys_to_virt(uint64_t physical_address)
{
    return (void *)(uintptr_t)(MICROS_KERNEL_PHYSMAP_BASE + physical_address);
}

static inline const void *micros_phys_to_virt_const(uint64_t physical_address)
{
    return (const void *)(uintptr_t)(MICROS_KERNEL_PHYSMAP_BASE + physical_address);
}

static inline uintptr_t micros_mmio_phys_to_virt(uint64_t physical_address)
{
    return (uintptr_t)(MICROS_KERNEL_PHYSMAP_BASE + physical_address);
}

static inline uint64_t micros_kernel_virt_to_phys(const void *ptr)
{
    uint64_t va = (uint64_t)(uintptr_t)ptr;

    if (va >= MICROS_KERNEL_VIRTUAL_BASE) {
        return (va - MICROS_KERNEL_VIRTUAL_BASE) + micros_kernel_phys_base;
    }
    return va - MICROS_KERNEL_PHYSMAP_BASE;
}
#else
/* Host ASan/UBSan unit tests store real host pointers in physical_address fields. */
static inline void *micros_phys_to_virt(uint64_t physical_address)
{
    return (void *)(uintptr_t)physical_address;
}

static inline const void *micros_phys_to_virt_const(uint64_t physical_address)
{
    return (const void *)(uintptr_t)physical_address;
}

static inline uintptr_t micros_mmio_phys_to_virt(uint64_t physical_address)
{
    return (uintptr_t)physical_address;
}

static inline uint64_t micros_kernel_virt_to_phys(const void *ptr)
{
    return (uint64_t)(uintptr_t)ptr;
}
#endif

#endif
