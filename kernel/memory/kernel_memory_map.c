#include "micros/kernel_memory_map.h"

uint64_t micros_kernel_phys_base;
uint64_t micros_early_boot_root_pa;

bool micros_kernel_is_higher_half_va(uint64_t va)
{
    return va >= MICROS_KERNEL_HALF_BASE;
}

bool micros_kernel_physmap_pa_is_valid(uint64_t pa, uint64_t size)
{
    if (size == 0U || size > UINT64_MAX - pa) {
        return false;
    }
    return pa < MICROS_KERNEL_PHYSMAP_SIZE
        && size <= MICROS_KERNEL_PHYSMAP_SIZE - pa;
}

bool micros_kernel_physmap_pa_to_va(uint64_t pa, uint64_t *va_out)
{
    if (va_out == NULL || pa >= MICROS_KERNEL_PHYSMAP_SIZE) {
        return false;
    }
    *va_out = MICROS_KERNEL_PHYSMAP_BASE + pa;
    return true;
}

bool micros_kernel_physmap_va_to_pa(uint64_t va, uint64_t *pa_out)
{
    if (
        pa_out == NULL
        || va < MICROS_KERNEL_PHYSMAP_BASE
        || va >= MICROS_KERNEL_PHYSMAP_END
    ) {
        return false;
    }
    *pa_out = va - MICROS_KERNEL_PHYSMAP_BASE;
    return true;
}

bool micros_kernel_image_va_to_pa(
    uint64_t va,
    uint64_t kernel_phys_base,
    uint64_t kernel_size,
    uint64_t *pa_out
)
{
    uint64_t offset;

    if (
        pa_out == NULL
        || kernel_size == 0U
        || kernel_size > MICROS_KERNEL_IMAGE_MAX_SIZE
        || (kernel_phys_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || kernel_size > MICROS_KERNEL_PHYSMAP_SIZE
        || kernel_phys_base > MICROS_KERNEL_PHYSMAP_SIZE - kernel_size
        || va < MICROS_KERNEL_VIRTUAL_BASE
    ) {
        return false;
    }
    offset = va - MICROS_KERNEL_VIRTUAL_BASE;
    if (offset >= kernel_size) {
        return false;
    }
    *pa_out = kernel_phys_base + offset;
    return true;
}

unsigned micros_kernel_sv39_leaf_level(uint64_t va, uint64_t pa, uint64_t remaining)
{
    if (
        ((va | pa) & (UINT64_C(0x40000000) - 1U)) == 0U
        && remaining >= UINT64_C(0x40000000)
    ) {
        return 2U;
    }
    if (
        ((va | pa) & (UINT64_C(0x200000) - 1U)) == 0U
        && remaining >= UINT64_C(0x200000)
    ) {
        return 1U;
    }
    return 0U;
}

bool micros_kernel_early_identity_slots(
    uint64_t kernel_phys_base,
    uint64_t kernel_size,
    uint16_t *slot_start_out,
    uint16_t *slot_end_out
)
{
    uint64_t end_minus_one;
    uint64_t slot_start;
    uint64_t slot_end;

    if (
        slot_start_out == NULL
        || slot_end_out == NULL
        || kernel_size == 0U
        || kernel_size > MICROS_KERNEL_IMAGE_MAX_SIZE
        || (kernel_phys_base & (MICROS_KERNEL_BOOT_ALIGN - 1U)) != 0U
        || !micros_kernel_physmap_pa_is_valid(kernel_phys_base, kernel_size)
    ) {
        return false;
    }
    end_minus_one = kernel_phys_base + kernel_size - 1U;
    slot_start = kernel_phys_base >> 30;
    slot_end = end_minus_one >> 30;
    if (
        slot_start >= MICROS_SV39_USER_ROOT_SLOT_COUNT
        || slot_end >= MICROS_SV39_USER_ROOT_SLOT_COUNT
        || slot_end < slot_start
    ) {
        return false;
    }
    *slot_start_out = (uint16_t)slot_start;
    *slot_end_out = (uint16_t)slot_end;
    return true;
}
