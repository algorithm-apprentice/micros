#include "micros/kernel_memory_map.h"

#include <stdint.h>
#include <stdio.h>

#include "micros/sv39.h"

static int fail(const char *message)
{
    fprintf(stderr, "kernel_memory_map_test failed: %s\n", message);
    return 1;
}

static int test_canonical_regions(void)
{
    uint16_t idx = 0;

    if (!sv39_virtual_address_is_canonical(KERNEL_PHYSMAP_BASE)
        || !sv39_virtual_address_is_canonical(KERNEL_PHYSMAP_END - 1U)
        || !sv39_virtual_address_is_canonical(KERNEL_MMIO_RESERVE)
        || !sv39_virtual_address_is_canonical(KERNEL_VIRTUAL_BASE)
        || !sv39_virtual_address_is_canonical(UINT64_MAX)) {
        return fail("higher-half constants must be Sv39 canonical");
    }
    if (sv39_vpn_index(KERNEL_PHYSMAP_BASE, 2, &idx) != SV39_OK
        || idx != SV39_PHYSMAP_ROOT_SLOT_START) {
        return fail("physmap VPN2 start mismatch");
    }
    if (sv39_vpn_index(KERNEL_VIRTUAL_BASE, 2, &idx) != SV39_OK
        || idx != SV39_KERNEL_IMAGE_ROOT_SLOT) {
        return fail("kernel image VPN2 slot mismatch");
    }
    if (kernel_is_higher_half_va(UINT64_C(0x0))
        || kernel_is_higher_half_va(UINT64_C(0x0000003fffffffff))
        || kernel_is_higher_half_va(UINT64_C(0xffffffbfffffffff))
        || !kernel_is_higher_half_va(KERNEL_HALF_BASE)
        || !kernel_is_higher_half_va(KERNEL_VIRTUAL_BASE)) {
        return fail("higher-half VA classification mismatch");
    }
    return 0;
}

static int test_physmap_conversions(void)
{
    uint64_t va = 0;
    uint64_t pa = 0;

    if (!kernel_physmap_pa_is_valid(UINT64_C(0x0), SV39_PAGE_SIZE)
        || !kernel_physmap_pa_is_valid(UINT64_C(0x10000000), SV39_PAGE_SIZE)
        || !kernel_physmap_pa_is_valid(UINT64_C(0x1000000000), UINT64_C(0x80000000))
        || !kernel_physmap_pa_is_valid(KERNEL_PHYSMAP_SIZE - 4096U, 4096U)
        || kernel_physmap_pa_is_valid(KERNEL_PHYSMAP_SIZE, 4096U)
        || kernel_physmap_pa_is_valid(KERNEL_PHYSMAP_SIZE - 4096U, 8192U)
        || kernel_physmap_pa_is_valid(UINT64_C(0x80000000), 0U)
        || kernel_physmap_pa_is_valid(UINT64_MAX - 10U, 32U)) {
        return fail("physmap PA range validation failed");
    }

    if (!kernel_physmap_pa_to_va(UINT64_C(0x80200000), &va)
        || va != KERNEL_PHYSMAP_BASE + UINT64_C(0x80200000)
        || !kernel_physmap_va_to_pa(va, &pa)
        || pa != UINT64_C(0x80200000)) {
        return fail("physmap roundtrip failed for 0x80200000");
    }
    if (!kernel_physmap_pa_to_va(UINT64_C(0x100200000), &va)
        || !kernel_physmap_va_to_pa(va, &pa)
        || pa != UINT64_C(0x100200000)) {
        return fail("physmap roundtrip failed for >4 GiB PA");
    }
    if (kernel_physmap_pa_to_va(KERNEL_PHYSMAP_SIZE, &va)
        || kernel_physmap_va_to_pa(KERNEL_VIRTUAL_BASE, &pa)
        || kernel_physmap_va_to_pa(KERNEL_PHYSMAP_END, &pa)
        || kernel_physmap_va_to_pa(UINT64_C(0x80200000), &pa)) {
        return fail("physmap bounds rejection failed");
    }
    return 0;
}

static int test_relocatable_image_translation(void)
{
    static const uint64_t bases[] = {
        UINT64_C(0x00200000),
        UINT64_C(0x40200000),
        UINT64_C(0x80200000),
        UINT64_C(0x90200000),
        UINT64_C(0x100200000),
        UINT64_C(0x1000200000),
    };
    const uint64_t ksize = UINT64_C(0x00c00000);
    size_t i;

    for (i = 0; i < sizeof(bases) / sizeof(bases[0]); ++i) {
        uint64_t pa = 0;
        uint16_t slot_start = 0;
        uint16_t slot_end = 0;

        if (!kernel_image_va_to_pa(KERNEL_VIRTUAL_BASE, bases[i], ksize, &pa)
            || pa != bases[i]) {
            return fail("kernel base VA->PA mismatch");
        }
        if (!kernel_image_va_to_pa(
                KERNEL_VIRTUAL_BASE + UINT64_C(0x12345), bases[i], ksize, &pa)
            || pa != bases[i] + UINT64_C(0x12345)) {
            return fail("kernel offset VA->PA mismatch");
        }
        if (kernel_image_va_to_pa(KERNEL_VIRTUAL_BASE + ksize, bases[i], ksize, &pa)) {
            return fail("past-end kernel VA must fail");
        }
        if (!kernel_early_identity_slots(bases[i], ksize, &slot_start, &slot_end)
            || slot_start != (uint16_t)(bases[i] >> 30)
            || slot_end != (uint16_t)((bases[i] + ksize - 1U) >> 30)) {
            return fail("early identity slot calculation failed");
        }
    }

    /* Kernel straddling a 1 GiB boundary must yield two consecutive identity slots. */
    {
        uint16_t s0 = 0;
        uint16_t s1 = 0;

        if (!kernel_early_identity_slots(
                UINT64_C(0x3fe00000), UINT64_C(0x00600000), &s0, &s1)
            || s0 != 0U || s1 != 1U) {
            return fail("straddling 1 GiB early identity slots failed");
        }
        /* Misaligned (<2 MiB) boot address must be rejected. */
        if (kernel_early_identity_slots(
                UINT64_C(0x80201000), UINT64_C(0x00400000), &s0, &s1)) {
            return fail("unaligned 2 MiB boot base must fail");
        }
    }
    return 0;
}

static int test_leaf_level_alignment(void)
{
    /* Both VA and PA 1 GiB aligned -> level 2 */
    if (kernel_sv39_leaf_level(
            KERNEL_PHYSMAP_BASE + UINT64_C(0x80000000),
            UINT64_C(0x80000000),
            UINT64_C(0x40000000)) != 2U) {
        return fail("expected 1 GiB leaf for aligned physmap");
    }
    /* VA 1 GiB aligned (0xffffffff80000000), PA only 2 MiB aligned (0x80200000) -> level 1! */
    if (kernel_sv39_leaf_level(
            KERNEL_VIRTUAL_BASE,
            UINT64_C(0x80200000),
            UINT64_C(0x40000000)) != 1U) {
        return fail("VA-only 1 GiB alignment must downgrade to 2 MiB leaf");
    }
    /* VA 2 MiB aligned, PA only 4 KiB aligned -> level 0! */
    if (kernel_sv39_leaf_level(
            KERNEL_VIRTUAL_BASE,
            UINT64_C(0x80201000),
            UINT64_C(0x00400000)) != 0U) {
        return fail("PA 4 KiB alignment must downgrade to 4 KiB leaf");
    }
    /* Remaining < 2 MiB -> level 0 */
    if (kernel_sv39_leaf_level(
            KERNEL_VIRTUAL_BASE,
            UINT64_C(0x80200000),
            UINT64_C(0x001ff000)) != 0U) {
        return fail("short remaining must use 4 KiB leaf");
    }
    return 0;
}

int main(void)
{
    if (test_canonical_regions() != 0
        || test_physmap_conversions() != 0
        || test_relocatable_image_translation() != 0
        || test_leaf_level_alignment() != 0) {
        return 1;
    }
    return 0;
}
