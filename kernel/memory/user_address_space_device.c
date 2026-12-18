#include "kernel/memory/user_address_space_internal.h"

#include "arch/riscv64/mmu.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/device_control.h"
#include "micros/frame_ownership_runtime.h"

enum micros_user_address_space_error
micros_user_address_space_map_device_mmio(
    struct micros_process_handle process,
    uint64_t virtual_base,
    uint64_t physical_base,
    size_t page_count
)
{
    struct micros_user_address_space_runtime_view runtime;
    const struct micros_process *resolved;
    struct micros_user_address_space_page_indices indices;
    struct micros_sv39_decoded_pte leaf_entry;
    struct micros_user_address_space_page_table *leaf_table;
    uint64_t *first_leaf_pte = NULL;
    uint64_t leaf_table_pa = 0U;
    enum micros_user_address_space_error error;
    uintptr_t saved_status;
    uint64_t total_len;

    if (
        page_count == 0U
        || page_count > MICROS_DEVICE_MMIO_PAGE_COUNT
        || (virtual_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || (physical_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || virtual_base < MICROS_DEVICE_MMIO_VA_BASE
        || virtual_base >= MICROS_DEVICE_MMIO_VA_END
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    total_len = (uint64_t)page_count * MICROS_SV39_PAGE_SIZE;
    if (
        total_len > MICROS_DEVICE_MMIO_VA_END - virtual_base
        || physical_base > UINT64_MAX - total_len
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
    }
    if (
        micros_user_address_space_read_page_indices(virtual_base, &indices)
            != MICROS_USER_ADDRESS_SPACE_OK
        || (size_t)indices.leaf + page_count > MICROS_SV39_TABLE_ENTRY_COUNT
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
    }

    saved_status = micros_user_address_space_runtime_lock();
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);

    error = micros_user_address_space_runtime_require_read(&runtime);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    if (runtime.ownership_phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        error = MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
        goto done;
    }
    error = micros_user_address_space_runtime_resolve_process(
        &runtime, process, true, &resolved
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    (void)resolved;

    /* Locate the process's existing static stack L0 leaf table ([0x7fe00000, 0x80000000)). */
    error = micros_user_address_space_locate_leaf_slot_locked(
        &runtime,
        process,
        virtual_base,
        &leaf_entry,
        &first_leaf_pte,
        &leaf_table_pa
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    leaf_table = micros_user_address_space_table_at(leaf_table_pa);

    /* Preflight every page: PTE must be absent, PA must be unmanaged MMIO, PTE must encode. */
    for (size_t i = 0U; i < page_count; ++i) {
        struct micros_frame_owner ignored;
        enum micros_frame_ownership_error own_err;
        uint64_t pa = physical_base + (uint64_t)i * MICROS_SV39_PAGE_SIZE;
        uint64_t encoded = 0U;

        if (leaf_table->entries[(size_t)indices.leaf + i] != 0U) {
            error = MICROS_USER_ADDRESS_SPACE_ERROR_CONFLICT;
            goto done;
        }
        own_err = micros_frame_ownership_lookup(runtime.ledger, pa, &ignored);
        if (own_err != MICROS_FRAME_OWNERSHIP_ERROR_UNMANAGED) {
            error = own_err == MICROS_FRAME_OWNERSHIP_OK
                ? MICROS_USER_ADDRESS_SPACE_ERROR_OWNERSHIP
                : MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
            goto done;
        }
        if (
            micros_sv39_make_leaf_pte(
                pa,
                MICROS_SV39_PERMISSION_READ
                    | MICROS_SV39_PERMISSION_WRITE
                    | MICROS_SV39_PERMISSION_USER,
                &encoded
            ) != MICROS_SV39_OK
        ) {
            error = MICROS_USER_ADDRESS_SPACE_ERROR_PTE;
            goto done;
        }
    }

    /* Commit atomically under MM lock and publish across all online harts. */
    for (size_t i = 0U; i < page_count; ++i) {
        uint64_t pa = physical_base + (uint64_t)i * MICROS_SV39_PAGE_SIZE;
        uint64_t encoded = 0U;

        (void)micros_sv39_make_leaf_pte(
            pa,
            MICROS_SV39_PERMISSION_READ
                | MICROS_SV39_PERMISSION_WRITE
                | MICROS_SV39_PERMISSION_USER,
            &encoded
        );
        leaf_table->entries[(size_t)indices.leaf + i] = encoded;
    }
    micros_riscv_publish_page_table_mm_locked();
    error = MICROS_USER_ADDRESS_SPACE_OK;

done:
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_user_address_space_runtime_unlock(saved_status);
    return error;
}

enum micros_user_address_space_error
micros_user_address_space_unmap_device_mmio(
    struct micros_process_handle process,
    uint64_t virtual_base,
    uint64_t physical_base,
    size_t page_count
)
{
    struct micros_user_address_space_runtime_view runtime;
    const struct micros_process *resolved;
    struct micros_user_address_space_page_indices indices;
    struct micros_sv39_decoded_pte leaf_entry;
    struct micros_user_address_space_page_table *leaf_table;
    uint64_t *first_leaf_pte = NULL;
    uint64_t leaf_table_pa = 0U;
    enum micros_user_address_space_error error;
    uintptr_t saved_status;
    uint64_t total_len;

    if (
        page_count == 0U
        || page_count > MICROS_DEVICE_MMIO_PAGE_COUNT
        || (virtual_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || (physical_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || virtual_base < MICROS_DEVICE_MMIO_VA_BASE
        || virtual_base >= MICROS_DEVICE_MMIO_VA_END
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    total_len = (uint64_t)page_count * MICROS_SV39_PAGE_SIZE;
    if (
        total_len > MICROS_DEVICE_MMIO_VA_END - virtual_base
        || physical_base > UINT64_MAX - total_len
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
    }
    if (
        micros_user_address_space_read_page_indices(virtual_base, &indices)
            != MICROS_USER_ADDRESS_SPACE_OK
        || (size_t)indices.leaf + page_count > MICROS_SV39_TABLE_ENTRY_COUNT
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
    }

    saved_status = micros_user_address_space_runtime_lock();
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);

    error = micros_user_address_space_runtime_require_read(&runtime);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = micros_user_address_space_runtime_resolve_process(
        &runtime, process, true, &resolved
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    (void)resolved;

    error = micros_user_address_space_locate_leaf_slot_locked(
        &runtime,
        process,
        virtual_base,
        &leaf_entry,
        &first_leaf_pte,
        &leaf_table_pa
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    leaf_table = micros_user_address_space_table_at(leaf_table_pa);

    for (size_t i = 0U; i < page_count; ++i) {
        struct micros_sv39_decoded_pte decoded;
        uint64_t expected_pa = physical_base + (uint64_t)i * MICROS_SV39_PAGE_SIZE;

        if (
            micros_sv39_decode_pte(
                leaf_table->entries[(size_t)indices.leaf + i],
                &decoded
            ) != MICROS_SV39_OK
            || decoded.kind != MICROS_SV39_PTE_LEAF
            || decoded.physical_address != expected_pa
        ) {
            error = MICROS_USER_ADDRESS_SPACE_ERROR_PTE;
            goto done;
        }
    }
    for (size_t i = 0U; i < page_count; ++i) {
        leaf_table->entries[(size_t)indices.leaf + i] = 0U;
    }
    micros_riscv_publish_page_table_mm_locked();
    error = MICROS_USER_ADDRESS_SPACE_OK;

done:
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_user_address_space_runtime_unlock(saved_status);
    return error;
}
